// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_account.hpp"

#include <QDateTime>
#include <QDebug>
#include <QPointer>
#include <QTimeZone>

#include <algorithm>
#include <cmath>

#include "base/base.hpp"
#include "ib/ib.hpp"
#include "market/symbology.hpp"

namespace swa::ib {

namespace {


std::optional<double> number(const QString& s) {
    bool ok = false;
    const double v = s.toDouble(&ok);
    if (!ok || !std::isfinite(v) || std::abs(v) > 1e300) return std::nullopt;  // IB's "unset" is DBL_MAX
    return v;
}

market::AccountSummary empty_summary(const QString& account) {
    market::AccountSummary s;
    s.broker = kId;
    s.account = account;
    return s;
}

std::optional<double> finite(double v) {
    if (!std::isfinite(v) || std::abs(v) > 1e300) return std::nullopt;
    return v;
}

}  // namespace

IbAccount::IbAccount(IbClient& client, hub::DataHub& hub, QObject* parent) : QObject(parent), client_(client), hub_(hub) {
    publish_timer_.setSingleShot(true);
    publish_timer_.setInterval(kPublishMs);
    connect(&publish_timer_, &QTimer::timeout, this, [this] { publish_now(); });

    using namespace ibproto;
    client_.on_message(msg_in::Position, [this](FieldReader& r) {
        ibproto::Position p;
        if (decode_position(r, p)) on_position(p);
    });
    client_.on_message(msg_in::PositionEnd, [this](FieldReader& r) {
        if (decode_position_end(r)) on_position_end();
    });
    client_.on_message(msg_in::PortfolioValue, [this](FieldReader& r) {
        PortfolioItem p;
        if (decode_portfolio_value(r, p)) on_portfolio(p);
    });
    client_.on_message(msg_in::AccountValue, [this](FieldReader& r) {
        AccountValue v;
        if (decode_account_value(r, v)) on_account_value(v.account, v.key, v.value, v.currency);
    });
    client_.on_message(msg_in::AccountSummary, [this](FieldReader& r) {
        AccountSummaryRow row;
        if (!decode_account_summary(r, row)) return;
        {
            std::lock_guard l(m_);
            if (row.req_id != summary_req_) return;
        }
        on_account_value(row.account, row.tag, row.value, row.currency);
    });
    client_.on_message(msg_in::Pnl, [this](FieldReader& r) {
        Pnl p;
        if (decode_pnl(r, p)) on_pnl(p);
    });
    client_.on_message(msg_in::PnlSingle, [this](FieldReader& r) {
        PnlSingle p;
        if (decode_pnl_single(r, p)) on_pnl_single(p);
    });
    client_.on_message(msg_in::ExecDetails, [this](FieldReader& r) {
        ibproto::Execution e;
        if (decode_exec_details(r, e)) on_execution(e);
    });
    client_.on_message(msg_in::CommissionReport, [this](FieldReader& r) {
        CommissionReport c;
        if (decode_commission_report(r, c)) on_commission(c);
    });
    client_.on_ready([this](Connection& c) {
        {
            std::lock_guard l(m_);
            if (!active_) return;
        }
        subscribe_all(c);
    });
    client_.on_lost([this] {
        clear_state();
        schedule_publish();
    });
    // TWS regained its link to IB: the connection generation changed, and the list carries it.
    client_.on_error([this](const ibproto::ErrorMsg& e) {
        if (e.id < 0 && (e.code == 1101 || e.code == 1102)) resync_positions();
    });
}

IbAccount::~IbAccount() = default;

QString IbAccount::broker_id() const { return kId; }

// ================================================================ lifecycle
void IbAccount::start() {
    {
        std::lock_guard l(m_);
        if (active_) return;
        active_ = true;
    }
    QPointer<IbAccount> self(this);
    client_.post([self](ibproto::Connection& c) {
        if (self) self->subscribe_all(c);
    });
}

void IbAccount::stop() {
    int summary = 0;
    QList<int> pnl, singles;
    QString detail;
    {
        std::lock_guard l(m_);
        if (!active_) return;
        active_ = false;
        // Taken now: clear_state() below empties them before the connection thread sends the cancels.
        summary = std::exchange(summary_req_, 0);
        pnl = pnl_reqs_.keys();
        singles = pnl_single_.keys();
        detail = std::exchange(subscribed_detail_, QString());
    }
    client_.post([summary, pnl, singles, detail](ibproto::Connection& c) { send_cancels(c, summary, pnl, singles, detail); });
    clear_state();
    publish_now();
}

void IbAccount::set_detail_account(const QString& account) {
    {
        std::lock_guard l(m_);
        wanted_detail_ = account;
        if (!active_) return;
    }
    QPointer<IbAccount> self(this);
    client_.post([self](ibproto::Connection& c) {
        if (!self) return;
        QString old, next;
        {
            std::lock_guard l(self->m_);
            const QStringList accounts = self->client_.accounts();
            next = accounts.contains(self->wanted_detail_) ? self->wanted_detail_ : self->subscribed_detail_;
            if (next.isEmpty() && !accounts.isEmpty()) next = accounts.first();
            if (next == self->subscribed_detail_) return;
            old = self->subscribed_detail_;
            self->subscribed_detail_ = next;
        }
        // IB streams one account at a time: the old subscription ends before the new one starts.
        if (!old.isEmpty()) c.send(ibproto::encode_req_account_updates(false, old));
        c.send(ibproto::encode_req_account_updates(true, next));
        qInfo().noquote() << "IB account: per-position values now for" << base::mask_account(next);
    });
}

void IbAccount::subscribe_all(ibproto::Connection& c) {
    const QStringList accounts = client_.accounts();
    QString detail;
    int summary = 0, exec = 0;
    QHash<int, QString> pnl;
    {
        std::lock_guard l(m_);
        // Once per connection: start() and the ready callback can both get here when they race.
        const quint64 conn = client_.connections();
        if (!active_ || subscribed_conn_ == conn) return;
        subscribed_conn_ = conn;
        positions_generation_ = client_.connection_generation();
        positions_.clear();
        pnl_single_.clear();
        execs_.clear();
        early_commissions_.clear();
        exec_latest_.clear();
        live_exec_at_.clear();
        held_execs_.clear();
        early_changes_.clear();
        for (auto& s : summaries_) s = empty_summary(s.account);
        loaded_ = false;
        summary_req_ = summary = c.next_request_id();
        for (const QString& a : accounts) pnl.insert(c.next_request_id(), a);
        pnl_reqs_ = pnl;
        detail = accounts.contains(wanted_detail_) ? wanted_detail_ : accounts.value(0);
        subscribed_detail_ = detail;
        exec = c.next_request_id();
    }
    c.send(ibproto::encode_req_positions());
    c.send(ibproto::encode_req_account_summary(summary, "All", kSummaryTags));
    for (auto it = pnl.cbegin(); it != pnl.cend(); ++it) c.send(ibproto::encode_req_pnl(it.key(), it.value()));
    if (!detail.isEmpty()) c.send(ibproto::encode_req_account_updates(true, detail));
    c.send(ibproto::encode_req_executions(exec, {}));
    ++exec_requests_;
    QStringList masked;
    for (const QString& a : accounts) masked << base::mask_account(a);
    qInfo().noquote() << "IB account: positions, summary, P&L and executions requested for" << masked.join(", ");
}

void IbAccount::send_cancels(ibproto::Connection& c, int summary_req, const QList<int>& pnl, const QList<int>& singles,
                             const QString& detail) {
    c.send(ibproto::encode_cancel_positions());
    if (summary_req) c.send(ibproto::encode_cancel_account_summary(summary_req));  // frees one of IB's two
    for (int id : pnl) c.send(ibproto::encode_cancel_pnl(id));
    for (int id : singles) c.send(ibproto::encode_cancel_pnl_single(id));
    if (!detail.isEmpty()) c.send(ibproto::encode_req_account_updates(false, detail));
}

void IbAccount::clear_state() {
    std::lock_guard l(m_);
    subscribed_conn_ = 0;
    positions_.clear();
    pnl_single_.clear();
    pnl_reqs_.clear();
    summary_req_ = 0;
    subscribed_detail_.clear();
    execs_.clear();
    early_commissions_.clear();
    exec_latest_.clear();
    live_exec_at_.clear();
    held_execs_.clear();
    early_changes_.clear();
    for (auto& s : summaries_) s = empty_summary(s.account);
    loaded_ = false;
}

void IbAccount::resync_positions() {
    // 1101 or 1102: TWS lost its link to IB and got it back (1101: its data is gone). What changed meanwhile isn't in
    // the positions held, so they are asked for again, and the list is incomplete until positionEnd says it is whole.
    QList<int> singles;
    {
        std::lock_guard l(m_);
        if (!active_) return;
        singles = pnl_single_.keys();
        pnl_single_.clear();
        positions_.clear();
        held_execs_.clear();
        early_changes_.clear();
        loaded_ = false;
        // Read here, with the clearing, under the same lock: a list published before this point can't carry the new
        // generation (the epoch was counted before this callback), and the one after it is the new request's.
        positions_generation_ = client_.connection_generation();
    }
    client_.post([singles](ibproto::Connection& c) {
        for (int id : singles) c.send(ibproto::encode_cancel_pnl_single(id));
        c.send(ibproto::encode_cancel_positions());
        c.send(ibproto::encode_req_positions());
    });
    schedule_publish();
}

int IbAccount::pnl_single_subscriptions() const {
    std::lock_guard l(m_);
    return int(pnl_single_.size());
}

QString IbAccount::detail_account() const {
    std::lock_guard l(m_);
    return subscribed_detail_;
}

// ================================================================ publishing
void IbAccount::schedule_publish() {
    if (publish_pending_.exchange(true)) return;
    QPointer<IbAccount> self(this);
    QMetaObject::invokeMethod(this, [self] {
        if (self && !self->publish_timer_.isActive()) self->publish_timer_.start();
    }, Qt::QueuedConnection);
}

void IbAccount::publish_now() {
    publish_pending_ = false;
    market::PositionList list;
    QVector<market::AccountSummary> summaries;
    bool held = false;
    {
        std::lock_guard l(m_);
        if (loaded_) {  // a partial list (before positionEnd) would show positions disappearing and coming back
            for (const auto& [k, e] : positions_) list.positions.push_back(e.pos);
            list.complete = true;
            // As of now, but not past a live execution whose position message hasn't come (local times throughout).
            const Millis t = now_ms();
            list.time = t;
            for (auto it = held_execs_.begin(); it != held_execs_.end();) {
                auto& q = it->second;
                drop_expired(q, t);
                if (q.empty()) {
                    it = held_execs_.erase(it);
                    continue;
                }
                for (const auto& x : q) {
                    if (t - x.received > exec_hold_cap_ms_) continue;  // the cap: it only waits for a late position message
                    list.time = std::min(list.time, x.received - 1);
                    held = true;
                    break;  // the oldest first
                }
                ++it;
            }
        }
        // The order router's generation the positions were requested under: a list is only used on its own connection.
        list.generation = positions_generation_;
        for (const auto& s : summaries_) summaries.push_back(s);
    }
    std::sort(list.positions.begin(), list.positions.end(), [](const auto& a, const auto& b) {
        return a.account != b.account ? a.account < b.account : a.symbol < b.symbol;
    });
    hub_.publish(market::PositionsTopic{kId}, list);
    for (const auto& s : summaries) hub_.publish(market::AccountSummaryTopic{kId, s.account}, s);
    // A fill still waiting for its position message is released at the cap even if nothing else makes the list publish.
    if (held) {
        QPointer<IbAccount> self(this);
        QTimer::singleShot(exec_hold_cap_ms_ + 100, this, [self] {
            if (self) self->schedule_publish();
        });
    }
}

// ================================================================ conversions
IbAccount::Symbol IbAccount::symbol_of(const ibproto::Contract& c) {
    Symbol s;
    bool ok = false;
    const double m = c.multiplier.toDouble(&ok);
    if (c.sec_type == "STK") {
        s.multiplier = ok && m > 0 ? m : 1;
        if (auto canonical = market::symbology::from_ib_stock(c.symbol.trimmed())) {
            s.symbol = *canonical;
            s.kind = InstrumentKind::Stock;
            return s;
        }
    } else if (c.sec_type == "OPT") {
        s.multiplier = ok && m > 0 ? m : 100;
        std::optional<market::symbology::Occ> occ = market::symbology::parse_occ(c.local_symbol);
        if (!occ) {  // no OCC local symbol: from the contract's own fields
            const QDate expiry = QDate::fromString(c.last_trade_or_month.left(8), "yyyyMMdd");
            const QString root = (c.trading_class.isEmpty() ? c.symbol : c.trading_class).trimmed().toUpper();
            if (expiry.isValid() && c.strike > 0 && (c.right == "C" || c.right == "P") && !root.isEmpty() && root.size() <= 6)
                occ = market::symbology::Occ{root, expiry, c.right.at(0), c.strike};
        }
        if (occ) {
            s.symbol = market::symbology::occ_compact(*occ);
            s.kind = InstrumentKind::Option;
            return s;
        }
    } else {
        s.multiplier = ok && m > 0 ? m : 1;
    }
    // Anything else: IB's own name, shown as it is.
    s.symbol = (c.local_symbol.isEmpty() ? c.symbol : c.local_symbol).trimmed();
    s.description = QString("%1 (%2)").arg(s.symbol, c.sec_type);
    return s;
}

market::Position IbAccount::position_from(const ibproto::Contract& c, const QString& account, double qty, double ib_avg_cost) {
    const Symbol s = symbol_of(c);
    market::Position p;
    p.account = account;
    p.symbol = s.symbol;
    p.kind = s.kind;
    p.description = s.description;
    p.qty = qty;
    p.multiplier = s.multiplier;
    // IB's average cost includes the multiplier (an option's is per contract); the neutral one is per price unit.
    p.avg_cost = s.multiplier > 0 ? ib_avg_cost / s.multiplier : ib_avg_cost;
    p.currency = c.currency.isEmpty() ? QString("USD") : c.currency;
    return p;
}

// IB's execution time is "yyyyMMdd-HH:mm:ss" (UTC), "yyyyMMdd HH:mm:ss <zone>" or epoch seconds. A time with no zone is in
// TWS's login time zone, which the API doesn't tell: it is not read as this computer's (0 = unknown, and the caller uses
// the time the report arrived). Nothing in the order path compares this clock: netting uses the local receipt time.
Millis IbAccount::execution_time(const QString& raw) {
    QStringList parts = raw.simplified().split(' ');
    if (parts.isEmpty() || parts.first().isEmpty()) return 0;
    if (parts.size() == 1) {
        const QString& one = parts.first();
        if (one.size() == 17 && one.at(8) == '-') {  // "yyyyMMdd-HH:mm:ss": UTC
            QDateTime t = QDateTime::fromString(one, "yyyyMMdd-HH:mm:ss");
            if (!t.isValid()) return 0;
            t.setTimeZone(QTimeZone::utc());
            return t.toMSecsSinceEpoch();
        }
        bool ok = false;
        const qint64 secs = one.toLongLong(&ok);
        return ok && one.size() >= 9 ? secs * 1000 : 0;  // epoch seconds (10 digits), not a bare date
    }
    QDateTime t = QDateTime::fromString(parts[0] + " " + parts[1], "yyyyMMdd HH:mm:ss");
    if (!t.isValid() || parts.size() < 3) return 0;  // no zone: unknown
    const QTimeZone tz(parts[2].toLatin1());
    if (!tz.isValid()) return 0;
    t.setTimeZone(tz);
    return t.toMSecsSinceEpoch();
}

QString IbAccount::exec_prefix(const QString& exec_id) {
    const int dot = exec_id.lastIndexOf('.');
    return dot < 0 ? exec_id : exec_id.left(dot + 1);
}

std::optional<market::Execution> IbAccount::execution_from(const ibproto::Execution& e, int own_client_id) {
    if (e.exec_id.isEmpty()) return std::nullopt;
    market::Execution x;
    if (e.side == "BOT") x.side = market::Side::Buy;
    else if (e.side == "SLD") x.side = market::Side::Sell;
    else return std::nullopt;
    x.account = e.account;
    x.order_ref = e.order_ref;
    x.exec_id = e.exec_id;
    x.symbol = symbol_of(e.contract).symbol;
    x.qty = e.shares;
    x.price = e.price;
    x.cum_qty = e.cum_qty;
    if (e.order_id > 0) {
        x.broker_order_id = order_id_text(e.order_id, e.client_id, own_client_id);
        x.client_id = QString::number(e.client_id);
    }
    if (e.perm_id > 0) x.perm_ref = QString::number(e.perm_id);
    x.time = execution_time(e.time);
    if (x.time == 0) x.time = now_ms();  // IB's time has no zone we know: when it arrived (display only)
    return x;
}

// ================================================================ positions
void IbAccount::on_position(const ibproto::Position& p) {
    const Key key{p.account, p.contract.con_id};
    bool changed = false, loaded = false;
    int cancel_single = 0, want_single = 0;
    {
        std::lock_guard l(m_);
        if (!active_) return;
        loaded = loaded_;
        auto it = positions_.find(key);
        // What this message says the position changed by (since the last such message: updatePortfolio may have shown it
        // already) takes the fills it reflects off the hold, oldest first. A message for an earlier fill leaves the later
        // ones held (a fill of 40 then one of 60: the position message for the first doesn't release the second).
        double change = p.quantity - (it != positions_.end() ? it->second.reported : 0.0);
        if (auto h = held_execs_.find(key); h != held_execs_.end()) {
            drop_expired(h->second, now_ms());
            change -= take(h->second, change);
            if (h->second.empty()) held_execs_.erase(h);
        }
        // What is left may be a fill whose execution is still to come (not in the first list: its quantities are no change).
        if (loaded_ && std::abs(change) > 1e-9) {
            auto& q = early_changes_[key];
            const Millis t = now_ms();
            while (!q.empty() && t - q.front().received > kExecRecheckMs) q.pop_front();
            q.push_back({t, change});
        }
        if (p.quantity == 0) {  // closed: IB sends the position once more with no quantity
            if (it != positions_.end()) {
                changed = true;
                cancel_single = it->second.pnl_req;
                if (cancel_single) pnl_single_.remove(cancel_single);
                positions_.erase(it);
            }
        } else {
            market::Position fresh = position_from(p.contract, p.account, p.quantity, p.avg_cost);
            if (it == positions_.end()) {
                changed = true;
                Entry e;
                e.pos = fresh;
                e.reported = fresh.qty;
                e.con_id = p.contract.con_id;
                if (pnl_single_.size() < kMaxPnlSingle && p.contract.con_id > 0) want_single = -1;  // asked below
                it = positions_.emplace(key, e).first;
            } else {
                changed = it->second.pos.qty != fresh.qty;
                // Keep what other messages supplied (market values, P&L); the quantity and cost are reqPositions'.
                it->second.pos.qty = fresh.qty;
                it->second.pos.avg_cost = fresh.avg_cost;
                it->second.reported = fresh.qty;
            }
        }
    }
    if (cancel_single) client_.post([cancel_single](ibproto::Connection& c) { c.send(ibproto::encode_cancel_pnl_single(cancel_single)); });
    if (want_single) {
        QPointer<IbAccount> self(this);
        client_.post([self, key](ibproto::Connection& c) {
            if (!self) return;
            int id = 0;
            {
                std::lock_guard l(self->m_);
                auto it = self->positions_.find(key);
                if (it == self->positions_.end() || it->second.pnl_req || self->pnl_single_.size() >= kMaxPnlSingle) return;
                id = c.next_request_id();
                it->second.pnl_req = id;
                self->pnl_single_.insert(id, key);
            }
            c.send(ibproto::encode_req_pnl_single(id, key.first, "", key.second));
        });
    }
    // A fill outside the app (an order typed in TWS) may come with no live execution report: check shortly after.
    if (changed && loaded) {
        const Millis at = now_ms();
        const qint64 con_id = p.contract.con_id;
        QPointer<IbAccount> self(this);
        QMetaObject::invokeMethod(this, [self, con_id, at] {
            if (self) QTimer::singleShot(kExecRecheckMs, self, [self, con_id, at] {
                if (self) self->recheck_executions(con_id, at);
            });
        }, Qt::QueuedConnection);
    }
    schedule_publish();
}

void IbAccount::drop_expired(std::deque<HeldExec>& q, Millis now) const {
    std::erase_if(q, [&](const HeldExec& x) { return now - x.received > (x.passed ? exec_hold_cap_ms_ : late_hold_ms_); });
}

double IbAccount::take(std::deque<HeldExec>& q, double qty) {
    double left = qty;
    for (auto c = q.begin(); c != q.end() && std::abs(left) > 1e-9;) {
        if ((c->qty > 0) != (left > 0)) {
            ++c;
        } else if (std::abs(c->qty) <= std::abs(left) + 1e-9) {
            left -= c->qty;
            c = q.erase(c);
        } else {
            c->qty -= left;
            left = 0;
        }
    }
    return qty - left;
}

void IbAccount::on_position_end() {
    {
        std::lock_guard l(m_);
        if (!active_) return;
        loaded_ = true;
    }
    schedule_publish();
}

void IbAccount::recheck_executions(qint64 con_id, Millis changed_at) {
    {
        std::lock_guard l(m_);
        if (!active_) return;
        // An execution report up to a few seconds before the position message counts: they race.
        if (live_exec_at_.value(con_id, 0) >= changed_at - kExecRecheckMs) return;
    }
    qInfo().noquote() << "IB account: a position changed with no live execution report (an order from outside the app?)"
                      << "- asking for today's executions again";
    QPointer<IbAccount> self(this);
    client_.post([self](ibproto::Connection& c) {
        if (!self) return;
        c.send(ibproto::encode_req_executions(c.next_request_id(), {}));
        ++self->exec_requests_;
    });
}

void IbAccount::on_portfolio(const ibproto::PortfolioItem& p) {
    {
        std::lock_guard l(m_);
        if (!active_) return;
        const Key key{p.account, p.contract.con_id};
        auto it = positions_.find(key);
        if (it == positions_.end()) {
            if (p.quantity == 0) return;
            Entry e;
            e.pos = position_from(p.contract, p.account, p.quantity, p.average_cost);
            e.con_id = p.contract.con_id;
            it = positions_.emplace(key, e).first;
        }
        auto& pos = it->second.pos;
        pos.market_price = finite(p.market_price);
        pos.market_value = finite(p.market_value);
        pos.unrealised = finite(p.unrealized_pnl);
        pos.realised = finite(p.realized_pnl);
        pos.time = now_ms();
    }
    schedule_publish();
}

// ================================================================ account values and P&L
void IbAccount::on_account_value(const QString& account, const QString& key, const QString& value, const QString& currency) {
    if (account.isEmpty() || currency == "BASE") return;  // per-currency breakdowns repeat the totals in "BASE"
    std::optional<double> market::AccountSummary::*field = nullptr;
    if (key == "NetLiquidation") field = &market::AccountSummary::net_liquidation;
    else if (key == "TotalCashValue") field = &market::AccountSummary::cash;
    else if (key == "BuyingPower") field = &market::AccountSummary::buying_power;
    else if (key == "MaintMarginReq") field = &market::AccountSummary::maintenance_margin;
    if (!field) return;
    {
        std::lock_guard l(m_);
        if (!active_) return;
        auto& s = summaries_[account];
        s.broker = kId;
        s.account = account;
        if (s.currency.isEmpty() || key == "NetLiquidation") s.currency = currency;
        s.*field = number(value);
        s.time = now_ms();
    }
    schedule_publish();
}

void IbAccount::on_pnl(const ibproto::Pnl& p) {
    {
        std::lock_guard l(m_);
        const QString account = pnl_reqs_.value(p.req_id);
        if (account.isEmpty()) return;
        auto& s = summaries_[account];
        s.broker = kId;
        s.account = account;
        s.day_pnl = p.daily;
        s.unrealised = p.unrealized;
        s.realised = p.realized;
        s.time = now_ms();
    }
    schedule_publish();
}

void IbAccount::on_pnl_single(const ibproto::PnlSingle& p) {
    {
        std::lock_guard l(m_);
        const auto k = pnl_single_.constFind(p.req_id);
        if (k == pnl_single_.cend()) return;
        auto it = positions_.find(*k);
        if (it == positions_.end()) return;
        it->second.pos.day_pnl = p.daily;
    }
    schedule_publish();
}

// ================================================================ executions
void IbAccount::on_execution(const ibproto::Execution& e) {
    auto x = execution_from(e, client_.config().client_id);
    if (!x) return;
    double already_in = 0;  // the part of a live fill the position already shows
    Millis ahead_ms = -1;
    {
        std::lock_guard l(m_);
        if (!active_) return;
        if (e.req_id == -1) {  // a live report, not an answer to reqExecutions
            live_exec_at_[e.contract.con_id] = now_ms();
            x->received = now_ms();
        }
        // IB's correction: the same id up to the last period, with a higher suffix. It replaces the one it corrects.
        const QString prefix = exec_prefix(x->exec_id);
        if (auto seen = exec_latest_.constFind(prefix); seen != exec_latest_.cend() && *seen != x->exec_id) {
            if (x->exec_id.mid(prefix.size()) < seen->mid(prefix.size())) return;  // an older version, after its correction
            x->corrects = *seen;
        }
        if (x->received > 0) {
            // The position it changes isn't in the list until IB's position message for this account and contract: the
            // quantity not yet reflected is held (a correction, or the same report again, holds only the difference).
            const auto signed_qty = [](const market::Execution& v) { return v.side == market::Side::Buy ? v.qty : -v.qty; };
            double prior = 0;
            const QString replaced = !x->corrects.isEmpty() ? x->corrects : x->exec_id;
            if (auto old = execs_.constFind(replaced); old != execs_.cend()) prior = signed_qty(*old);
            const double delta = signed_qty(*x) - prior;
            const Key key{e.account, e.contract.con_id};
            bool passed = false;
            if (auto it = early_changes_.find(key); it != early_changes_.end() && std::abs(delta) > 1e-9) {
                auto& q = it->second;
                // The change it is taken from, or the newest one too long before for that.
                for (const auto& c : q) {
                    if ((c.qty > 0) != (delta > 0) || x->received - c.received > kExecRecheckMs) continue;
                    ahead_ms = x->received - c.received;
                    passed = ahead_ms > early_position_ms_;
                    if (!passed) break;
                }
                while (!q.empty() && x->received - q.front().received > early_position_ms_) q.pop_front();
                already_in = take(q, delta);
                if (q.empty()) early_changes_.erase(it);
            }
            if (const double held = delta - already_in; std::abs(held) > 1e-9)
                held_execs_[key].push_back({x->received, held, passed});
        }
        exec_latest_.insert(prefix, x->exec_id);
        if (early_commissions_.contains(x->exec_id)) x->commission = early_commissions_.take(x->exec_id);
        if (auto old = execs_.constFind(x->exec_id); old != execs_.cend() && old->commission) x->commission = old->commission;
        execs_.insert(x->exec_id, *x);
    }
    hub_.publish(market::ExecutionsTopic{kId}, *x);
    const bool early = std::abs(already_in) > 1e-9;
    if (ahead_ms >= 0)
        qInfo().noquote() << "IB account: the position for" << x->symbol << "changed" << ahead_ms << "ms before an execution report"
                          << (early ? "(taken as that fill)" : "(too long before to be taken as that fill)");
    if (early) schedule_publish();  // the list that shows this fill is dated before it: again, as of now
}

void IbAccount::on_commission(const ibproto::CommissionReport& c) {
    const auto amount = finite(c.commission);
    if (!amount) return;
    market::Execution x;
    {
        std::lock_guard l(m_);
        if (!active_) return;
        auto it = execs_.find(c.exec_id);
        if (it == execs_.end()) {
            early_commissions_.insert(c.exec_id, *amount);
            return;
        }
        it->commission = amount;
        x = *it;
    }
    hub_.publish(market::ExecutionsTopic{kId}, x);  // the same exec id again, now with its commission
}

}  // namespace swa::ib
