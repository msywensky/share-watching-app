// SPDX-License-Identifier: Apache-2.0
#include "trading/order_service.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QJsonObject>
#include <QLocale>
#include <QPointer>
#include <QUuid>

#include <algorithm>
#include <cmath>

#include "base/base.hpp"
#include "base/format.hpp"
#include "market/symbology.hpp"
#include "store/stores.hpp"

namespace swa::orders {

using market::OrderState;
using market::Side;

namespace {

constexpr Millis kDuplicateMs = 5000;
constexpr double kThroughPct = 0.05;
constexpr double kWideSpreadPct = 0.10;

// The first moment of the calendar year (local time) that `t` falls in: a restart reads orders placed from then on.
Millis start_of_year(Millis t) {
    const int year = QDateTime::fromMSecsSinceEpoch(t).date().year();
    return QDateTime(QDate(year, 1, 1), QTime(0, 0)).toMSecsSinceEpoch();
}

QString new_id() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
QString qty_text(double v) { return fmt::quantity(v, fmt::kShareDecimals); }
QString side_text(Side s) { return s == Side::Buy ? "buy" : "sell"; }

bool terminal(OrderState s) { return market::order_state_terminal(s); }
bool pending_state(OrderState s) { return s == OrderState::PendingReplace || s == OrderState::PendingCancel; }
bool pending_or_working(OrderState s) {
    return s == OrderState::Submitting || s == OrderState::Working || s == OrderState::PartiallyFilled ||
           s == OrderState::PendingReplace || s == OrderState::PendingCancel;
}
// An order that may still trade: pending or working, or Unknown and not marked resolved.
bool live_order(const TrackedOrder& o) { return pending_or_working(o.state) || (o.state == OrderState::Unknown && !o.resolved); }
// A bracket's entry that may still fill, for the bracket's safeguards: live, or Unknown even when marked resolved. Marking
// says the owner looked, not that the broker ended it (B8; the chart's ui::may_fill is the same rule).
bool entry_may_fill(const TrackedOrder& o) { return live_order(o) || o.state == OrderState::Unknown; }

bool same_price(double a, double b) { return (std::isnan(a) && std::isnan(b)) || std::abs(a - b) < kEps; }

// ---- decision 9's inputs (A4): what an option is, what an open order still uses, per contract
using market::symbology::Occ;

// An option's root, expiry, right and strike: from the instrument, or from its OCC code when the instrument doesn't carry
// them. An order from outside the app has only its code (its kind stays the default), so the code decides there.
std::optional<Occ> option_facts(const Instrument& in) {
    if (in.is_option() && !in.option_root.isEmpty() && in.expiry.isValid() && std::isfinite(in.strike) && in.strike > 0 &&
        !in.right.isNull())
        return Occ{in.option_root, in.expiry, in.right.toUpper(), in.strike};
    if (!in.is_option() && !market::symbology::looks_like_occ(in.code)) return std::nullopt;
    return market::symbology::parse_occ(in.code);
}
// Shares per contract: the contract's, else the instrument's, else 100.
double order_multiplier(const market::OrderRequest& r) {
    if (r.contract.multiplier > 1) return r.contract.multiplier;
    return r.instrument.multiplier > 1 ? r.instrument.multiplier : 100.0;
}
double position_multiplier(const market::Position& p) { return p.multiplier > 1 ? p.multiplier : 100.0; }
// An order that still uses cover or shares: working, pending, or Unknown and unresolved (as the covered-close netting).
bool still_open(const TrackedOrder& o) { return pending_or_working(o.state) || (o.state == OrderState::Unknown && !o.resolved); }
// What it can still fill: the larger of its quantity and an unconfirmed amend's, less what has filled.
double open_qty(const TrackedOrder& o) { return std::max(0.0, o.largest_quantity() - o.filled()); }
// A fill a status of this run reported before its execution: perhaps not in the broker's positions yet, and not in open_qty
// either once the order ended, or while filled() goes by the status alone.
double status_only(const TrackedOrder& o) { return o.executions.empty() || !still_open(o) ? o.status_ahead() : 0.0; }
// What an order still uses, for the cover sums: what it can still fill while it is open, and what it filled after the
// position list's time (not in the positions yet; the same lag the covered-close netting allows for).
double cover_qty(const TrackedOrder& o, Millis positions_as_of) {
    double qty = (still_open(o) ? open_qty(o) : 0.0) + status_only(o);
    for (const auto& [id, x] : o.executions)
        if (x.received > positions_as_of) qty += x.qty;
    return qty;
}

// The price part of the duplicate check's key: "MKT", the limit as it always was, or the stop (and limit) of a stop type.
QString price_key(const market::OrderRequest& r) {
    if (r.trigger) {  // the price it waits for is part of what it is: a stop loss and a take profit both sell at the market
        auto own = r;
        own.trigger.reset();
        return price_key(own) + (r.trigger->at_or_above ? " IF >= " : " IF <= ") + QString::number(r.trigger->price, 'g', 12);
    }
    switch (r.type) {
    case market::OrderType::Market: return QStringLiteral("MKT");
    case market::OrderType::Limit: return QString::number(r.limit_price, 'g', 12);
    case market::OrderType::Stop: return "STP " + QString::number(r.stop_price, 'g', 12);
    case market::OrderType::StopLimit:
        return "STP " + QString::number(r.stop_price, 'g', 12) + " LMT " + QString::number(r.limit_price, 'g', 12);
    }
    return {};
}

// What the duplicate check knows an order by: the account, contract, side, quantity and price.
QString sent_key(const QString& broker_id, const QString& account, const market::OrderRequest& r) {
    return QString("%1|%2|%3|%4|%5|%6").arg(broker_id, account, r.instrument.code, side_text(r.side), QString::number(r.quantity, 'g', 12))
        .arg(price_key(r));
}
// The same for a pair of exits (0024): both prices.
QString exits_key(const QString& broker_id, const QString& account, const market::OrderRequest& tp, const market::OrderRequest& sl) {
    return "exits|" + sent_key(broker_id, account, tp) + "|" + price_key(sl);
}

// The watched stock as the order service asks for its quote: the trigger's instrument (remapped to this store by
// current_request) and its symbol.
Instrument trigger_instrument(const market::PriceTrigger& t) {
    Instrument u;
    u.id = t.instrument;
    u.code = t.symbol;
    return u;
}

Side other_side(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }

// Reported by the broker itself, and neither in doubt nor refused.
bool broker_confirmed(const TrackedOrder* o) {
    return o && !o->broker_status.isEmpty() && o->state != OrderState::Unknown && o->state != OrderState::Submitting &&
           o->state != OrderState::Rejected;
}

// The exits never cross: a position held long has its stop loss below its take profit, a short one's above. True when in order.
bool exit_order_issue(QVector<Issue>& out, bool held_long, double target, double stop) {
    if (held_long ? stop < target - kEps : stop > target + kEps) return true;
    out.push_back(Issue{Issue::Refusal, "bracket.exits.order",
                        (held_long ? OrderService::tr("The stop loss (%1) must be below the take profit (%2).")
                                   : OrderService::tr("The stop loss (%1) must be above the take profit (%2)."))
                            .arg(fmt::price(stop), fmt::price(target)), {}, false});
    return false;
}

// The same for exits that wait for the underlying: their levels, in the direction the take profit waits.
void trigger_order_issue(QVector<Issue>& out, const market::OrderRequest& tp, const market::OrderRequest& sl) {
    if (!tp.trigger || !sl.trigger) return;
    const bool up = tp.trigger->at_or_above;
    const double a = tp.trigger->price, z = sl.trigger->price;
    if (up ? !(z < a - kEps) : !(z > a + kEps))
        out.push_back(Issue{Issue::Refusal, "bracket.exits.order",
                            up ? OrderService::tr("The stop loss's level (%1) must be below the take profit's (%2).").arg(z).arg(a)
                               : OrderService::tr("The stop loss's level (%1) must be above the take profit's (%2).").arg(z).arg(a), {}, false});
}

// What a leg's checks say about the account, the broker or the contract: the same for every leg of a group, so said once.
bool shared_by_legs(const QString& code) {
    static const QSet<QString> shared{"store.newer", "journal.unread", "broker.none", "broker.blocked", "type", "tif", "options",
                                      "contract.unresolved", "contract.untradable", "contract.adjusted"};
    return shared.contains(code) || code.startsWith("account");
}

void key_request(QByteArray& k, const market::OrderRequest& r) {
    k += r.instrument.code.toUtf8() + '\x1f' + QByteArray::number(qlonglong(r.instrument.id)) + '\x1f' +
         QByteArray::number(int(r.side)) + '\x1f' + QByteArray::number(r.quantity, 'g', 17) + '\x1f' +
         QByteArray::number(r.limit_price, 'g', 17) + '\x1f' + QByteArray::number(r.stop_price, 'g', 17) + '\x1f' +
         QByteArray::number(int(r.type)) + '\x1f' +
         QByteArray::number(int(r.tif)) + '\x1f' + QByteArray::number(int(r.effect)) + '\x1f';
    if (r.trigger) {
        const auto& t = *r.trigger;
        k += t.contract_ref.toUtf8() + '\x1f' + QByteArray::number(qlonglong(t.instrument)) + '\x1f' + (t.at_or_above ? '1' : '0') +
             QByteArray::number(t.price, 'g', 17) + '\x1f' + QByteArray::number(int(t.method)) + (t.regular_hours_only ? '1' : '0');
    }
    k += '\x1e';
}

// What validation, the cancel rule and the netting read of an order, as bytes: two orders with the same key are the same
// for every check. Messages, warnings, the reconcile's sources and the times are left out (they change no check).
QByteArray order_key(const TrackedOrder& o) {
    QByteArray k;
    k += QByteArray::number(int(o.state)) + '\x1f' + o.broker.toUtf8() + '\x1f' + o.account.toUtf8() + '\x1f' +
         o.broker_order_id.toUtf8() + '\x1f' + o.perm_ref.toUtf8() + '\x1f' + o.broker_status.toUtf8() + '\x1f' +
         o.replaced_by.toUtf8() + '\x1f' + o.replaces.toUtf8() + '\x1f';
    const bool flags[] = {o.app_owned,  o.final_from_error, o.amend_waiting,   o.pending_cancel,    o.resolved,
                          o.dispatched, o.maybe_sent,       o.changed_outside, o.conditions_outside};
    for (bool f : flags) k += f ? '1' : '0';
    k += '\x1f' + QByteArray::number(o.status_filled, 'g', 17) + '\x1f' + QByteArray::number(o.net_floor, 'g', 17) + '\x1e';
    key_request(k, o.request);
    if (o.pending_amend) key_request(k, *o.pending_amend);
    for (const auto& [id, x] : o.executions)
        k += id.toUtf8() + '\x1f' + QByteArray::number(x.qty, 'g', 17) + '\x1f' + QByteArray::number(qlonglong(x.received)) + '\x1e';
    return k;
}

// A status that says nothing new about an order the app holds in a settled state: the same state, status, ids, fill
// count, message and details. A reconcile republishes every order the broker has; these are neither journaled nor applied.
// Only settled states (no pending change, no acknowledgement awaited, nothing Unknown) and broker reports qualify: every
// other update goes the whole way through on_update.
bool is_echo(const TrackedOrder& o, const market::OrderUpdate& u) {
    if (u.warning_only || u.change_refused || u.source == "error" || u.source == "local") return false;
    if (u.state != o.state || o.final_from_error || o.pending_amend || o.amend_waiting || o.pending_cancel) return false;
    if (!(o.state == OrderState::Working || o.state == OrderState::PartiallyFilled || market::order_state_terminal(o.state))) return false;
    if (!u.broker_status.isEmpty() && u.broker_status != o.broker_status) return false;
    if (!u.handle.broker_order_id.isEmpty() && u.handle.broker_order_id != o.broker_order_id) return false;
    if (!u.perm_ref.isEmpty() && u.perm_ref != o.perm_ref) return false;
    if (!u.client_id.isEmpty() && u.client_id != o.client_id) return false;
    if (!u.account.isEmpty() && u.account != o.account) return false;
    if (u.filled > o.status_filled + kEps) return false;
    if (!u.message.isEmpty() && u.message != o.message) return false;
    if (u.replaced_by && u.replaced_by->order_ref != o.replaced_by) return false;
    if (u.details) {
        const auto& d = *u.details;
        const auto& r = o.request;
        if (d.side != r.side || d.type != r.type || d.tif != r.tif || std::abs(d.quantity - r.quantity) > kEps) return false;
        if (market::has_limit(d.type) && !same_price(d.limit_price, r.limit_price)) return false;
        if (market::has_stop(d.type) && !same_price(d.stop_price, r.stop_price)) return false;
        if (!o.app_owned && d.symbol != r.instrument.code) return false;
        // B9: conditions changed in TWS come in a report that says nothing else new. An order already known to have
        // conditions the app can't read stays an echo, so a reconcile doesn't journal it again.
        if (!market::same_trigger(d.trigger, r.trigger)) return false;
        if (d.conditions_unread && !o.conditions_outside) return false;
    }
    return true;
}

}  // namespace

bool blocks(const QVector<Issue>& issues, const QSet<QString>& acks) {
    for (const auto& i : issues) {
        if (i.level == Issue::Refusal) return true;
        if (i.level == Issue::Warning && !acks.contains(i.code)) return true;
    }
    return false;
}

std::optional<UnderlyingMark> underlying_mark(const hub::QuoteSnapshot& s, bool feed_delayed, Millis received) {
    constexpr Millis kWindowMs = 5000;  // a quote this close to the fill's receipt counts as the price at the fill
    // A delayed quote means a delayed line: IB's snapshot path flags only the quote, and stamps a delayed last price with
    // the local clock, so its time can't tell (the order checks treat it the same way: OrderService::quote).
    if (s.stale || feed_delayed || s.quote_delayed || received <= 0) return std::nullopt;
    const auto near = [received](Millis t) { return t > 0 && qAbs(received - t) <= kWindowMs; };
    const auto price = [](double v) { return std::isfinite(v) && v > 0; };
    if (price(s.bid) && price(s.ask) && s.ask >= s.bid && near(s.quote_time))
        return UnderlyingMark{(s.bid + s.ask) / 2, "mid", s.quote_time};
    if (price(s.last) && near(s.time)) return UnderlyingMark{s.last, "last", s.time};
    return std::nullopt;
}

// ================================================================ TrackedOrder
double TrackedOrder::filled() const {
    // Executions are the record, and a correction replaces what it corrects (so the total can go down); the broker's
    // status count is used only until the first execution arrives.
    if (executions.empty()) return status_filled;
    double q = 0;
    for (const auto& [id, x] : executions) q += x.qty;
    return q;
}

double TrackedOrder::avg_fill() const {
    double q = 0, v = 0;
    for (const auto& [id, x] : executions) {
        q += x.qty;
        v += x.qty * x.price;
    }
    return q > 0 ? v / q : 0;
}

double TrackedOrder::status_ahead() const {
    double seen = 0;
    for (const auto& [id, x] : executions) seen += x.qty;
    const double ahead = status_filled - std::max(seen, status_restored);
    return ahead > kEps ? ahead : 0;
}

double TrackedOrder::fills_missing() const {
    if (executions.empty()) return 0;  // filled() is the status's quantity then
    const double missing = status_filled - filled();
    return missing > kEps ? missing : 0;
}

double TrackedOrder::largest_quantity() const {
    const double qty = std::max(request.quantity, net_floor);
    return pending_amend ? std::max(qty, pending_amend->quantity) : qty;
}

std::optional<double> TrackedOrder::commission() const {
    std::optional<double> c;
    for (const auto& [id, x] : executions)
        if (x.commission) c = c.value_or(0) + *x.commission;
    return c;
}

bool TrackedOrder::working() const { return pending_or_working(state); }

bool TrackedOrder::cancellable() const {
    if (!app_owned || broker_order_id.isEmpty()) return false;
    return state == OrderState::Working || state == OrderState::PartiallyFilled || state == OrderState::PendingReplace ||
           (state == OrderState::Submitting && dispatched);
}

// ================================================================ OrderService
OrderService::OrderService(hub::DataHub& hub, OrderJournal& journal, store::UserStore* user, QObject* parent)
    : QObject(parent), hub_(hub), journal_(journal), user_(user) {
    setProperty("swaLiveUser", "Order ticket");
    if (user_) {
        const auto map = store::get_setting(*user_, store::keys::trading_enabled);
        for (auto it = map.begin(); it != map.end(); ++it) enabled_.insert(it.key(), it.value().typeId() == QMetaType::Bool && it.value().toBool());
        seen_ = store::get_setting(*user_, store::keys::trading_accounts_seen);
        // A stored limit that can't be read is 0, which refuses every opening order until it is set again: the default could
        // be above what the owner chose.
        auto limit = [this](const auto& key) {
            if (!store::setting_damaged(*user_, key)) return store::get_setting(*user_, key);
            qWarning().noquote() << "Orders: the saved" << key.name << "can't be read - opening orders are refused until it is set again";
            return decltype(key.def){};
        };
        limits_.max_contracts = limit(store::keys::trading_max_contracts);
        limits_.max_shares = limit(store::keys::trading_max_shares);
        limits_.max_notional = limit(store::keys::trading_max_notional);
        limits_.market_quote_max_age_s = store::get_setting(*user_, store::keys::trading_market_quote_max_age_s);
        limits_.allow_short_stock = store::get_setting(*user_, store::keys::trading_allow_short_stock);  // unreadable: off
        if (user_->newer_than_build())
            qWarning().noquote() << "Orders: the data folder's store is version" << user_->opened_version() << "and this build knows"
                                 << store::UserStore::known_version() << "- placing and changing orders is off (cancels still work)";
    }
    load_journal(true);
}

OrderService::~OrderService() = default;

Millis OrderService::now() const { return env_.now ? env_.now() : QDateTime::currentMSecsSinceEpoch(); }

void OrderService::set_env(Env env) {
    env_ = std::move(env);
    // The constructor has already read the journal, before any environment was set: the orders it restored take the
    // instruments this store knows now. Idempotent: an id is re-resolved from its code and kind each time.
    for (auto& o : orders_) {
        o.request = current_request(o.request);
        if (o.pending_amend) o.pending_amend = current_request(*o.pending_amend);
    }
}

void OrderService::set_limits(const Limits& in) {
    Limits l = in;
    l.market_quote_max_age_s = store::keys::trading_market_quote_max_age_s.in_range(in.market_quote_max_age_s);
    const Limits was = limits_;
    const bool contracts = l.max_contracts != was.max_contracts, shares = l.max_shares != was.max_shares;
    const bool notional = l.max_notional != was.max_notional, quote_age = l.market_quote_max_age_s != was.market_quote_max_age_s;
    const bool shorts = l.allow_short_stock != was.allow_short_stock;
    if (contracts || shares || notional || quote_age || shorts) {  // else Settings was saved with nothing changed: nothing to redo
        limits_ = l;
        // Every check reads the limits: an op confirmed under the old ones is refused at the router's last look.
        bump_epoch();
    }
    if (!user_) return;
    // One whose last write failed is written again.
    const QStringList unsaved = user_->unsaved_settings();
    auto save = [&](bool changed, const auto& key, auto value) {
        if (changed || unsaved.contains(key.name)) store::set_setting(*user_, key, value);
    };
    save(contracts, store::keys::trading_max_contracts, l.max_contracts);
    save(shares, store::keys::trading_max_shares, l.max_shares);
    save(notional, store::keys::trading_max_notional, l.max_notional);
    save(quote_age, store::keys::trading_market_quote_max_age_s, l.market_quote_max_age_s);
    save(shorts, store::keys::trading_allow_short_stock, l.allow_short_stock);
}

namespace {

// A fingerprint of what an order is checked against in a position list: its completeness, its connection and each
// holding's account, symbol and quantity. Marks and the as-of time change on almost every publish, and they don't change
// the check, so they are left out. Two lists with the same fingerprint are the same for every check.
QByteArray holdings_key(const market::PositionList& p) {
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(QByteArray::number(p.complete ? 1 : 0));
    h.addData(QByteArray::number(qulonglong(p.generation)));
    for (const auto& x : p.positions) {
        h.addData(x.account.toUtf8());
        h.addData(QByteArray("\x1f"));
        h.addData(x.symbol.toUtf8());
        h.addData(QByteArray("\x1f"));
        h.addData(QByteArray::number(x.qty, 'g', 17));
        h.addData(QByteArray("\n"));
    }
    return h.result();
}

}  // namespace

void OrderService::add_router(market::IOrderRouter* router) {
    if (!router || broker(router->broker_id())) return;
    auto b = std::make_unique<Broker>();
    b->router = router;
    b->id = router->broker_id();
    const QString id = b->id;
    b->status_sub = hub_.subscribe(hub::BrokerStatusTopic{id}, this, [this, id](const hub::BrokerStatus& s) { on_status(id, s); });
    b->positions_sub = hub_.subscribe(market::PositionsTopic{id}, this, [this, id](const market::PositionList& p) {
        if (auto* br = broker(id)) {
            const QByteArray key = holdings_key(p);
            if (key != br->holdings_key) bump_epoch();
            br->holdings_key = key;
        }
        Q_EMIT positions_changed(id);
    });
    b->orders_sub = hub_.subscribe(market::OrdersTopic{id}, this, [this, id](const market::OrderUpdate& u) { on_update(id, u); },
                                   hub::Throttle::ordered());
    b->executions_sub = hub_.subscribe(market::ExecutionsTopic{id}, this,
                                       [this, id](const market::Execution& x) { on_execution(id, x); }, hub::Throttle::ordered());
    brokers_.push_back(std::move(b));
    // The journal's open orders for it, so its own first reconcile (on its reconnect) can look up any that ended meanwhile.
    watch_open_orders(*brokers_.back());
    // Orders recorded for this broker before the router existed (the journal at start) belong to it now.
    Q_EMIT accounts_changed();
}

OrderService::Broker* OrderService::broker(const QString& id) const {
    for (const auto& b : brokers_)
        if (b->id == id) return b.get();
    return nullptr;
}

market::IOrderRouter* OrderService::router(const QString& broker_id) const {
    auto* b = broker(broker_id);
    return b ? b->router : nullptr;
}

// ================================================================ accounts
QVector<OrderService::AccountChoice> OrderService::accounts() const {
    QVector<AccountChoice> out;
    QSet<QString> listed;
    for (const auto& b : brokers_)
        for (const auto& a : b->status.accounts) {
            AccountChoice c{b->id, a.account, a.paper, b->status.state == "connected", false};
            c.enabled = account_enabled(b->id, a.account);
            if (!listed.contains(c.key())) out.push_back(c);
            listed.insert(c.key());
        }
    for (const auto& key : seen_) {
        if (listed.contains(key)) continue;
        const int slash = key.indexOf('/');
        if (slash < 0) continue;
        AccountChoice c{key.left(slash), key.mid(slash + 1), market::PaperFlag::Unknown, false, false};
        c.enabled = account_enabled(c.broker, c.account);
        out.push_back(c);
        listed.insert(key);
    }
    return out;
}

void OrderService::set_account_enabled(const QString& broker_id, const QString& account, bool on) {
    enabled_.insert(broker_id + "/" + account, on);
    bump_epoch();
    // This account only: another window of the app may have switched others since this one started.
    if (user_) user_->set_setting_entry(store::keys::trading_enabled.name, broker_id + "/" + account, on);
    Q_EMIT accounts_changed();
}

bool OrderService::account_enabled(const QString& broker_id, const QString& account) const {
    return enabled_.value(broker_id + "/" + account, false);
}

market::PaperFlag OrderService::paper_of(const QString& broker_id, const QString& account) const {
    if (auto* b = broker(broker_id))
        for (const auto& a : b->status.accounts)
            if (a.account == account) return a.paper;
    return market::PaperFlag::Unknown;
}

void OrderService::remember_account(const QString& broker_id, const QString& account) {
    const QString key = broker_id + "/" + account;
    if (seen_.contains(key)) return;
    seen_.push_back(key);
    if (user_) store::set_setting(*user_, store::keys::trading_accounts_seen, seen_);
}

void OrderService::on_status(const QString& id, const hub::BrokerStatus& s) {
    auto* b = broker(id);
    if (!b) return;
    b->status = s;
    for (const auto& a : s.accounts) remember_account(id, a.account);
    Q_EMIT accounts_changed();
    // After every (re)connect: reconcile once per connection generation.
    if (s.state == "connected" && b->router->connection_generation() != b->reconciled_generation) {
        b->reconciled_generation = b->router->connection_generation();
        QPointer<OrderService> self(this);
        QTimer::singleShot(0, this, [self, id] {
            if (self) self->reconcile(id);
        });
    }
}

// ================================================================ positions and quotes
market::PositionList OrderService::positions_of(const QString& broker_id) const {
    return hub_.last(market::PositionsTopic{broker_id}).value_or(market::PositionList{});
}

bool OrderService::positions_complete(const QString& broker_id) const {
    auto* b = broker(broker_id);
    if (!b) return false;
    const auto list = positions_of(broker_id);
    if (!list.complete) return false;
    // A list from an earlier connection is not this one's: it must carry the router's current generation.
    return (!b->router->status_gates_trading() || b->status.state == "connected") &&
           list.generation == b->router->connection_generation();
}

Millis OrderService::positions_as_of(const QString& broker_id) const {
    return positions_complete(broker_id) ? positions_of(broker_id).time : 0;
}

std::optional<double> OrderService::position(const QString& broker_id, const QString& account, const QString& symbol) const {
    if (!positions_complete(broker_id)) return std::nullopt;
    double qty = 0;
    for (const auto& p : positions_of(broker_id).positions)
        if (p.account == account && p.symbol.compare(symbol, Qt::CaseInsensitive) == 0) qty += p.qty;
    return qty;
}

double OrderService::available_to_close(const QString& broker_id, const QString& account, const QString& symbol,
                                        const QString& exclude_ref) const {
    return closable(broker_id, account, symbol, exclude_ref, {});
}

double OrderService::available_without_exits(const QString& bracket_id) const {
    // Any order of it names the account and the symbol; exits placed for a position held have no entry (0024).
    for (const auto& ref : brackets_.value(bracket_id))
        if (const auto* o = order(ref)) return closable(o->broker, o->account, o->request.instrument.code, {}, bracket_id);
    return 0;
}

double OrderService::closable(const QString& broker_id, const QString& account, const QString& symbol, const QString& exclude_ref,
                              const QString& exclude_bracket) const {
    const auto pos = position(broker_id, account, symbol);
    if (!pos || std::abs(*pos) < kEps) return 0;
    const Side closing = *pos > 0 ? Side::Sell : Side::Buy;
    // The broker's positions lag its executions: a closing fill received after the list's "as of" time is not in `pos`
    // yet, so it stays in the netting until a complete list as of a later time arrives. Local receipt times against the
    // list's local as-of time: the broker's own execution clock (second resolution, its own skew) never takes part. A
    // fill with no receipt time (a replay, or read from the journal) was in the list this connection started with.
    const Millis as_of = positions_of(broker_id).time;
    double held_back = 0;
    for (const auto& o : orders_) {
        if (o.broker != broker_id || o.account != account) continue;
        if (o.request.instrument.code.compare(symbol, Qt::CaseInsensitive) != 0 || o.request.side != closing) continue;
        for (const auto& [id, x] : o.executions)
            if (x.received > as_of) held_back += x.qty;
        held_back += status_only(o);
        if (o.order_ref == exclude_ref || !still_open(o)) continue;
        // A bracket's exits count once per bracket, below (B2).
        if (market::is_exit(o.request.bracket_role)) continue;
        // An amend the broker hasn't confirmed may still land: the larger quantity counts until it is known.
        held_back += open_qty(o);
    }
    held_back += bracket_exit_hold(broker_id, account, symbol, closing, exclude_ref, exclude_bracket);
    return std::max(0.0, std::abs(*pos) - held_back);
}

namespace {
// What one exit holds back: its remaining quantity while it is working, pending or Unknown (an amend not yet confirmed at
// the larger quantity); 0 once it ended.
double exit_hold_of(const TrackedOrder& o) {
    if (!(pending_or_working(o.state) || (o.state == OrderState::Unknown && !o.resolved))) return 0;
    return open_qty(o);
}
}  // namespace

double OrderService::bracket_exit_hold(const QString& broker_id, const QString& account, const QString& symbol, Side side,
                                       const QString& exclude_ref, const QString& exclude_bracket) const {
    // Once per bracket, at the larger remaining quantity of its working, pending or Unknown exits, from the moment they are
    // sent and whatever the entry has filled (B2, "Netting and effects"). The two are one OCO pair: counting both would
    // double the hold; counting fewer than the entry's fill could under-count a broker that keeps an exit at full size.
    QHash<QString, double> per_bracket;
    for (const auto& o : orders_) {
        if (!market::is_exit(o.request.bracket_role) || o.order_ref == exclude_ref) continue;
        if (!exclude_bracket.isEmpty() && o.request.bracket_id == exclude_bracket) continue;
        if (o.broker != broker_id || o.account != account || o.request.side != side) continue;
        if (o.request.instrument.code.compare(symbol, Qt::CaseInsensitive) != 0) continue;
        auto& h = per_bracket[o.request.bracket_id];
        h = std::max(h, exit_hold_of(o));
    }
    double total = 0;
    for (double h : per_bracket) total += h;
    return total;
}

const TrackedOrder* OrderService::open_other_side(const QString& broker_id, const QString& account, const market::OrderRequest& r) const {
    for (const auto& o : orders_) {
        if (o.broker != broker_id || o.account != account || o.request.side == r.side || terminal(o.state)) continue;
        if (o.state == OrderState::Unknown && o.resolved) continue;
        if (o.request.instrument.code.compare(r.instrument.code, Qt::CaseInsensitive) != 0) continue;
        // Exits the broker still holds for their entry aren't open yet: it takes them beside that entry.
        if (market::is_exit(o.request.bracket_role)) {
            const auto* e = bracket_leg(o.request.bracket_id, market::BracketRole::Entry);
            if (e && !terminal(e->state) && role_filled(o.request.bracket_id, market::BracketRole::Entry) <= kEps) continue;
        }
        return &o;
    }
    return nullptr;
}

bool OrderService::CloseCheck::fits() const { return need <= available + kEps; }

OrderService::CloseCheck OrderService::close_check(const QString& broker_id, const QString& account, const market::OrderRequest& r,
                                                   const TrackedOrder* target) const {
    CloseCheck c;
    const auto pos = position(broker_id, account, r.instrument.code);
    if (!pos || std::abs(*pos) < kEps || ((*pos > 0) == (r.side == Side::Buy))) return c;
    c.against = true;
    c.held = std::abs(*pos);
    c.available = available_to_close(broker_id, account, r.instrument.code, target ? target->order_ref : QString());
    // An amend names the order's new total: what has filled already left the position (or is held back above).
    c.need = r.quantity - (target ? target->filled() : 0.0);
    return c;
}

market::PositionEffect OrderService::position_effect(const Draft& d) const {
    using market::PositionEffect;
    if (d.kind == market::OrderOp::Cancel) return PositionEffect::Unset;
    const TrackedOrder* target = d.kind == market::OrderOp::Place ? nullptr : order(d.target_ref);
    // A replacement keeps its order's intent: Alpaca's PATCH takes none. An order from before A4 has none, and is decided now.
    if (target && target->request.effect != PositionEffect::Unset) return target->request.effect;
    const auto c = close_check(target ? target->broker : d.request.broker, target ? target->account : d.request.account, d.request, target);
    return c.against && c.fits() ? PositionEffect::Close : PositionEffect::Open;
}

void OrderService::cover_issues(QVector<Issue>& out, const QString& broker_id, const QString& account, const market::OrderRequest& r,
                                const TrackedOrder* target) const {
    if (r.side != Side::Sell) return;
    auto warn = [&](const QString& code, const QString& text) { out.push_back(Issue{Issue::Warning, code, text, {}, false}); };
    const auto option = option_facts(r.instrument);
    const bool stock = !option && !r.instrument.is_option();
    if (!option && !stock) return;
    // Decided afresh, not from the order's pinned intent (an amend of a close whose position has gone is refused, close.only).
    if (option) {
        const auto cc = close_check(broker_id, account, r, target);
        if (cc.against && cc.fits()) return;  // closes a long option: nothing to cover
    }
    if (!positions_complete(broker_id)) {
        // A stock sale gets the positions notice already; a short option can't be checked at all.
        if (option)
            warn("cover.unknown", tr("The broker's positions aren't loaded, so the app can't check that this short %1 is covered. "
                                     "Acknowledge to send it anyway.")
                                      .arg(option->right == 'P' ? tr("put") : tr("call")));
        return;
    }
    const auto list = positions_of(broker_id);
    const auto& positions = list.positions;
    const Millis as_of = list.time;
    const double need_qty = r.quantity - (target ? target->filled() : 0.0);
    const QString root = option ? option->root : r.instrument.code;
    auto same = [](const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) == 0; };
    // This account's orders other than the one being amended, with what each still uses (open, or filled after the list).
    auto each_order = [&](const std::function<void(const TrackedOrder&, double)>& f) {
        for (const auto& o : orders_) {
            if (o.broker != broker_id || o.account != account || (target && o.order_ref == target->order_ref)) continue;
            if (const double q = cover_qty(o, as_of); q > kEps) f(o, q);
        }
    };
    // An option sold to open: an app order whose intent isn't Close (an outside one has none, and counts).
    auto sells_to_open = [](const TrackedOrder& o, QChar right, const std::optional<Occ>& f) {
        return f && f->right == right && o.request.side == Side::Sell && o.request.effect != market::PositionEffect::Close;
    };
    // Shares already promised: 100 per short call held on the root, and per call being sold to open.
    auto calls_needing_shares = [&] {
        double shares = 0;
        for (const auto& p : positions) {
            if (p.account != account || p.kind != InstrumentKind::Option || p.qty > -kEps) continue;
            const auto o = market::symbology::parse_occ(p.symbol);
            if (o && o->right == 'C' && same(o->root, root)) shares += std::abs(p.qty) * position_multiplier(p);
        }
        each_order([&](const TrackedOrder& o, double q) {
            const auto f = option_facts(o.request.instrument);
            if (sells_to_open(o, 'C', f) && same(f->root, root)) shares += q * order_multiplier(o.request);
        });
        return shares;
    };
    double shares_held = 0;
    for (const auto& p : positions)
        if (p.account == account && (p.kind == InstrumentKind::Stock || p.kind == InstrumentKind::Etf) && same(p.symbol, root))
            shares_held += p.qty;
    shares_held = std::max(0.0, shares_held);
    // Working sales, and those filled since the list. A bracket's two exits are one: only one of them sells, so what they can
    // still sell counts once, as in bracket_exit_hold (0024; counted twice, a covered call was warned about).
    double shares_in_sells = 0;
    QHash<QString, double> exits_open;
    each_order([&](const TrackedOrder& o, double q) {
        if (option_facts(o.request.instrument) || o.request.side != Side::Sell || !same(o.request.instrument.code, root)) return;
        shares_in_sells += q;
        if (!market::is_exit(o.request.bracket_role) || !still_open(o)) return;
        shares_in_sells -= open_qty(o);
        auto& open = exits_open[o.request.bracket_id];
        open = std::max(open, open_qty(o));
    });
    for (double open : exits_open) shares_in_sells += open;

    if (stock) {
        const double calls = calls_needing_shares();
        if (calls < kEps) return;
        const double left = shares_held - shares_in_sells - need_qty;
        if (left + kEps < calls)
            warn("cover.stock", tr("This sale would leave short calls on %1 uncovered: they need %2 shares, and %3 would be left "
                                   "after it and the working sales. Acknowledge to send it anyway.")
                                    .arg(root, qty_text(calls), qty_text(std::max(0.0, left))));
        return;
    }
    const double mult = order_multiplier(r);
    if (option->right == 'C') {
        const double promised = calls_needing_shares() + shares_in_sells;
        const double free_shares = std::max(0.0, shares_held - promised);
        const double need = need_qty * mult;
        if (need > free_shares + kEps)
            warn("cover.call", tr("Uncovered short call: it needs %1 shares of %2, and %3 are free (%4 held, %5 already cover short "
                                  "calls or are in working sales). Acknowledge to send it anyway.")
                                   .arg(qty_text(need), root, qty_text(free_shares), qty_text(shares_held),
                                        qty_text(std::min(shares_held, promised))));
        return;
    }
    // A put: secured by cash, less what secures the short puts held and the puts being sold to open.
    const auto summary = hub_.last(market::AccountSummaryTopic{broker_id, account});
    if (!summary || !summary->cash) {
        warn("cover.unknown", tr("The account's cash isn't read yet, so the app can't check that this short put is secured. "
                                 "Acknowledge to send it anyway."));
        return;
    }
    double secured = 0;
    for (const auto& p : positions) {
        if (p.account != account || p.kind != InstrumentKind::Option || p.qty > -kEps) continue;
        const auto o = market::symbology::parse_occ(p.symbol);
        if (o && o->right == 'P') secured += o->strike * std::abs(p.qty) * position_multiplier(p);
    }
    each_order([&](const TrackedOrder& o, double q) {
        const auto f = option_facts(o.request.instrument);
        if (sells_to_open(o, 'P', f)) secured += f->strike * q * order_multiplier(o.request);
    });
    const double cash = *summary->cash;
    const double free_cash = std::max(0.0, cash - secured);
    const double need = option->strike * need_qty * mult;
    if (need > free_cash + kEps)
        warn("cover.put", tr("Short put not secured by cash: it needs %1, and %2 is free (%3 cash, %4 already secures short "
                             "puts or working put sales). Acknowledge to send it anyway.")
                              .arg(fmt::money(need), fmt::money(free_cash), fmt::money(cash), fmt::money(secured)));
}

std::optional<double> OrderService::estimate_price(const Instrument& in, market::Side side) const {
    const auto q = quote(in);
    if (!q) return std::nullopt;
    return market::price_for(*q, side, market::Strictness::Estimate, now(), freshness_ms_).price;
}

std::optional<market::MarketQuote> OrderService::quote(const Instrument& in) const {
    if (env_.quote) return env_.quote(in);
    if (!in.id) return std::nullopt;
    // Stocks and options alike: QuoteService's snapshot, which exists while a consumer holds the instrument (the
    // order ticket, a position in the portfolio). An option's bid, ask and last come from its OptionTickTopic.
    market::MarketQuote q;
    const auto s = hub_.last(hub::SnapshotTopic{in.id});
    if (!s) return std::nullopt;
    q.bid = s->bid;
    q.ask = s->ask;
    q.last = s->last;
    q.bid_time = q.ask_time = s->quote_time;
    q.last_time = s->time;
    q.stream = s->quote_origin == hub::FieldOrigin::Stream;
    q.delayed = s->quote_delayed;
    q.provider = s->provider;
    q.quote_provider = s->quote_provider;
    if (const auto f = hub_.last(hub::FeedStatusTopic{in.id})) {
        q.feed = f->state;
        if (f->state == "delayed") q.delayed = true;
    }
    return q;
}

// ================================================================ validation
QVector<Issue> OrderService::validate(const Draft& d, const QSet<QString>& acks) const { return validate_order(d, acks); }

std::optional<Issue> OrderService::account_refusal(const QString& broker_id, const QString& account, bool for_cancel) const {
    auto refuse = [](const QString& code, const QString& text, const QString& setting = {}) {
        return Issue{Issue::Refusal, code, text, setting, false};
    };
    auto* b = broker(broker_id);
    if (!b) return refuse("broker.none", tr("No order router is connected for this account's broker."));
    if (const QString why = b->router->trading_blocked(); !why.isEmpty()) return refuse("broker.blocked", why);
    bool on_login = false;
    for (const auto& a : b->status.accounts) on_login = on_login || a.account == account;
    if (!on_login || (b->router->status_gates_trading() && b->status.state != "connected"))
        return refuse("account.missing", tr("Account %1 is not on the broker's current login.").arg(base::mask_account(account)));
    const auto paper = paper_of(broker_id, account);
    // Unknown stops everything, a cancel too (the plan's rule): the app can't tell which account kind it would touch.
    if (paper == market::PaperFlag::Unknown)
        return refuse("account.unknown",
                      tr("The broker doesn't say whether account %1 is paper or live, so it can't trade.").arg(base::mask_account(account)));
    if (for_cancel) return std::nullopt;  // a cancel only reduces risk: no switch and no sign-off needed
    // A data folder a newer build has opened (B10, 0018 "Older builds"): its journal may hold orders this build can't read in
    // full (an option exit's condition), so nothing is placed or changed from it. A cancel still works.
    if (user_ && user_->newer_than_build())
        return refuse("store.newer", tr("This data folder was last used by a newer version of the app, whose orders this version may "
                                        "not read in full. Placing and changing orders is off here: use the newer version. "
                                        "Cancelling still works."));
    // An order that is still open may be missing here: it would be sent again, or left out of what a close may sell.
    if (journal_unread_)
        return refuse("journal.unread", tr("The app couldn't read all of its order record, so open orders may be missing here. Placing "
                                           "and changing orders is off. Restart the app to try again. Until it can read the record, place, "
                                           "change and close with the broker. Orders the app still shows as its own can be cancelled "
                                           "here, any others only with the broker."));
    if (paper == market::PaperFlag::Live && !live_signed_off_)
        return refuse("account.live", tr("Live trading is not available yet: it needs the owner's sign-off after the paper run."));
    if (!account_enabled(broker_id, account))
        return refuse("account.off",
                      tr("Trading is off for %1 account %2. Turn it on in Settings → Trading.")
                          .arg(paper == market::PaperFlag::Live ? tr("live") : tr("paper"), base::mask_account(account)),
                      "trading");
    return std::nullopt;
}

QVector<Issue> OrderService::validate_order(const Draft& d, const QSet<QString>& acks, bool as_leg) const {
    (void)acks;
    QVector<Issue> out;
    auto add = [&](Issue::Level level, const QString& code, const QString& text, const QString& setting = {}, bool hl = false) {
        out.push_back(Issue{level, code, text, setting, hl});
    };
    // A bracket's leg is placed only with its bracket (submit_bracket): alone it would skip the checks an exit leaves to its
    // entry, join the bracket and be netted as its exit (B2).
    if (d.kind == market::OrderOp::Place && !as_leg &&
        (d.request.bracket_role != market::BracketRole::None || !d.request.bracket_id.isEmpty() || !d.request.parent_ref.isEmpty() ||
         d.request.exits_only)) {
        add(Issue::Refusal, "bracket.single", tr("A bracket's order can only be placed with its bracket."));
        return out;
    }
    const TrackedOrder* target = nullptr;
    if (d.kind != market::OrderOp::Place) {
        target = order(d.target_ref);
        if (!target) {
            add(Issue::Refusal, "order.missing", tr("The order is no longer known."));
            return out;
        }
        if (!target->app_owned) {
            add(Issue::Refusal, "order.outside", tr("This order was placed outside the app; only the app that placed it can change it."));
            return out;
        }
        if (target->changed_outside && d.kind == market::OrderOp::Amend) {
            if (target->conditions_outside)
                add(Issue::Refusal, "order.changed_outside",
                    tr("This order's conditions were changed outside the app. Change it where it was changed, or cancel it here."));
            else
                add(Issue::Refusal, "order.changed_outside",
                    tr("This order was changed outside the app to another type (%1). Change it where it was changed, or cancel it here.")
                        .arg(market::order_type_code(target->request.type)));
            return out;
        }
        // An amend or cancel goes by the broker's order id, which names the order only for the client that placed it: sent as
        // another client (the client id was changed since), it would reach that client's order with the same id, or none.
        if (const auto* tb = broker(target->broker); tb && tb->router && !target->client_id.isEmpty()) {
            if (const QString as = tb->router->client_id(); !as.isEmpty() && as != target->client_id) {
                add(Issue::Refusal, "order.client",
                    tr("This order was placed as API client %1, and the app now connects as client %2, so the broker would apply the "
                       "change to a different order. Change it in the broker's own app, or set the client id back to %1.")
                        .arg(target->client_id, as));
                return out;
            }
        }
        if (d.kind == market::OrderOp::Amend && !target->request.instrument.valid()) {
            add(Issue::Refusal, "order.instrument",
                tr("This order's symbol isn't in the current symbol list, so it can't be changed here. Cancel it instead."));
            return out;
        }
        if (target->state == OrderState::Unknown) {
            add(Issue::Refusal, "order.unknown", tr("The order's state is Unknown. Check again or resolve it first."));
            return out;
        }
        if (!target->working() || target->state == OrderState::PendingCancel ||
            (d.kind == market::OrderOp::Amend && target->state == OrderState::PendingReplace)) {
            add(Issue::Refusal, "order.done", tr("The order is %1 and can't be changed.").arg(market::order_state_name(target->state)));
            return out;
        }
        if (d.kind == market::OrderOp::Cancel && !target->cancellable()) {
            add(Issue::Refusal, "order.notyet",
                tr("The broker hasn't identified this order yet, so it can't be cancelled by its id. Cancel it once it shows Working."));
            return out;
        }
        if (d.kind == market::OrderOp::Amend && target->pending_amend) {
            add(Issue::Refusal, "order.amend.pending",
                tr("An earlier change to this order isn't confirmed by the broker yet, and may still take effect. Check again, "
                   "or cancel the order."));
            return out;
        }
    }
    const QString broker_id = target ? target->broker : d.request.broker;
    const QString account = target ? target->account : d.request.account;
    const bool cancel = d.kind == market::OrderOp::Cancel;
    if (const auto why = account_refusal(broker_id, account, cancel)) {
        out.push_back(*why);
        return out;
    }
    auto* b = broker(broker_id);
    const auto paper = paper_of(broker_id, account);
    const bool allowed = paper != market::PaperFlag::Unknown && (paper != market::PaperFlag::Live || live_signed_off_) && account_enabled(broker_id, account);
    if (allowed)
        add(Issue::Pass, "account.on", tr("Trading is on for this %1 account").arg(paper == market::PaperFlag::Live ? tr("LIVE") : tr("paper")));
    else
        add(Issue::Notice, "cancel.off", tr("Trading is off for this account; cancelling is still allowed, because it only reduces risk."));
    if (cancel && target && is_exit_pair(target->request.bracket_id)) {
        // Exits with no entry (0024): what the position keeps, whichever way this broker links them.
        if (const QString text = exit_pair_cancel_text(*target); !text.isEmpty()) add(Issue::Notice, "bracket.exit_alone", text);
    } else if (cancel && target && !target->request.bracket_id.isEmpty() && b && b->router && b->router->capabilities().cancel_cancels_bracket) {
        // On Alpaca a cancel of one order of a bracket cancels its whole group (B4). A notice, not a warning: a cancel takes
        // no acknowledgement and is never blocked (it only reduces risk); the Orders panel asks with this text first.
        const auto* e = bracket_leg(target->request.bracket_id, market::BracketRole::Entry);
        const bool bought = e && e->filled() > kEps;
        const bool option = target->request.instrument.is_option();
        QString text;
        if (market::is_exit(target->request.bracket_role))
            text = bought ? tr("This broker cancels the whole bracket with this order: the other exit is cancelled too, and the position is "
                               "left with no exit. Cancel both?")
                          : tr("This broker cancels the whole bracket with this order: the entry and the other exit are cancelled too.");
        else
            text = bought ? tr("This broker cancels the whole bracket with its entry: the exits of the %1 already filled are cancelled "
                               "too, and those %1 are left with no exit. Cancel all three?").arg(option ? tr("contracts") : tr("shares"))
                          : tr("This broker cancels the whole bracket with its entry: both exits are cancelled too.");
        add(Issue::Notice, "bracket.cancel_all", text);
    } else if (cancel && target && market::is_exit(target->request.bracket_role) && live_order(*target)) {
        // One exit cancelled alone (B8): what the position, or what the entry may still buy, keeps. A notice: a cancel is
        // never blocked here; the Orders panel asks with this text, and the chart's × refuses while the entry may fill.
        const QString& id = target->request.bracket_id;
        const bool stop = target->request.bracket_role == market::BracketRole::StopLoss;
        const auto* e = bracket_leg(id, market::BracketRole::Entry);
        const auto* other = bracket_leg(id, stop ? market::BracketRole::TakeProfit : market::BracketRole::StopLoss);
        const double held = role_filled(id, market::BracketRole::Entry) - role_filled(id, market::BracketRole::TakeProfit) -
                            role_filled(id, market::BracketRole::StopLoss);
        const QString what = stop ? tr("stop loss") : tr("take profit");
        const QString none = stop ? tr("no stop") : tr("no target");
        const bool option = target->request.instrument.is_option();
        const QString n = qty_text(held) + (option ? (held == 1 ? tr(" contract") : tr(" contracts")) : (held == 1 ? tr(" share") : tr(" shares")));
        // IB: the two exits are one group, so this cancel takes the other exit too (the entry stays).
        const bool takes_other = b && b->router && b->router->capabilities().exit_cancel_cancels_other && other && live_order(*other);
        QString text;
        if (takes_other) {
            const QString other_what = stop ? tr("take profit") : tr("stop loss");
            // Seen on IB paper with the entry filled; with the entry still open, IB is expected to do the same (QB1, B3).
            if (e && entry_may_fill(*e))
                text = held > kEps ? tr("This broker is expected to cancel the %1 with the %2, but not the entry, which may still fill: "
                                        "the position (%3 held) and what the entry may still buy would have no exit. Cancel both "
                                        "exits anyway?")
                                         .arg(other_what, what, n)
                                   : tr("This broker is expected to cancel the %1 with the %2, but not the entry, which may still fill: "
                                        "what it buys would have no exit. Cancel both exits anyway?")
                                         .arg(other_what, what);
            else if (held > kEps)
                text = tr("This broker cancels the %1 with the %2: the position (%3 held) would stay open with no exit. Cancel both "
                          "exits?").arg(other_what, what, n);
        } else if (e && entry_may_fill(*e))
            text = held > kEps ? tr("The position (%1 held) and what the entry may still buy would have %2. Cancel the %3 anyway?")
                                     .arg(n, none, what)
                               : tr("The entry may still fill: what it buys would have %1. Cancel the %2 anyway?").arg(none, what);
        else if (held > kEps)
            text = other && live_order(*other)
                       ? tr("The position (%1 held) would keep the %2 but have %3. Cancel the %4?")
                             .arg(n, stop ? tr("take profit") : tr("stop loss"), none, what)
                       : tr("The position (%1 held) would stay open with no exit. Cancel the %2?").arg(n, what);
        if (!text.isEmpty()) add(Issue::Notice, "bracket.exit_alone", text);
    }
    if (cancel) return out;

    const auto& r = d.request;
    const auto caps = b->router->capabilities();
    // A bracket's exit (B2): it closes the position its entry opens, so the checks against the market, the position and the
    // limits are the entry's. While it waits for the entry (always, before it is sent) its stop isn't checked against the
    // market either: the market may be on either side of it until the entry fills.
    const bool exit = market::is_exit(r.bracket_role);
    const bool exit_held = exit && (!target || held(*target));
    // 0024: one exit alone, for a position held. It may only close, for its whole life.
    const bool closes_only = r.closes_only;
    // An ordinary order placed to close must still close at every later change: with its position gone, the change would send
    // an opening order. One from outside the app has no recorded intent and is decided afresh. A bracket's exit has its own
    // rules. Between a new order's confirmation and its send, submit's own check decides (0013: options only).
    const bool must_close = closes_only || (target && !exit && target->request.effect == market::PositionEffect::Close);
    const bool lone_trigger = closes_only && r.bracket_role == market::BracketRole::None && r.instrument.is_option() && r.side == Side::Sell &&
                              (!target || target->request.effect == market::PositionEffect::Close);
    if (target && !target->request.bracket_id.isEmpty()) {
        // A leg of a working bracket: an ordinary amend of that one order, where the broker allows it. Its quantity stays the
        // bracket's, and the prices stay in order.
        if (!caps.bracket_leg_modify) {
            add(Issue::Refusal, "bracket.modify", tr("This broker doesn't let a bracket's orders be changed. Cancel and place a new bracket."));
            return out;
        }
        if (std::abs(r.quantity - target->request.quantity) > kEps)
            add(Issue::Refusal, "bracket.quantity", tr("A bracket order's quantity can't be changed here: only its price."));
        // Exits with no entry (0024) have their own rule; a bracket that lost its entry doesn't, and stays refused below.
        const bool pair = is_exit_pair(target->request.bracket_id);
        if (pair) exit_pair_amend_issues(out, r, *target);
        else bracket_exit_left_issues(out, r, *target);
        const auto* e = bracket_leg(target->request.bracket_id, market::BracketRole::Entry);
        const auto* tp = bracket_leg(target->request.bracket_id, market::BracketRole::TakeProfit);
        const auto* sl = bracket_leg(target->request.bracket_id, market::BracketRole::StopLoss);
        // A change is sent only to a bracket the broker has confirmed whole: each leg reported by the broker itself, none
        // in doubt or rejected. On IB a modify transmits, so a modify of an entry TWS holds untransmitted (its stop never
        // arrived) would send the entry without its stop (B3).
        if (!pair && (!broker_confirmed(e) || !broker_confirmed(tp) || !broker_confirmed(sl)))
            add(Issue::Refusal, "bracket.incomplete",
                tr("The broker hasn't confirmed every order of this bracket, so none of them can be changed. Cancel it if it "
                   "doesn't settle."));
        if (e && tp && sl) {
            // A sibling's amend that isn't confirmed yet may still land: the rule holds against both its prices.
            for (const TrackedOrder* other : {e, tp, sl})
                if (other->order_ref != target->order_ref && other->pending_amend) {
                    add(Issue::Refusal, "bracket.amend.pending",
                        tr("Another order of this bracket has a change the broker hasn't confirmed yet. Wait for it, then try again."));
                    break;
                }
            auto pick = [&](const TrackedOrder* o) { return o->order_ref == target->order_ref ? r : o->request; };
            // Once the entry has filled anything, only the exits' order holds, unless it is the entry being changed with
            // quantity still to buy: that part must stay inside the exits.
            const bool entry_target = target->order_ref == e->order_ref;
            const bool filled = role_filled(target->request.bracket_id, market::BracketRole::Entry) > kEps;
            // Decision 0020: an option bracket is checked by the basis its legs carry, never by whether they have triggers.
            // A group that isn't one the app places (as held, or as it would be after this change) is never changed.
            QString shape = market::bracket_shape_problem(e->request, tp->request, sl->request);
            if (shape.isEmpty()) shape = market::bracket_shape_problem(pick(e), pick(tp), pick(sl));
            if (!shape.isEmpty()) {
                add(Issue::Refusal, "bracket.amend.shape",
                    tr("This bracket's orders don't fit together as one the app places (%1), so none of them can be changed. "
                       "Cancel it if it is still working.").arg(shape));
            } else if (e->request.instrument.is_option() && e->request.exit_basis == market::ExitBasis::Premium) {
                // On the option's own price, as a stock bracket's: the prices in order. A change of the entry still to fill,
                // or of the stop, is checked on the option's quote as the placement was (this broker's own, streaming,
                // strict, on a live account); and while the exits are held, the stop below the bid whatever the entry. An
                // active stop's side of the market is its own check below.
                bracket_price_issues(out, pick(e), pick(tp), pick(sl), filled && !entry_target);
                const bool stop_target = target->order_ref == sl->order_ref;
                if ((entry_target && !filled) || stop_target)
                    if (const QString why = premium_quote_problem(pick(e)); !why.isEmpty())
                        add(Issue::Refusal, "bracket.option.quote",
                            tr("A live option bracket's stop is checked against this broker's live quote for the option: %1.").arg(why));
                if (!filled && (entry_target || stop_target)) premium_stop_bid_issues(out, pick(e), pick(sl));
            } else if (e->request.instrument.is_option()) {
                // B10: an option bracket's exits are ordered by their levels on the underlying; the entry's price is the
                // option's and bounds nothing. A moved level is checked against the underlying by the trigger rule below.
                trigger_order_issue(out, pick(tp), pick(sl));
                // An entry changed while its exits wait: when it fills, an exit whose level is already reached sells at
                // once. The exits' levels are checked against the underlying now, as at the placement.
                if (entry_target && !filled)
                    for (const auto* x : {tp, sl})
                        if (x->request.trigger && live_order(*x))
                            trigger_now_issues(out, *x->request.trigger, target->broker, market::bracket_role_key(x->request.bracket_role) + ".trigger",
                                               x == tp ? tr("Take profit") : tr("Stop loss"));
            } else {
                bracket_price_issues(out, pick(e), pick(tp), pick(sl), filled && !entry_target);
                // An entry changed so that it trades at once, its exits still held: the same check as a new bracket's, so
                // the stop isn't already through the market when the entry fills (B8).
                if (entry_target && !filled) entry_fill_stop_issues(out, r, pick(sl));
            }
        } else if (!pair && target->request.instrument.is_option()) {
            add(Issue::Refusal, "bracket.amend.shape",
                tr("An order of this bracket is missing, so none of them can be changed. Cancel it if it is still working."));
        }
    }
    if (target) {
        const double filled = target->filled();
        if (!(r.quantity > filled + kEps)) {
            add(Issue::Refusal, "amend.quantity",
                tr("The total quantity must be more than the %1 already filled.").arg(qty_text(filled)));
        }
        auto same = [](double a, double b) { return (std::isnan(a) && std::isnan(b)) || std::abs(a - b) < kEps; };
        const bool same_price = same(r.limit_price, target->request.limit_price) && same(r.stop_price, target->request.stop_price) &&
                                market::same_trigger(r.trigger, target->request.trigger);
        if (std::abs(r.quantity - target->request.quantity) < kEps && same_price)
            add(Issue::Refusal, "amend.nochange", tr("Nothing to change: the quantity and price are the same."));
        // B9: an amend may move a trigger's level, nothing else of it. Added, dropped, or watching another contract, side,
        // price kind or session, the exit would fire where the owner didn't confirm it (or, without one, at once).
        if (!market::same_trigger_shape(r.trigger, target->request.trigger))
            add(Issue::Refusal, "amend.trigger", tr("A change can move the price this order waits for, but not add, remove or redirect it."));
        // Decision 0020: nor change what an option bracket's exit prices are in.
        if (r.exit_basis != target->request.exit_basis)
            add(Issue::Refusal, "amend.basis", tr("A change can't turn an exit on one price into an exit on another."));
        if (r.exits_only != target->request.exits_only)
            add(Issue::Refusal, "amend.exits_only", tr("A change can't move an order into or out of a position's pair of exits."));
        if (r.closes_only != target->request.closes_only)
            add(Issue::Refusal, "amend.closes_only", tr("A change can't decide whether an order may only close a position."));
    }
    if (!caps.order_types.contains(r.type)) add(Issue::Refusal, "type", tr("The broker doesn't take this order type here."));
    if (!caps.tifs.contains(r.tif)) add(Issue::Refusal, "tif", tr("The broker doesn't take this time in force here."));
    if (r.instrument.is_option() && !caps.options) add(Issue::Refusal, "options", tr("The broker doesn't take option orders here."));
    // B9: an order that waits for another contract's price. Only the exits of an option do: a bracket's (B10), and those of a
    // position held, the pair or one alone (0024), on a broker that holds the condition (IB). The routers refuse one they can't hold too (op_problem).
    if (r.trigger) {
        if (!caps.conditional_exits)
            add(Issue::Refusal, "trigger.broker", tr("The broker can't hold an order that waits for another contract's price."));
        else if (!(market::is_exit(r.bracket_role) || lone_trigger) || !r.instrument.is_option())
            add(Issue::Refusal, "trigger.where", tr("Only an option bracket's exits wait for the underlying's price."));
        else if (r.trigger->contract_ref.isEmpty() || !market::valid_price(r.trigger->price))
            add(Issue::Refusal, "trigger.incomplete", tr("The price this exit waits for is incomplete: its contract or its level is missing."));
        else if (target && target->request.trigger && std::abs(r.trigger->price - target->request.trigger->price) > kEps)
            trigger_move_issues(out, r, broker_id);  // B10: a level moved (a dragged exit line)
        else if (!target && lone_trigger) {
            if (!r.instrument.underlying || r.trigger->instrument != r.instrument.underlying)
                add(Issue::Refusal, "bracket.option.underlying", tr("The exits must wait for the price of this option's own underlying."));
            if (r.type != market::OrderType::Market && r.type != market::OrderType::Limit)
                add(Issue::Refusal, "bracket.option.exit_type", tr("An exit that waits for the underlying's price is a market or limit order."));
            trigger_move_issues(out, r, broker_id);
        }
    }
    if (r.contract.ref.isEmpty()) {
        add(Issue::Refusal, "contract.unresolved", tr("The broker hasn't identified this contract."));
        return out;
    }
    if (!r.contract.tradable) {
        add(Issue::Refusal, "contract.untradable", r.contract.message.isEmpty() ? tr("The broker says this contract can't be traded.") : r.contract.message);
        return out;
    }
    if (!r.contract.standard) {
        add(Issue::Refusal, "contract.adjusted", tr("Adjusted or non-standard contracts can't be traded in this version."));
        return out;
    }
    const bool option = r.instrument.is_option();
    if (!(std::isfinite(r.quantity) && r.quantity > 0)) {
        add(Issue::Refusal, "quantity", tr("Enter a quantity above zero."));
        return out;
    }
    if (option && (!market::whole_number(r.quantity) || r.quantity < 1)) add(Issue::Refusal, "quantity.whole", tr("Options trade in whole contracts."));
    if (!option && !market::whole_number(r.quantity)) add(Issue::Refusal, "quantity.whole", tr("Shares must be a whole number."));
    const double mult = r.contract.multiplier > 0 ? r.contract.multiplier : std::max(1.0, r.instrument.multiplier);
    const Millis t = now();
    const auto q = quote(r.instrument);
    std::optional<double> price;
    // A price above zero on the contract's tick ladder: the limit price under the codes "price", "price.ladder" and
    // "price.tick", the stop price (B1) under "stop", "stop.ladder" and "stop.tick".
    auto ladder_check = [&](double v, const QString& code, const QString& enter, const QString& pass) {
        if (!(std::isfinite(v) && v > 0)) {
            add(Issue::Refusal, code, enter);
        } else if (r.contract.ladder.tiers.isEmpty()) {
            add(Issue::Refusal, code + ".ladder", tr("No tick rule is known for this contract, so the price can't be checked."));
        } else if (!r.contract.ladder.on_ladder(v)) {
            const double down = r.contract.ladder.step(v, -1), up = r.contract.ladder.step(v, 1);
            add(Issue::Refusal, code + ".tick", tr("%1 is not a valid price for this contract (nearest: %2 or %3).").arg(v).arg(down).arg(up));
        } else {
            add(Issue::Pass, code + ".tick", pass);
            return true;
        }
        return false;
    };
    bool limit_ok = false, stop_ok = false;
    if (market::has_limit(r.type)) {
        limit_ok = ladder_check(r.limit_price, "price", tr("Enter a limit price above zero."), tr("Limit price on the contract's tick ladder"));
        if (limit_ok) price = r.limit_price;
    }
    if (market::has_stop(r.type)) {
        stop_ok = ladder_check(r.stop_price, "stop", tr("Enter a stop price above zero."), tr("Stop price on the contract's tick ladder"));
        // A stop fills at the market once touched: its value is estimated at the stop. A stop-limit's at its limit.
        if (stop_ok && r.type == market::OrderType::Stop) price = r.stop_price;
    }
    if (r.type == market::OrderType::StopLimit && limit_ok && stop_ok) {
        // A buy stop-limit buys at most at its limit once the stop is touched, so the limit can't be below the stop; a sell's
        // can't be above it. How far the other way is the owner's choice.
        const bool wrong = r.side == Side::Buy ? r.limit_price < r.stop_price - kEps : r.limit_price > r.stop_price + kEps;
        if (wrong)
            add(Issue::Refusal, "stoplimit.side",
                r.side == Side::Buy ? tr("A buy stop-limit's limit (%1) can't be below its stop (%2).").arg(fmt::price(r.limit_price), fmt::price(r.stop_price))
                                    : tr("A sell stop-limit's limit (%1) can't be above its stop (%2).").arg(fmt::price(r.limit_price), fmt::price(r.stop_price)));
    }
    // An amend that keeps the stop isn't checked against the market again: the stop was checked when it was set, and the
    // market may since have touched it (a triggered stop-limit is a working limit order whose limit can still change).
    const bool stop_unchanged = target && market::has_stop(target->request.type) && std::abs(r.stop_price - target->request.stop_price) < kEps;
    if (stop_ok && !stop_unchanged && !exit_held) {
        // A stop on the wrong side of the market would trigger at once: a buy stop must be above the ask, a sell stop below
        // the bid. A stop that triggers becomes a market order, so a live one is checked against a fresh real-time quote by
        // the live market order's own age limit (a delayed or old quote could hide that the market is already past it),
        // and refused without one. A paper one uses the estimate and gets a notice without a quote.
        const bool live = paper == market::PaperFlag::Live;
        const auto check = !q ? market::PriceCheck{std::nullopt, tr("No quote")}
                         : live ? market::price_for(*q, r.side, market::Strictness::Strict, t, limits_.market_quote_max_age_s * 1000)
                                : market::price_for(*q, r.side, market::Strictness::Estimate, t, freshness_ms_);
        const auto mkt = check.price;
        if (!mkt) {
            if (live)
                add(Issue::Refusal, "stop.quote",
                    tr("A live stop needs a fresh real-time quote to check that it won't trigger at once: %1.").arg(check.reason));
            else
                add(Issue::Notice, "stop.quote", tr("No quote to check the stop price against: it may trigger at once."));
        } else if (r.side == Side::Buy ? r.stop_price <= *mkt + kEps : r.stop_price >= *mkt - kEps) {
            add(Issue::Refusal, "stop.side",
                r.side == Side::Buy ? tr("A buy stop at %1 is at or below the ask (%2), so it would trigger at once.").arg(fmt::price(r.stop_price), fmt::price(*mkt))
                                    : tr("A sell stop at %1 is at or above the bid (%2), so it would trigger at once.").arg(fmt::price(r.stop_price), fmt::price(*mkt)));
        } else {
            add(Issue::Pass, "stop.side", tr("Stop on the right side of the market"));
        }
        // A stop-limit the market has reached is a working limit order: its new limit, past the new stop, would trade at
        // once instead of waiting. The app isn't told of the trigger, so the market at or past the old stop stands for it.
        if (target && target->request.type == market::OrderType::StopLimit && mkt &&
            (r.side == Side::Buy ? *mkt >= target->request.stop_price - kEps : *mkt <= target->request.stop_price + kEps))
            add(Issue::Refusal, "amend.triggered",
                tr("The market (%1) has reached this order's stop (%2), so it may be a working limit order already, and a new "
                   "stop would not make it wait. Change only its limit or quantity, or cancel it.")
                    .arg(fmt::price(*mkt), fmt::price(target->request.stop_price)));
    }
    // A market order that waits for another price (an option bracket's exit, B10) doesn't trade now: the session and the
    // quote it would trade at are the broker's when the price is reached (the trigger's regular-hours flag says when).
    if (r.type == market::OrderType::Market && !r.trigger) {
        const auto session = env_.regular_session ? env_.regular_session(r.instrument, t) : std::nullopt;
        if (!session || !*session) add(Issue::Refusal, "market.session", tr("Market orders are taken during the regular session only."));
        if (paper == market::PaperFlag::Live) {
            // A live market order's price must be fresh by its own, tighter limit, not by the display preference.
            const auto strict = q ? market::price_for(*q, r.side, market::Strictness::Strict, t, limits_.market_quote_max_age_s * 1000)
                                  : market::PriceCheck{std::nullopt, tr("No quote")};
            if (!strict.price) add(Issue::Refusal, "market.quote", tr("A live market order needs a fresh real-time quote: %1.").arg(strict.reason));
            else {
                add(Issue::Pass, "market.quote", tr("Fresh real-time %1 to trade at").arg(r.side == Side::Buy ? tr("ask") : tr("bid")));
                price = strict.price;
            }
        } else if (q) {
            price = market::price_for(*q, r.side, market::Strictness::Estimate, t, freshness_ms_).price;
        }
    }
    // A broker that takes an open-or-close intent never gets a guessed one (Alpaca decision 7): a new option order waits
    // for this connection's positions, and for a list newer than the last fill on the contract. An amend keeps its intent.
    if (option && caps.position_intent && !target && !exit) {
        if (!positions_complete(broker_id)) {
            add(Issue::Refusal, "intent.positions",
                tr("The broker's positions aren't loaded, so the app can't tell whether this option order opens or closes a "
                   "position. Wait for them, then try again."));
        } else {
            const Millis as_of = positions_of(broker_id).time;
            for (const auto& o : orders_) {
                if (o.broker != broker_id || o.account != account || o.request.instrument.code.compare(r.instrument.code, Qt::CaseInsensitive) != 0)
                    continue;
                bool newer = false;
                for (const auto& [id, x] : o.executions) newer = newer || x.received > as_of;
                if (newer) {
                    add(Issue::Refusal, "intent.fill",
                        tr("A fill on this contract isn't in the broker's positions yet, so the app can't tell whether this "
                           "order opens or closes. Try again in a moment."));
                    break;
                }
            }
        }
    }
    // Covered close: against a complete position, net of every working, pending and Unknown closing order. An order that
    // would close more than is free is refused, so no order takes a position through zero (Alpaca decision 7).
    bool closing = false;
    if (exit) {
        // Nothing to check here: the entry's own checks cover the position and the limits, and the exits add no notional.
    } else if (const auto cc = close_check(broker_id, account, r, target); cc.against) {
        if (cc.fits()) {
            closing = true;
            add(Issue::Pass, "close.covered", tr("Closes %1 of the %2 held; the size limits don't apply to a close")
                                                  .arg(qty_text(cc.need), qty_text(cc.held)));
        } else {
            out.push_back(close_over_issue(broker_id, account, r, cc));
        }
    } else if (must_close) {
        held_position_issues(out, broker_id, account, r);  // no position to close: refused, never sent as an opening order (0024)
    } else if (!positions_complete(broker_id)) {
        add(Issue::Notice, "positions.loading", tr("The broker's positions aren't loaded for this connection: the order counts as opening."));
    }
    // A stock sale that closes nothing opens a short position, or adds to one: only when the owner allows it (0013). A sale of
    // more than is held is refused above, whatever the setting. A bracket's sell entry is checked here too; its exits aren't.
    if (!option && r.side == Side::Sell && !closing && !exit && !must_close && !limits_.allow_short_stock) {
        if (!positions_complete(broker_id))
            add(Issue::Refusal, "short.stock",
                tr("The broker's positions aren't loaded, so the app can't tell whether this sale would open a short position, and "
                   "short stock orders are off. Wait for the positions, then try again."), "trading");
        else if (const auto pos = position(broker_id, account, r.instrument.code); !pos || *pos < kEps)
            add(Issue::Refusal, "short.stock",
                tr("This would sell %1 short: the account holds none to sell, and short stock orders are off. If you just bought it, "
                   "try again in a moment.").arg(r.instrument.code), "trading");
    }
    if (!closing && !exit && !must_close) {
        const int max_qty = option ? limits_.max_contracts : limits_.max_shares;
        if (r.quantity > max_qty + kEps)
            add(Issue::Refusal, "limit.quantity", tr("Above the %1 %2 limit per order.").arg(max_qty).arg(option ? tr("contract") : tr("share")), "trading");
        if (!price) {
            if (r.type == market::OrderType::Market || (market::has_limit(r.type) && std::isfinite(r.limit_price)) ||
                (market::has_stop(r.type) && std::isfinite(r.stop_price)))
                add(Issue::Refusal, "limit.notional.unknown", tr("No price to estimate the order's value against the limit."));
        } else {
            const double notional = r.quantity * *price * mult;
            if (notional > limits_.max_notional + kEps)
                add(Issue::Refusal, "limit.notional", tr("Estimated value %1 is above the %2 limit per order.").arg(fmt::money(notional), fmt::money(limits_.max_notional)), "trading");
            else if (r.quantity <= max_qty + kEps)
                add(Issue::Pass, "limit.ok", tr("Estimated value %1, within the limits").arg(fmt::money(notional)));
        }
    }
    // An Unknown order for the same instrument, side and account blocks a duplicate until it is resolved.
    if (!exit) unknown_duplicate_issues(out, account, r, d.target_ref);
    // Uncovered shorts (decision 9): warnings, sent only once acknowledged.
    if (!exit) cover_issues(out, broker_id, account, r, target);
    // A single order on the side of a symbol's working bracket exits: it and an exit together could take the position
    // through zero (B2). The app can't stop a sale made elsewhere; here it asks first.
    if (r.bracket_role == market::BracketRole::None && d.kind == market::OrderOp::Place)
        if (const double hold = bracket_exit_hold(broker_id, account, r.instrument.code, r.side); hold > kEps)
            add(Issue::Warning, "bracket.exits",
                tr("%1 has bracket exits working for %2. This order and an exit together could take the position through zero.")
                    .arg(r.instrument.code, qty_text(hold)));
    // An order on the other side of an option with an open order: the broker refuses it, so say it before it is sent.
    if (!exit && d.kind == market::OrderOp::Place) one_side_issues(out, broker_id, account, r);
    // Notices: never block.
    if (!exit && q && r.type == market::OrderType::Limit && std::isfinite(r.limit_price)) {
        const auto market_side = market::price_for(*q, r.side, market::Strictness::Estimate, t, freshness_ms_).price;
        if (closes_only && !r.trigger && limit_ok && !(target && same_price(r.limit_price, target->request.limit_price)))
            target_reached_issues(out, r, market_side);
        if (market_side && *market_side > 0) {
            const double through = r.side == Side::Buy ? (r.limit_price - *market_side) / *market_side : (*market_side - r.limit_price) / *market_side;
            if (through > kThroughPct)
                add(Issue::Notice, "price.through", tr("The limit is %1 through the market (%2 %3).")
                                                        .arg(fmt::percent(through), r.side == Side::Buy ? tr("ask") : tr("bid"),
                                                             fmt::price(*market_side)));
        }
    }
    if (q && option && std::isfinite(q->bid) && std::isfinite(q->ask) && q->bid > 0 && q->ask >= q->bid) {
        const double mid = (q->bid + q->ask) / 2;
        const double pct = (q->ask - q->bid) / mid;
        add(Issue::Notice, "spread", tr("Spread %1 (%2 of the mid)").arg(fmt::price(q->ask - q->bid), fmt::percent(pct)),
            {}, pct > kWideSpreadPct);
    }
    if (q && q->delayed) add(Issue::Notice, "quote.delayed", tr("The quote shown is delayed."));
    // The same order again within 5 s asks first.
    if (d.kind == market::OrderOp::Place && !exit) duplicate_issues(out, sent_key(broker_id, account, r));
    return out;
}

Issue OrderService::close_over_issue(const QString& broker_id, const QString& account, const market::OrderRequest& r, const CloseCheck& cc) const {
    QString text = tr("More than can be closed: %1 held, %2 still free after the open closing orders.").arg(qty_text(cc.held), qty_text(cc.available));
    // Say when bracket exits hold part of it: they count from the moment they are sent (B2).
    if (const double hold = bracket_exit_hold(broker_id, account, r.instrument.code, r.side); hold > kEps)
        text += " " + tr("Held for %1's bracket exits: %2.").arg(r.instrument.code, qty_text(hold));
    return Issue{Issue::Refusal, "close.over", text, {}, false};
}

void OrderService::unknown_duplicate_issues(QVector<Issue>& out, const QString& account, const market::OrderRequest& r, const QString& except_ref) const {
    for (const auto& o : orders_)
        if (o.state == OrderState::Unknown && !o.resolved && o.app_owned && o.account == account && o.order_ref != except_ref &&
            o.request.side == r.side && o.request.instrument.code.compare(r.instrument.code, Qt::CaseInsensitive) == 0) {
            out.push_back(Issue{Issue::Refusal, "unknown.duplicate",
                                tr("An earlier %1 order for %2 is Unknown. Check again or resolve it in the Orders panel first.")
                                    .arg(side_text(r.side), r.instrument.code), {}, false});
            return;
        }
}

void OrderService::one_side_issues(QVector<Issue>& out, const QString& broker_id, const QString& account, const market::OrderRequest& r) const {
    const auto* b = broker(broker_id);
    if (!r.instrument.is_option() || !b || !b->router->capabilities().option_one_side) return;
    const auto* other = open_other_side(broker_id, account, r);
    if (!other) return;
    const bool sell = other->request.side == Side::Sell;
    out.push_back(Issue{Issue::Warning, "option.one_side",
                        (market::is_exit(other->request.bracket_role)
                             ? tr("A bracket's exits on this option are open %1 orders, and the broker refuses orders on both sides of one option. ")
                             : tr("A %1 order for this option is open, and the broker refuses orders on both sides of one option. "))
                                .arg(side_text(other->request.side)) +
                            tr("This %1 will probably be rejected.").arg(sell ? tr("buy") : tr("sell")), {}, false});
}

void OrderService::duplicate_issues(QVector<Issue>& out, const QString& key) const {
    const Millis t = now();
    for (const auto& rec : recent_)
        if (rec.key == key && t - rec.at < kDuplicateMs) {
            // No age: the text must not change every second.
            out.push_back(Issue{Issue::Warning, "duplicate", tr("The same order was just sent. Send it again?"), {}, false});
            return;
        }
}

void OrderService::remember_sent(const QString& key) {
    const Millis t = now();
    recent_.push_back({key, t});
    recent_.erase(std::remove_if(recent_.begin(), recent_.end(), [t](const Recent& x) { return t - x.at > kDuplicateMs; }), recent_.end());
}

bool OrderService::held_position_issues(QVector<Issue>& out, const QString& broker_id, const QString& account, const market::OrderRequest& r) const {
    auto refuse = [&](const QString& text) {
        out.push_back(Issue{Issue::Refusal, "close.only", text, {}, false});
        return false;
    };
    const auto pos = position(broker_id, account, r.instrument.code);
    if (!pos)
        return refuse(tr("The broker's positions aren't loaded, so the app can't tell whether this closes a position. Wait for them, "
                         "then try again."));
    if (std::abs(*pos) < kEps || (*pos > 0) != (r.side == Side::Sell))
        return refuse(tr("This may only close a position, and the account holds no %1 %2 now.")
                          .arg(r.side == Side::Sell ? tr("long") : tr("short"), r.instrument.code));
    return true;
}

void OrderService::target_reached_issues(QVector<Issue>& out, const market::OrderRequest& r, const std::optional<double>& market) const {
    if (!market || !market::valid_price(r.limit_price)) return;
    if (r.side == Side::Sell ? r.limit_price > *market + kEps : r.limit_price < *market - kEps) return;
    out.push_back(Issue{Issue::Refusal, "exits.target.side",
                        (r.side == Side::Sell ? tr("A take profit at %1 is at or below the bid (%2), so it would sell now. To close now, use Close position.")
                                              : tr("A take profit at %1 is at or above the ask (%2), so it would buy now. To close now, use Close position."))
                            .arg(fmt::price(r.limit_price), fmt::price(*market)), {}, false});
}

std::optional<Confirmation> OrderService::confirm(const Draft& d, const QSet<QString>& acks, QVector<Issue>* issues) {
    const auto list = validate_order(d, acks);
    if (issues) *issues = list;
    if (blocks(list, acks)) return std::nullopt;
    const auto* target = d.kind == market::OrderOp::Place ? nullptr : order(d.target_ref);
    const QString broker_id = target ? target->broker : d.request.broker;
    auto* b = broker(broker_id);
    if (!b) return std::nullopt;
    Confirmation c;
    c.draft = d;
    // Open or close is decided here and pinned by the hash: submit refuses the order if it would be decided otherwise then.
    c.draft.request.effect = position_effect(d);
    c.hash = payload_hash(d.kind, c.draft.request, target ? target->broker_order_id : QString());
    c.generation = b->router->connection_generation();
    c.account = target ? target->account : d.request.account;
    c.paper = paper_of(broker_id, c.account);
    c.acks = acks;
    c.expires_at = now() + kConfirmationMs;
    return c;
}

SubmitResult OrderService::submit(const Confirmation& c) {
    SubmitResult res;
    const QString nothing = tr("Nothing was transmitted.");
    if (now() > c.expires_at) {
        res.message = tr("The confirmation expired after 30 s.") + " " + nothing;
        return res;
    }
    res.issues = validate_order(c.draft, c.acks);
    if (blocks(res.issues, c.acks)) {
        res.message = tr("A check failed when the order was about to be sent.") + " " + nothing;
        return res;
    }
    const auto* target = c.draft.kind == market::OrderOp::Place ? nullptr : order(c.draft.target_ref);
    const QString broker_id = target ? target->broker : c.draft.request.broker;
    const QString account = target ? target->account : c.draft.request.account;
    auto* b = broker(broker_id);
    if (!b) {
        res.message = tr("The broker is not connected.") + " " + nothing;
        return res;
    }
    if (b->router->connection_generation() != c.generation) {
        res.message = tr("The broker connection changed since you confirmed.") + " " + nothing;
        return res;
    }
    if (account != c.account || paper_of(broker_id, account) != c.paper) {
        res.message = tr("The account or its paper/live status changed since you confirmed.") + " " + nothing;
        return res;
    }
    if (payload_hash(c.draft.kind, c.draft.request, target ? target->broker_order_id : QString()) != c.hash) {
        res.message = tr("The order changed since you confirmed.") + " " + nothing;
        return res;
    }
    // An option, or an order that may only close: any change refuses it. A stock order: only one confirmed to close whose
    // position the loaded list no longer has, so that it would open one. Its positions not loaded, or an order confirmed as
    // opening that would now close, don't stop it (0013).
    const bool lost_position = c.draft.request.effect == market::PositionEffect::Close && positions_complete(broker_id);
    if ((c.draft.request.instrument.is_option() || c.draft.request.closes_only || lost_position) &&
        position_effect(c.draft) != c.draft.request.effect) {
        res.message = tr("Whether the order opens or closes a position changed since you confirmed (a position or an order "
                         "changed).") + " " + nothing;
        return res;
    }
    QJsonObject acks;
    for (const auto& a : c.acks) acks[a] = true;
    return send(c.draft, acks, c.hash, c.generation, c.paper);
}

SubmitResult OrderService::cancel(const QString& order_ref) {
    SubmitResult res;
    Draft d;
    d.kind = market::OrderOp::Cancel;
    d.target_ref = order_ref;
    res.issues = validate_order(d, {});
    if (blocks(res.issues, {})) {
        QString why;
        for (const auto& i : res.issues)
            if (i.level == Issue::Refusal) {
                why = i.text;
                break;
            }
        res.message = tr("Not cancelled: %1 Nothing was transmitted.").arg(why.isEmpty() ? tr("the order can't be cancelled now.") : why);
        return res;
    }
    const auto* target = order(order_ref);
    d.request = target->request;
    auto* b = broker(target->broker);
    return send(d, {}, payload_hash(d.kind, d.request, target->broker_order_id), b->router->connection_generation(),
                paper_of(target->broker, target->account));
}

QStringList OrderService::cancel_all_working(const QString& broker_id, const QString& account) {
    QStringList refs;
    for (const auto& o : orders_)
        if (o.broker == broker_id && o.account == account && o.cancellable()) refs << o.order_ref;
    QStringList sent;
    for (const auto& r : refs)
        if (cancel(r).sent) sent << r;
    return sent;
}

std::function<QString()> OrderService::transmit_check(const Draft& d, market::PaperFlag paper) const {
    // A cancel only reduces risk: it is sent whatever changed while it waited.
    if (d.kind == market::OrderOp::Cancel) return {};
    // Captured now, after the local changes of this send: any change from here on refuses the op. What the router may read
    // later is a copy of the quote and the clock, and the epoch, which is atomic.
    const quint64 seen = epoch_->load();
    // A live stop too (B1): it becomes a market order when touched, and its side of the market was checked on this quote.
    // Not a bracket's exit while it waits for its entry: its stop isn't checked against the market then (B2). A working
    // exit's amend is.
    bool held_exit = false;
    if (market::is_exit(d.request.bracket_role)) {
        const TrackedOrder* t = d.kind == market::OrderOp::Place ? nullptr : order(d.target_ref);
        held_exit = !t || held(*t);
    }
    // Not an exit that waits for a condition either (B10): the broker sends it only when the underlying reaches its level,
    // so the option's quote now says nothing about it (validate_order skips the market-order checks for it too).
    const bool live = paper == market::PaperFlag::Live;
    const bool plain_market = (d.request.type == market::OrderType::Market || d.request.type == market::OrderType::Stop) &&
                              live && !held_exit && !d.request.trigger;
    // The exits of a position held (0024) are at work as soon as they are sent, so the quote their side of the market was
    // checked on must still be fresh at the write: both of a new pair, and a stop whose price changes, a stop-limit's too. A
    // changed take profit is a plain limit. One that waits for the underlying was checked on the underlying's quote.
    const TrackedOrder* target = d.kind == market::OrderOp::Place ? nullptr : order(d.target_ref);
    const auto& r = d.request;
    const bool new_stop = target && market::has_stop(r.type) && !same_price(r.stop_price, target->request.stop_price);
    const bool live_market = plain_market || (live && r.exits_only && !r.trigger && (!target || new_stop));
    const bool own_exit = r.exits_only || r.bracket_role == market::BracketRole::None;
    const bool watches = live && r.trigger && own_exit && !(target && market::same_trigger(r.trigger, target->request.trigger));
    std::optional<market::MarketQuote> quote_copy, watched_copy;
    if (live_market) quote_copy = quote(r.instrument);
    if (watches) watched_copy = quote(trigger_instrument(*r.trigger));
    const Side side = d.request.side;
    const Millis max_age = Millis(limits_.market_quote_max_age_s) * 1000;
    auto clock = env_.now;
    const QString changed_text =
        tr("The order's account, position or orders changed while it waited for the broker, so it was not sent. Confirm it again.");
    const QString stale_text = tr("The quote went stale while the order waited for the broker, so it was not sent. Confirm it again.");
    return [epoch = epoch_, seen, live_market, quote_copy, watches, watched_copy, side, max_age, clock, changed_text, stale_text]() -> QString {
        if (epoch->load() != seen) return changed_text;
        if (watches) {
            const Millis t = clock ? clock() : QDateTime::currentMSecsSinceEpoch();
            for (const Side s : {Side::Sell, Side::Buy})
                if (!watched_copy || !market::price_for(*watched_copy, s, market::Strictness::Strict, t, max_age).price) return stale_text;
        }
        if (live_market) {
            const Millis t = clock ? clock() : QDateTime::currentMSecsSinceEpoch();
            if (!quote_copy || !market::price_for(*quote_copy, side, market::Strictness::Strict, t, max_age).price) return stale_text;
        }
        return {};
    };
}

SubmitResult OrderService::send(const Draft& d, const QJsonObject& acks, const QByteArray& hash, quint64 generation,
                                market::PaperFlag paper) {
    SubmitResult res;
    TrackedOrder* target = d.kind == market::OrderOp::Place ? nullptr : find(d.target_ref);
    const QString broker_id = target ? target->broker : d.request.broker;
    auto* b = broker(broker_id);
    const auto caps = b->router->capabilities();
    market::OrderOp op;
    op.op_id = new_id();
    op.kind = d.kind;
    op.request = d.request;
    op.payload_hash = hash;
    op.profile = broker_id;
    op.account = target ? target->account : d.request.account;
    op.request.broker = broker_id;
    op.request.account = op.account;
    op.paper = paper;
    op.connection_generation = generation;
    op.client_id = b->router->client_id();
    // The router must not write this op after the acknowledgement wait ends (the owner is then told it wasn't sent): it
    // refuses it, with an answer, before then. Wall clock, like the QTimer that ends the wait; a margin for the write.
    op.deadline = QDateTime::currentMSecsSinceEpoch() + ack_timeout_ms_ - std::min(2000, ack_timeout_ms_ / 5);
    const bool replace = d.kind == market::OrderOp::Amend && !caps.modify_keeps_id;
    if (d.kind == market::OrderOp::Place) {
        op.request.order_ref = new_id();
    } else {
        op.broker_order_id = target->broker_order_id;
        if (replace) {
            op.request.order_ref = new_id();
            op.replaces_ref = target->order_ref;
        } else {
            op.request.order_ref = target->order_ref;
        }
    }
    if (!journal_.record_op(op, now(), acks)) {
        res.message = tr("The order couldn't be recorded in the journal, so nothing was transmitted.");
        qWarning().noquote() << "Order journal: commit failed; nothing sent for" << op.request.instrument.code;
        return res;
    }
    res.order_ref = op.request.order_ref;
    const Millis t = now();
    // The local state before the transmit.
    if (d.kind == market::OrderOp::Place || replace) {
        TrackedOrder o;
        o.order_ref = op.request.order_ref;
        o.broker = broker_id;
        o.account = op.account;
        o.paper = paper;
        o.request = op.request;
        apply(o, OrderState::Submitting, "local");
        o.created = o.updated = t;
        o.client_id = op.client_id;
        o.last_op = op.op_id;
        if (replace) o.replaces = target->order_ref;
        add_order(o);
        if (replace) {
            target->last_op = op.op_id;
            target->last_op_cancel = false;
            if (!pending_state(target->state)) target->before_change = target->state;
            target->replaced_by = o.order_ref;
            target->amend_waiting = true;
            set_state(*target, OrderState::PendingReplace);
        }
        journal_local(o, OrderState::Submitting, {});
        changed(orders_.back());
    } else if (d.kind == market::OrderOp::Amend) {
        target->last_op = op.op_id;
        target->last_op_cancel = d.kind == market::OrderOp::Cancel;
        if (!pending_state(target->state)) target->before_change = target->state;
        target->pending_amend = op.request;
        target->amend_waiting = true;
        if (target->state != OrderState::PendingCancel) set_state(*target, OrderState::PendingReplace);
    } else {
        target->last_op = op.op_id;
        target->last_op_cancel = d.kind == market::OrderOp::Cancel;
        if (!pending_state(target->state)) target->before_change = target->state;
        target->pending_cancel = true;
        set_state(*target, OrderState::PendingCancel);
    }
    if (d.kind == market::OrderOp::Place) {
        const auto& r = op.request;
        remember_sent(sent_key(broker_id, op.account, r));
    }
    if (crash_ && crash_(CrashPoint::AfterIntent)) {
        res.message = "stopped after the intent commit (test)";
        return res;
    }
    qInfo().noquote() << "Order:" << op_kind_name(op.kind) << op.request.instrument.code << side_text(op.request.side)
                      << QString::number(op.request.quantity, 'g', 12) << "account" << base::mask_account(op.account) << "ref" << op.request.order_ref;
    const QString ref = op.request.order_ref;
    const QString op_id = op.op_id;
    const auto kind = op.kind;
    const QString target_ref = target ? target->order_ref : QString();
    // The order whose acknowledgement is awaited: the new order for a place or a replace, else the one being changed.
    const QString watched = kind == market::OrderOp::Place || replace ? ref : target_ref;
    // From the hand-off, not only from the write: a router may wait (IB resolves the contract again for an order from
    // the journal) with nothing to say, and an order handed over must not stay Submitting without end.
    arm_ack_timer(watched);
    op.still_valid = transmit_check(d, paper);
    // Decision 0020: a live premium bracket's entry or stop changed while its exits are held is written only while the
    // option's quote it was checked on is still fresh, as the bracket's placement is (the held stop is exempt from its own
    // leg's check). An active stop's change is the transmit check's.
    if (target && d.kind == market::OrderOp::Amend && paper == market::PaperFlag::Live && target->request.instrument.is_option() &&
        target->request.exit_basis == market::ExitBasis::Premium) {
        const auto role = target->request.bracket_role;
        const auto* e = bracket_leg(target->request.bracket_id, market::BracketRole::Entry);
        if (e && (role == market::BracketRole::Entry || role == market::BracketRole::StopLoss) && !terminal(e->state) &&
            role_filled(target->request.bracket_id, market::BracketRole::Entry) < kEps) {
            auto own = op.still_valid;
            auto group = premium_write_check(role == market::BracketRole::Entry ? d.request : e->request);
            op.still_valid = [own, group]() -> QString {
                if (own)
                    if (QString why = own(); !why.isEmpty()) return why;
                return group();
            };
        }
    }
    QPointer<OrderService> self(this);
    // A router may refuse inside dispatch() itself (a gate it can check at once). That refusal is this call's result too:
    // the caller must not report as sent an op that never left. A refusal that comes later is only dispatch_failed.
    auto in_call = std::make_shared<bool>(true);
    auto refused_now = std::make_shared<QString>();
    b->router->dispatch(op, [self, ref, op_id, kind, target_ref, replace, watched, in_call, refused_now](market::DispatchResult r) {
        if (!self) return;
        if (self->crash_ && self->crash_(CrashPoint::AfterTransmit)) return;
        if (r.sent) {
            self->journal_.mark_dispatched(op_id, self->now(), r.broker_order_id);
            if (auto* o = self->find(ref)) {
                o->dispatched = true;
                if (!r.broker_order_id.isEmpty()) o->broker_order_id = r.broker_order_id;
                self->changed(*o);
            }
            self->arm_ack_timer(watched);  // the 10 s run from the write
            return;
        }
        // Refused before the transmit: nothing went out.
        self->stop_ack_timer(watched);
        const QString msg = tr("Not transmitted: %1").arg(r.message.isEmpty() ? tr("the broker connection refused it") : r.message);
        qWarning().noquote() << "Order not transmitted:" << ref << r.message;
        if (kind == market::OrderOp::Place || replace) {
            // Only an order still waiting for this very transmit: nothing else may have happened to it, but be exact.
            if (auto* o = self->find(ref); o && o->state == OrderState::Submitting) self->set_state(*o, OrderState::Rejected, msg);
        }
        if (kind != market::OrderOp::Place) {
            if (auto* t = self->find(target_ref)) {
                t->message = msg;
                // Only the change this op made is undone, and the order is put back only if it still shows what the op set
                // (it may have been filled or cancelled, or gone Unknown, since).
                if (kind == market::OrderOp::Cancel) {
                    t->pending_cancel = false;
                } else {
                    t->amend_waiting = false;
                    self->clear_pending_amend(*t);
                    t->replaced_by.clear();
                }
                self->restore_pending(*t, msg);
            }
        }
        if (*in_call) *refused_now = msg;
        Q_EMIT self->dispatch_failed(ref, msg);
    });
    *in_call = false;
    if (!refused_now->isEmpty()) {
        res.message = *refused_now;
        return res;
    }
    res.sent = true;
    return res;
}

void OrderService::preview(const market::OrderRequest& r, std::function<void(market::OrderPreview)> done) {
    auto* b = broker(r.broker);
    if (!b || !b->router->capabilities().preview) {
        market::OrderPreview p;
        p.message = tr("The broker offers no preview.");
        done(p);
        return;
    }
    // A preview puts a whatIf order on the wire: it needs everything an order does (the account's switch, the live
    // sign-off, a known paper/live flag, an unblocked router), so nothing is sent for an account that can't trade.
    if (const auto why = account_refusal(r.broker, r.account, false)) {
        market::OrderPreview p;
        p.message = why->text;
        done(p);
        return;
    }
    b->router->preview(r, std::move(done));  // shown in the ticket, never stored (0021 D7)
}

std::optional<Draft> OrderService::amend_draft(const QString& order_ref, double total_quantity, double limit_price, double stop_price,
                                               double trigger_level) const {
    const auto* o = order(order_ref);
    if (!o) return std::nullopt;
    Draft d;
    d.kind = market::OrderOp::Amend;
    d.target_ref = order_ref;
    d.request = o->request;
    d.request.quantity = total_quantity;
    if (market::has_limit(o->request.type)) d.request.limit_price = limit_price;
    // A stop price given changes the stop; none keeps it (B1).
    if (market::has_stop(o->request.type) && std::isfinite(stop_price)) d.request.stop_price = stop_price;
    // A trigger level given moves the level, nothing else of the trigger (B10); none keeps it.
    if (d.request.trigger && std::isfinite(trigger_level)) d.request.trigger->price = trigger_level;
    return d;
}

// ================================================================ orders
// ================================================================ brackets (decision 0018, B2)
namespace {

// One hash over a group's payloads (a bracket's three, a pair's two), as confirmed (no ids or refs yet): a change to any leg
// changes it.
template <std::size_t N>
QByteArray bracket_hash(const std::array<market::OrderRequest, N>& legs) {
    QByteArray all;
    for (const auto& l : legs) all += payload_hash(market::OrderOp::Place, l, QString());
    return QCryptographicHash::hash(all, QCryptographicHash::Sha256).toHex();
}

}  // namespace

bool OptionExits::gains_up(const market::OrderRequest& entry) {
    // A call bought gains as the underlying rises, a put bought as it falls; sold, the other way.
    return (entry.instrument.right == QChar('C')) == (entry.side == Side::Buy);
}

std::array<market::OrderRequest, 3> BracketDraft::legs() const {
    std::array<market::OrderRequest, 3> l;
    market::OrderRequest base = entry;
    base.tif = market::Tif::Day;  // decided: Day for all three
    base.order_ref.clear();
    base.bracket_id.clear();
    base.parent_ref.clear();
    base.effect = market::PositionEffect::Unset;
    base.trigger.reset();  // the entry never waits for another price; each exit gets its own below (B9's review)
    base.exit_basis = exit_basis;  // on all three legs, as said by the caller (decision 0020)
    l[0] = base;
    l[0].bracket_role = market::BracketRole::Entry;
    market::OrderRequest exit = base;
    exit.side = entry.side == Side::Buy ? Side::Sell : Side::Buy;
    if (option) {
        // B10: both exits sell the option when the underlying reaches their level: the take profit on the side the bracket
        // gains in, the stop loss on the other.
        const auto& o = *option;
        const bool up = OptionExits::gains_up(entry);
        market::PriceTrigger t;
        t.instrument = o.underlying.id;
        t.symbol = o.underlying.code;
        t.contract_ref = o.underlying_ref;
        t.method = o.method;
        t.regular_hours_only = o.regular_hours_only;
        const bool limit = o.exit_type == market::OrderType::Limit;
        for (int k = 1; k < 3; ++k) {
            const bool tp = k == 1;
            l[k] = exit;
            l[k].bracket_role = tp ? market::BracketRole::TakeProfit : market::BracketRole::StopLoss;
            l[k].type = o.exit_type;
            l[k].limit_price = limit ? (tp ? o.target_limit : o.stop_limit) : kNaN;
            l[k].stop_price = kNaN;
            l[k].trigger = t;
            l[k].trigger->price = tp ? o.target_level : o.stop_level;
            l[k].trigger->at_or_above = tp == up;
        }
        return l;
    }
    l[1] = exit;
    l[1].bracket_role = market::BracketRole::TakeProfit;
    l[1].type = market::OrderType::Limit;
    l[1].limit_price = target_price;
    l[1].stop_price = kNaN;
    l[2] = exit;
    l[2].bracket_role = market::BracketRole::StopLoss;
    l[2].type = stop_type;
    l[2].stop_price = stop_price;
    l[2].limit_price = stop_type == market::OrderType::StopLimit ? stop_limit_price : kNaN;
    return l;
}

const TrackedOrder* OrderService::bracket_leg(const QString& bracket_id, market::BracketRole role) const {
    // The live leg of the replace chain in that role (a replace makes a new order with the same role): one working,
    // pending or Unknown; else the last that isn't a refused replacement; else the last.
    const TrackedOrder *live = nullptr, *settled = nullptr, *last = nullptr;
    for (const auto& ref : brackets_.value(bracket_id)) {
        const auto* o = order(ref);
        if (!o || o->request.bracket_role != role) continue;
        last = o;
        if (pending_or_working(o->state) || o->state == OrderState::Unknown) live = o;
        else if (!(o->state == OrderState::Rejected && !o->replaces.isEmpty()) && o->state != OrderState::Replaced) settled = o;
    }
    return live ? live : settled ? settled : last;
}

QStringList OrderService::bracket_orders(const QString& bracket_id) const { return brackets_.value(bracket_id); }

bool OrderService::held(const TrackedOrder& o) const {
    if (!market::is_exit(o.request.bracket_role)) return false;
    const auto* e = bracket_leg(o.request.bracket_id, market::BracketRole::Entry);
    // An Unknown entry may have filled: its exits aren't held, so their stops are checked against the market.
    return e && !terminal(e->state) && e->state != OrderState::Unknown && role_filled(o.request.bracket_id, market::BracketRole::Entry) < kEps;
}

double OrderService::role_filled(const QString& bracket_id, market::BracketRole role) const {
    double f = 0;
    for (const auto& ref : brackets_.value(bracket_id))
        if (const auto* o = order(ref); o && o->request.bracket_role == role) f += o->filled();
    return f;
}

std::optional<std::pair<double, double>> OrderService::entry_range(const market::OrderRequest& e) const {
    switch (e.type) {
    case market::OrderType::Limit:
        if (market::valid_price(e.limit_price)) return std::pair{e.limit_price, e.limit_price};
        break;
    case market::OrderType::Stop:
        if (market::valid_price(e.stop_price)) return std::pair{e.stop_price, e.stop_price};
        break;
    case market::OrderType::StopLimit:
        if (market::valid_price(e.stop_price) && market::valid_price(e.limit_price))
            return std::pair{std::min(e.stop_price, e.limit_price), std::max(e.stop_price, e.limit_price)};
        break;
    case market::OrderType::Market:
        // The price the order would trade at now; submit runs this again, so the rule is checked on the market then.
        if (const auto q = quote(e.instrument))
            if (const auto p = market::price_for(*q, e.side, market::Strictness::Estimate, now(), freshness_ms_).price)
                return std::pair{*p, *p};
        break;
    }
    return std::nullopt;
}

void OrderService::bracket_price_issues(QVector<Issue>& out, const market::OrderRequest& entry, const market::OrderRequest& tp,
                                        const market::OrderRequest& sl, bool entry_filled) const {
    const bool buy = entry.side == Side::Buy;
    const double target = tp.limit_price, stop = sl.stop_price;
    if (!market::valid_price(target) || !market::valid_price(stop)) return;  // the leg's own check says so
    const int before = int(out.size());
    auto refuse = [&](const QString& code, const QString& text) { out.push_back(Issue{Issue::Refusal, code, text, {}, false}); };
    // The exits never cross: a buy bracket's stop below its target, a sell bracket's above.
    exit_order_issue(out, buy, target, stop);
    // Once the entry has filled, its price no longer bounds the exits: a stop moved past it locks in a gain.
    if (!entry_filled) {
        const auto range = entry_range(entry);
        if (!range) {
            refuse("bracket.entry.price", tr("No price for the entry to check the take profit and stop loss against."));
        } else {
            const auto [lo, hi] = *range;
            if (buy ? !(stop < lo - kEps) : !(stop > hi + kEps))
                refuse("bracket.stop", buy ? tr("A buy bracket's stop loss (%1) must be below its entry (%2).").arg(fmt::price(stop), fmt::price(lo))
                                           : tr("A sell bracket's stop loss (%1) must be above its entry (%2).").arg(fmt::price(stop), fmt::price(hi)));
            if (buy ? !(target > hi + kEps) : !(target < lo - kEps))
                refuse("bracket.target", buy ? tr("A buy bracket's take profit (%1) must be above its entry (%2).").arg(target).arg(hi)
                                             : tr("A sell bracket's take profit (%1) must be below its entry (%2).").arg(target).arg(lo));
        }
    }
    if (int(out.size()) == before)
        out.push_back(Issue{Issue::Pass, "bracket.order", entry_filled ? tr("Stop loss and take profit in order")
                                                                        : tr("Stop loss, entry and take profit in order"), {}, false});
}

QVector<Issue> OrderService::validate_bracket(const BracketDraft& d, const QSet<QString>& acks) const {
    const auto legs = d.legs();
    // The entry's checks are a single order's: the account, the limits, the position, the market.
    QVector<Issue> out = validate_order(Draft{market::OrderOp::Place, legs[0], {}}, acks, true);
    // The entry must open a position: the exits are pinned Close and skip the limits and the cover checks, so an entry that
    // closes would leave exits that open the other way, unchecked.
    if (!positions_complete(legs[0].broker))
        out.push_back(Issue{Issue::Refusal, "bracket.positions",
                            tr("The broker's positions aren't loaded, so the app can't tell whether the entry opens a position. "
                               "Wait for them, then try again."), {}, false});
    else if (position_effect(Draft{market::OrderOp::Place, legs[0], {}}) != market::PositionEffect::Open)
        out.push_back(Issue{Issue::Refusal, "bracket.entry.closes",
                            tr("The entry would close a position, and its exits would then open one the other way. A bracket "
                               "opens a position."), {}, false});
    auto* b = broker(legs[0].broker);
    if (b && b->router && !b->router->capabilities().brackets)
        out.push_back(Issue{Issue::Refusal, "bracket.unsupported", tr("This broker doesn't take bracket orders here."), {}, false});
    // The broker's own rule for the entry's type, before the confirmation (Alpaca: limit or market).
    if (b && b->router && !b->router->capabilities().bracket_entry_types.isEmpty() &&
        !b->router->capabilities().bracket_entry_types.contains(legs[0].type))
        out.push_back(Issue{Issue::Refusal, "bracket.entry.type",
                            tr("This broker doesn't take a bracket with a %1 entry. Use a limit or market entry.")
                                .arg(legs[0].type == market::OrderType::Stop ? tr("stop") : legs[0].type == market::OrderType::StopLimit ? tr("stop-limit")
                                     : legs[0].type == market::OrderType::Limit ? tr("limit") : tr("market")), {}, false});
    // An option bracket's exits wait at the broker for the underlying's price (B10: IB's conditions), or are on the option's
    // own price (decision 0020): the broker must hold that kind. A stock's or an ETF's exits are its own stop and limit.
    const bool option = legs[0].instrument.is_option();
    const auto caps = b && b->router ? b->router->capabilities() : market::BrokerCapabilities{};
    const auto basis = d.exit_basis;
    const bool premium = option && basis == market::ExitBasis::Premium;
    if (option) {
        if (basis == market::ExitBasis::Underlying &&
            !(caps.conditional_exits && caps.option_bracket_modes.contains(market::OptionBracketMode::Underlying)))
            out.push_back(Issue{Issue::Refusal, "bracket.options",
                                tr("This broker can't hold an option bracket's exits: they wait at the broker for the underlying's "
                                   "price."), {}, false});
        if (premium && !caps.option_bracket_modes.contains(market::OptionBracketMode::Premium))
            out.push_back(Issue{Issue::Refusal, "bracket.options",
                                tr("This broker can't hold an option bracket's exits on the option's own price here."), {}, false});
        else if (premium && caps.premium_option_brackets_paper_only && paper_of(legs[0].broker, legs[0].account) != market::PaperFlag::Paper)
            out.push_back(Issue{Issue::Refusal, "bracket.options.paper",
                                tr("Exits on the option's own price are still being checked on paper with this broker, so they "
                                   "aren't offered on a live account yet."), {}, false});
    } else if (legs[0].instrument.kind != InstrumentKind::Stock && legs[0].instrument.kind != InstrumentKind::Etf) {
        out.push_back(Issue{Issue::Refusal, "bracket.kind", tr("Brackets are for stocks, ETFs and options."), {}, false});
    }
    // The basis the caller said and the exits it gave agree (decision 0020): conditions exactly for Underlying, none for
    // Premium, and a stock's are its own.
    if (option ? !((basis == market::ExitBasis::Underlying && d.option) || (premium && !d.option)) : (basis != market::ExitBasis::Own || d.option))
        out.push_back(Issue{Issue::Refusal, "bracket.option.exits",
                            !option                                 ? tr("Only an option bracket's exits wait for the underlying's price.")
                            : basis == market::ExitBasis::Underlying ? tr("An option bracket's exits wait for the underlying's price, and none is set.")
                            : premium ? tr("An option bracket with exits on the option's own price can't also wait for the underlying's.")
                                      : tr("An option bracket must say whether its exits are on the option's price or the underlying's."),
                            {}, false});
    if ((!option || premium) && !market::has_stop(d.stop_type))
        out.push_back(Issue{Issue::Refusal, "bracket.stop.type", tr("The stop loss must be a stop or a stop-limit order."), {}, false});
    // The exits' own checks, named by their role. What the entry already said (the account, the broker) isn't said twice.
    // Only the codes about the account and the broker, which are the same for the three legs; a price or a ladder refusal of
    // an exit is its own.
    QSet<QString> said;
    for (const auto& i : out)
        if ((i.level == Issue::Refusal || i.level == Issue::Warning) && shared_by_legs(i.code))
            said.insert(i.code);
    for (int k = 1; k < 3; ++k) {
        const QString role = market::bracket_role_key(legs[k].bracket_role);
        const QString name = k == 1 ? tr("Take profit") : tr("Stop loss");
        for (auto i : validate_order(Draft{market::OrderOp::Place, legs[k], {}}, acks, true)) {
            if (i.level != Issue::Refusal && i.level != Issue::Warning) continue;
            if (said.contains(i.code)) continue;
            i.code = role + "." + i.code;
            i.text = name + ": " + i.text;
            out.push_back(i);
        }
    }
    if (option) {
        // Bought to open, whichever the basis: an entry against a short of this option would buy it back first, and its
        // exits, pinned Close, would then sell into a new short (position_effect calls a buy larger than the short Open).
        if (positions_complete(legs[0].broker)) {
            if (const auto pos = position(legs[0].broker, legs[0].account, legs[0].instrument.code); pos && *pos < -kEps)
                out.push_back(Issue{Issue::Refusal, "bracket.option.short",
                                    tr("The account is short this option (%1). An option bracket buys to open: close the short "
                                       "first, then place the bracket.").arg(qty_text(-*pos)), {}, false});
            // Nor may it become short before the entry fills: a fill the positions don't show yet (IB's list lags its
            // fills), or a sell of this option that may open a short (not pinned Close, or from outside the app).
            const Millis as_of = positions_of(legs[0].broker).time;
            bool newer = false;
            const TrackedOrder* opening_sell = nullptr;
            for (const auto& o : orders_) {
                if (o.broker != legs[0].broker || o.account != legs[0].account ||
                    o.request.instrument.code.compare(legs[0].instrument.code, Qt::CaseInsensitive) != 0)
                    continue;
                for (const auto& [id, x] : o.executions) newer = newer || x.received > as_of;
                if (!terminal(o.state) && o.request.side == Side::Sell && o.request.effect != market::PositionEffect::Close) opening_sell = &o;
            }
            if (newer)
                out.push_back(Issue{Issue::Refusal, "bracket.option.fill",
                                    tr("A fill on this option isn't in the broker's positions yet, so the app can't tell whether "
                                       "the account is short it. Try again in a moment."), {}, false});
            if (opening_sell)
                out.push_back(Issue{Issue::Refusal, "bracket.option.short",
                                    tr("A sell of this option that could open a short is working (%1). An option bracket buys to "
                                       "open: wait for it to end, or cancel it.").arg(qty_text(opening_sell->request.quantity)), {}, false});
        }
        if (basis == market::ExitBasis::Underlying && d.option) option_bracket_issues(out, *d.option, legs);
        else if (premium) premium_bracket_issues(out, legs);
        // The shape the routers send (decision 0020), as a backstop under the rules above: said only when nothing else was.
        const bool refused = std::any_of(out.cbegin(), out.cend(), [](const Issue& i) { return i.level == Issue::Refusal; });
        if (const QString shape = market::bracket_shape_problem(legs[0], legs[1], legs[2]); !refused && !shape.isEmpty())
            out.push_back(Issue{Issue::Refusal, "bracket.shape", tr("Not a bracket the app places: %1.").arg(shape), {}, false});
        return out;
    }
    bracket_price_issues(out, legs[0], legs[1], legs[2], false);
    entry_fill_stop_issues(out, legs[0], legs[2]);
    if (d.stop_type == market::OrderType::StopLimit)
        out.push_back(Issue{Issue::Warning, "bracket.stoplimit",
                            tr("A stop-limit may not fill if the price gaps through it. The position then has no stop."), {}, false});
    return out;
}

std::optional<double> OrderService::watched_price(const Instrument& in, const QString& broker_id, market::TriggerMethod method,
                                                  QString* why) const {
    // The broker fires a condition from its own market data. The app can't ask whether the broker has it, so it asks for the
    // next best proof: the app's own live data for the watched stock comes from that broker, real-time, streaming and fresh
    // (B9's spike couldn't show what IB does without it).
    const QString sym = in.code.isEmpty() ? tr("the underlying") : in.code;
    auto no = [&](const QString& w) -> std::optional<double> {
        if (why)
            *why = tr("The broker fires these exits from its own market data for %1, and the app can't see %1 live from it: %2")
                       .arg(sym, w);
        return std::nullopt;
    };
    if (!in.valid()) return no(tr("this symbol isn't in the current symbol list."));
    // Nothing came yet, or not lately with the market closed: said in short. No setting is wrong, and only waiting helps.
    const bool closed = env_.regular_session && env_.regular_session(in, now()) == std::optional<bool>(false);
    auto none = [&](const QString& what) -> std::optional<double> {
        if (why) *why = closed ? tr("No live %1 for %2: the market is closed.").arg(what, sym) : tr("No live %1 for %2 yet.").arg(what, sym);
        return std::nullopt;
    };
    const QString bid_ask = tr("bid and ask"), last_trade = tr("last trade");
    const auto q = quote(in);
    // The bid and ask stream while a window asks for them: the ticket, Quick Trade (the option and its underlying), and a
    // chart while it draws the app's orders or a bracket being drawn. What the owner can change is where live data comes
    // from (Settings → Brokers, "Use for"), not which window is open.
    if (!q || q->quote_provider.isEmpty()) return none(bid_ask);
    if (method == market::TriggerMethod::Last && q->provider.isEmpty()) return none(last_trade);
    // The bid and ask from the broker, and for the last-trade method the last trade too: each has its own source.
    const QString& other = q->quote_provider != broker_id ? q->quote_provider
                           : method == market::TriggerMethod::Last && q->provider != broker_id ? q->provider
                                                                                               : broker_id;
    if (other != broker_id)
        return no(tr("its live data comes from %1, not from this broker. Choose this broker for \"Live stocks\" in Settings → "
                     "Brokers (\"Use for\"), then try again.")
                      .arg(other));
    if (q->delayed) return no(tr("this broker's data for it is delayed, so the exits could fire late, or never."));
    // The feed's own word for the symbol: anything but streaming (offline after a lost connection, off, a snapshot) means the
    // last quote is only what it was when the stream stopped.
    if (!q->feed.isEmpty() && q->feed != "live" && q->feed != "demo")
        return no(tr("the broker's live data for it isn't streaming now (%1).").arg(q->feed));
    const Millis t = now();
    // A two-sided quote from the broker's stream, fresh: the strict rule a live market order's price follows, and its age
    // limit (Settings → Trading), never the portfolio's display freshness.
    const Millis max_age = Millis(limits_.market_quote_max_age_s) * 1000;
    const auto bid = market::price_for(*q, Side::Sell, market::Strictness::Strict, t, max_age);
    const auto ask = market::price_for(*q, Side::Buy, market::Strictness::Strict, t, max_age);
    const bool missing = !market::valid_price(q->bid) || !market::valid_price(q->ask);
    if (missing || (closed && q->stream && (!bid.price || !ask.price))) return none(bid_ask);
    if (!bid.price || !ask.price) return no((!bid.price ? bid.reason : ask.reason) + ".");
    if (method == market::TriggerMethod::Midpoint) return (*bid.price + *ask.price) / 2;
    if (!market::valid_price(q->last)) return none(last_trade);
    return q->last;
}

namespace {
// Where the watched price can be at once: the price now, the last trade and the mid, and for the last-trade method the bid
// and the ask too, since the next print can be at either. A level inside this range is reached as soon as it is sent.
struct Reach {
    double lo, hi;
    QString at;  // "580.02", or "580.02 (580.00 × 580.04)" for the last-trade method
};
Reach reach_of(const std::optional<market::MarketQuote>& q, double now_price, market::TriggerMethod method) {
    QVector<double> seen{now_price};
    const bool two_sided = q && market::valid_price(q->bid) && market::valid_price(q->ask);
    if (q && market::valid_price(q->last)) seen << q->last;
    if (two_sided) seen << (q->bid + q->ask) / 2;
    if (two_sided && method == market::TriggerMethod::Last) seen << q->bid << q->ask;
    Reach r{*std::min_element(seen.cbegin(), seen.cend()), *std::max_element(seen.cbegin(), seen.cend()),
            fmt::price(now_price, 2)};
    if (two_sided && method == market::TriggerMethod::Last)
        r.at += QStringLiteral(" (%1 × %2)").arg(fmt::price(q->bid, 2), fmt::price(q->ask, 2));
    return r;
}
}  // namespace

bool OrderService::trigger_now_issues(QVector<Issue>& out, const market::PriceTrigger& t, const QString& broker_id, const QString& code,
                                      const QString& name) const {
    auto refuse = [&](const QString& c, const QString& text) {
        out.push_back(Issue{Issue::Refusal, c, name.isEmpty() ? text : name + ": " + text, {}, false});
        return false;
    };
    QString why;
    const auto now_price = watched_price(trigger_instrument(t), broker_id, t.method, &why);
    if (!now_price) return refuse(code + ".data", why);
    // On its side of the last trade and the mid alike, whichever the exit watches, and of the bid and ask for the last-trade
    // method: reached, it fires at once.
    const auto r = reach_of(quote(trigger_instrument(t)), *now_price, t.method);
    if (t.at_or_above ? !(t.price > r.hi + kEps) : !(t.price < r.lo - kEps))
        return refuse(code + ".side", tr("%1 is at %2: an exit that waits for %3 would sell at once.")
                                          .arg(t.symbol, r.at, market::trigger_text(t)));
    return true;
}

void OrderService::trigger_move_issues(QVector<Issue>& out, const market::OrderRequest& r, const QString& broker_id) const {
    const auto& t = *r.trigger;
    if (!market::on_trigger_grid(t.price)) {
        out.push_back(Issue{Issue::Refusal, "trigger.tick", tr("%1 isn't a price %2 is quoted at (nearest: %3).")
                                                                 .arg(fmt::decimal(t.price, 2, 6), t.symbol,
                                                                      fmt::price(market::snap_trigger(t.price))), {}, false});
        return;
    }
    if (trigger_now_issues(out, t, broker_id, "trigger", {}))
        out.push_back(Issue{Issue::Pass, "trigger.side", tr("%1 on its side of %2 now, live from the broker").arg(market::trigger_text(t), t.symbol),
                            {}, false});
}

void OrderService::option_bracket_issues(QVector<Issue>& out, const OptionExits& o, const std::array<market::OrderRequest, 3>& legs) const {
    const auto& e = legs[0];
    const int before = int(out.size());
    auto refuse = [&](const QString& code, const QString& text) { out.push_back(Issue{Issue::Refusal, code, text, {}, false}); };
    // Bought to open, at a limit or at the market: the exits are pinned Close and sell what the entry bought. A market entry
    // has the market order's own checks (the regular session; on a live account, a fresh real-time quote).
    if (e.side != Side::Buy)
        refuse("bracket.option.side", tr("An option bracket buys its option to open: a call to gain from a rise, a put to gain from a fall."));
    if (e.type != market::OrderType::Limit && e.type != market::OrderType::Market)
        refuse("bracket.option.entry", tr("An option bracket's entry is a limit or market order on the option."));
    // A market entry with no offer to buy from (no ask, or none above zero): said, never silent. A live account is refused
    // by the market order's own strict quote check; on paper the estimate falls back to the mid or the last.
    if (e.type == market::OrderType::Market) {
        const auto q = quote(e.instrument);
        if (!q || !market::valid_price(q->ask))
            out.push_back(Issue{Issue::Notice, "bracket.option.ask",
                                tr("The option has no ask now: a market entry buys at whatever it is offered at when the order "
                                   "arrives."), {}, true});
    }
    const bool up = OptionExits::gains_up(e);
    const double tp = o.target_level, sl = o.stop_level;
    const QString sym = o.underlying.code;
    const bool levels = option_level_issues(out, o, e.instrument, up);
    // The broker's data and the levels against it: a level the underlying has already reached fires as soon as the entry
    // fills. Each level is checked against both the last trade and the mid, whichever the exits watch.
    QString why;
    const auto now_price = watched_price(o.underlying, e.broker, o.method, &why);
    if (!now_price) {
        refuse("bracket.option.data", why);
    } else if (levels) {
        const auto r = reach_of(quote(o.underlying), *now_price, o.method);
        const double hi = r.hi, lo = r.lo;
        const QString& at = r.at;
        if (up ? !(tp > hi + kEps) : !(tp < lo - kEps))
            refuse("bracket.option.target", tr("The take profit waits for %1, and %2 is at %3: it would sell as soon as the entry fills.")
                                                .arg(market::trigger_text(*legs[1].trigger), sym, at));
        if (up ? !(sl < lo - kEps) : !(sl > hi + kEps))
            refuse("bracket.option.stop", tr("The stop loss waits for %1, and %2 is at %3: it would sell as soon as the entry fills.")
                                              .arg(market::trigger_text(*legs[2].trigger), sym, at));
    }
    if (int(out.size()) == before)
        out.push_back(Issue{Issue::Pass, "bracket.order",
                            up ? tr("%1 between the stop loss and the take profit, live from the broker").arg(sym)
                               : tr("%1 between the take profit and the stop loss, live from the broker").arg(sym), {}, false});
    option_exit_notes(out, o);
}

bool OrderService::option_level_issues(QVector<Issue>& out, const OptionExits& o, const Instrument& option, bool up) const {
    auto refuse = [&](const QString& code, const QString& text) { out.push_back(Issue{Issue::Refusal, code, text, {}, false}); };
    if (o.exit_type != market::OrderType::Market && o.exit_type != market::OrderType::Limit)
        refuse("bracket.option.exit_type", tr("An option bracket's exits are market or limit orders."));
    // The exits watch the option's own underlying, never another stock.
    if (!o.underlying.valid() || !option.underlying || o.underlying.id != option.underlying)
        refuse("bracket.option.underlying", tr("The exits must wait for the price of this option's own underlying."));
    const double tp = o.target_level, sl = o.stop_level;
    const QString sym = o.underlying.code;
    bool levels = true;
    for (int k = 1; k < 3; ++k) {
        const double level = k == 1 ? tp : sl;
        const QString code = market::bracket_role_key(k == 1 ? market::BracketRole::TakeProfit : market::BracketRole::StopLoss);
        const QString name = k == 1 ? tr("Take profit") : tr("Stop loss");
        if (!market::valid_price(level)) {
            refuse(code + ".trigger", tr("%1: enter the %2 price it waits for.").arg(name, sym));
            levels = false;
        } else if (!market::on_trigger_grid(level)) {
            refuse(code + ".trigger.tick", tr("%1: %2 isn't a price %3 is quoted at (nearest: %4).")
                                               .arg(name, fmt::decimal(level, 2, 6), sym, fmt::price(market::snap_trigger(level))));
            levels = false;
        }
    }
    if (levels && (up ? !(sl < tp - kEps) : !(sl > tp + kEps)))
        refuse("bracket.exits.order", up ? tr("The stop loss's level (%1) must be below the take profit's (%2).").arg(fmt::price(sl), fmt::price(tp))
                                         : tr("The stop loss's level (%1) must be above the take profit's (%2).").arg(fmt::price(sl), fmt::price(tp)));
    return levels;
}

void OrderService::option_exit_notes(QVector<Issue>& out, const OptionExits& o) const {
    const QString sym = o.underlying.code;
    if (o.exit_type == market::OrderType::Limit)
        out.push_back(Issue{Issue::Warning, "bracket.option.limit",
                            tr("A limit exit may not fill when %1 reaches its level: the option can trade below the limit. The "
                               "position then has no exit.").arg(sym), {}, false});
    if (!o.regular_hours_only)
        out.push_back(Issue{Issue::Notice, "bracket.option.hours",
                            tr("The exits may fire outside regular hours, when the option doesn't trade: they would then wait for "
                               "the open."), {}, false});
}

void OrderService::premium_bracket_issues(QVector<Issue>& out, const std::array<market::OrderRequest, 3>& legs) const {
    const auto& e = legs[0];
    auto refuse = [&](const QString& code, const QString& text) { out.push_back(Issue{Issue::Refusal, code, text, {}, false}); };
    // Bought to open, at a limit or at the market, as a B10 bracket is: the exits are pinned Close and sell what it bought.
    if (e.side != Side::Buy)
        refuse("bracket.option.side", tr("An option bracket buys its option to open: a call to gain from a rise, a put to gain from a fall."));
    if (e.type != market::OrderType::Limit && e.type != market::OrderType::Market)
        refuse("bracket.option.entry", tr("An option bracket's entry is a limit or market order on the option."));
    if (e.type == market::OrderType::Market) {
        const auto q = quote(e.instrument);
        if (!q || !market::valid_price(q->ask))
            out.push_back(Issue{Issue::Notice, "bracket.option.ask",
                                tr("The option has no ask now: a market entry buys at whatever it is offered at when the order "
                                   "arrives."), {}, true});
    }
    // In premium, as a stock bracket's: stop < entry < target, a market entry at the price it would buy at now. Each exit's
    // own checks (above) keep its price on the option's ladder and above zero.
    bracket_price_issues(out, legs[0], legs[1], legs[2], false);
    // A live stop sells at the market once triggered, and the check below is made on the option's quote: that quote must
    // be this broker's own, streaming now and strict, as B10's exits need the underlying's (an indicative quote from
    // another provider never counts).
    if (const QString why = premium_quote_problem(e); !why.isEmpty())
        refuse("bracket.option.quote", tr("A live option bracket's stop is checked against this broker's live quote for the "
                                          "option: %1.").arg(why));
    // The stop below the bid whatever the entry (B2's rule asked it only of an entry that trades at once).
    premium_stop_bid_issues(out, legs[0], legs[2]);
    out.push_back(Issue{Issue::Warning, "bracket.option.stop_quote",
                        tr("A stop on an option triggers on its quote: on a wide or thin quote it can trigger early and sell well "
                           "below the stop."), {}, false});
    if (legs[2].type == market::OrderType::StopLimit)
        out.push_back(Issue{Issue::Warning, "bracket.stoplimit",
                            tr("A stop-limit may not fill if the price gaps through it. The position then has no stop."), {}, false});
}

QString OrderService::premium_quote_problem(const market::OrderRequest& e) const {
    if (paper_of(e.broker, e.account) != market::PaperFlag::Live) return {};
    const auto q = quote(e.instrument);
    if (!q) return tr("there is no quote for it");
    if (q->quote_provider != e.broker)
        return tr("its quote comes from %1, not from this broker").arg(q->quote_provider.isEmpty() ? tr("another source") : q->quote_provider);
    if (!q->feed.isEmpty() && q->feed != "live" && q->feed != "demo")
        return tr("this broker's data for it isn't streaming now (%1)").arg(q->feed);
    const Millis t = now();
    const Millis max_age = Millis(limits_.market_quote_max_age_s) * 1000;
    if (const auto bid = market::price_for(*q, Side::Sell, market::Strictness::Strict, t, max_age); !bid.price) return bid.reason;
    if (const auto ask = market::price_for(*q, Side::Buy, market::Strictness::Strict, t, max_age); !ask.price) return ask.reason;
    return {};
}

void OrderService::premium_stop_bid_issues(QVector<Issue>& out, const market::OrderRequest& e, const market::OrderRequest& sl) const {
    if (!market::valid_price(sl.stop_price)) return;
    const auto q = quote(e.instrument);
    if (!q) return;
    const bool live = paper_of(e.broker, e.account) == market::PaperFlag::Live;
    const Millis t = now();
    const auto bid = live ? market::price_for(*q, Side::Sell, market::Strictness::Strict, t, Millis(limits_.market_quote_max_age_s) * 1000)
                          : market::price_for(*q, Side::Sell, market::Strictness::Estimate, t, freshness_ms_);
    if (!bid.price) return;
    if (sl.stop_price >= *bid.price - kEps)
        out.push_back(Issue{Issue::Refusal, "stop_loss.stop.side",
                            tr("Stop loss: at %1 it is at or above the option's bid (%2). When the entry fills it would trigger at "
                               "once and sell at the bid.").arg(fmt::price(sl.stop_price), fmt::price(*bid.price)), {}, false});
}

std::function<QString()> OrderService::premium_write_check(const market::OrderRequest& e) const {
    const auto q = quote(e.instrument);
    const bool market_entry = e.type == market::OrderType::Market;
    const Millis max_age = Millis(limits_.market_quote_max_age_s) * 1000;
    auto clock = env_.now;
    const QString stale = tr("The option's quote went stale while the bracket waited for the broker, so its stop's check no longer "
                             "holds. Nothing was sent: confirm it again.");
    return [q, market_entry, max_age, clock, stale]() -> QString {
        if (!q) return stale;
        const Millis t = clock ? clock() : QDateTime::currentMSecsSinceEpoch();
        if (!market::price_for(*q, Side::Sell, market::Strictness::Strict, t, max_age).price) return stale;
        if (market_entry && !market::price_for(*q, Side::Buy, market::Strictness::Strict, t, max_age).price) return stale;
        return {};
    };
}

QString OrderService::bracket_problem(const QString& bracket_id) const {
    const auto* e = bracket_leg(bracket_id, market::BracketRole::Entry);
    const auto* tp = bracket_leg(bracket_id, market::BracketRole::TakeProfit);
    const auto* sl = bracket_leg(bracket_id, market::BracketRole::StopLoss);
    // Exits for a position held have no entry and say so (0024). Anything else without one has lost it.
    if (is_exit_pair(bracket_id)) return market::exits_shape_problem(tp->request, sl->request, false);
    if (!e || !tp || !sl) return tr("an order of it is missing");
    return market::bracket_shape_problem(e->request, tp->request, sl->request);
}

void OrderService::entry_fill_stop_issues(QVector<Issue>& out, const market::OrderRequest& e, const market::OrderRequest& sl) const {
    // An entry that trades at once (a market order, or a limit through the market) fills now: its stop loss must already
    // be on the right side of the market, or it triggers as soon as the entry fills. A stop entry has its own side-of-market
    // check (B1). On a live account both questions are answered on a strict quote (a stale ask could hide that the limit
    // crosses), and without one the bracket is refused (B8); on paper the estimate decides, and no quote is no check.
    if (!market::valid_price(sl.stop_price)) return;
    if (e.type != market::OrderType::Market && e.type != market::OrderType::Limit) return;
    const bool live = paper_of(e.broker, e.account) == market::PaperFlag::Live;
    const auto q = quote(e.instrument);
    const Millis t = now();
    const Millis strict_age = limits_.market_quote_max_age_s * 1000;
    auto no_quote = [&](const QString& why) {
        if (live)
            out.push_back(Issue{Issue::Refusal, "stop_loss.stop.quote",
                                tr("Stop loss: a live bracket needs a fresh real-time quote to check that its stop won't trigger as "
                                   "soon as the entry fills: %1.").arg(why), {}, false});
    };
    if (!q) return no_quote(tr("no quote"));
    bool marketable = e.type == market::OrderType::Market;
    if (!marketable) {
        const auto side = live ? market::price_for(*q, e.side, market::Strictness::Strict, t, strict_age)
                               : market::price_for(*q, e.side, market::Strictness::Estimate, t, freshness_ms_);
        if (!side.price) return no_quote(side.reason);
        marketable = e.side == Side::Buy ? e.limit_price >= *side.price - kEps : e.limit_price <= *side.price + kEps;
    }
    if (!marketable) return;
    const auto check = live ? market::price_for(*q, sl.side, market::Strictness::Strict, t, strict_age)
                            : market::price_for(*q, sl.side, market::Strictness::Estimate, t, freshness_ms_);
    if (!check.price) return no_quote(check.reason);
    if (sl.side == Side::Sell ? sl.stop_price >= *check.price - kEps : sl.stop_price <= *check.price + kEps)
        out.push_back(Issue{Issue::Refusal, "stop_loss.stop.side",
                            tr("Stop loss: at %1 it is at or through the market (%2), so it would trigger as soon as the entry "
                               "fills.").arg(fmt::price(sl.stop_price), fmt::price(*check.price)), {}, false});
}

std::optional<BracketConfirmation> OrderService::confirm_bracket(const BracketDraft& d, const QSet<QString>& acks, QVector<Issue>* issues) {
    const auto list = validate_bracket(d, acks);
    if (issues) *issues = list;
    if (blocks(list, acks)) return std::nullopt;
    auto* b = broker(d.entry.broker);
    if (!b) return std::nullopt;
    BracketConfirmation c;
    c.draft = d;
    c.legs = d.legs();
    // The entry's effect is pinned as a single order's; the exits close the position the entry opens, by rule.
    c.legs[0].effect = position_effect(Draft{market::OrderOp::Place, c.legs[0], {}});
    c.legs[1].effect = c.legs[2].effect = market::PositionEffect::Close;
    c.hash = bracket_hash(c.legs);
    c.generation = b->router->connection_generation();
    c.account = d.entry.account;
    c.paper = paper_of(d.entry.broker, c.account);
    c.acks = acks;
    c.expires_at = now() + kConfirmationMs;
    return c;
}

BracketSubmitResult OrderService::submit_bracket(const BracketConfirmation& c) {
    BracketSubmitResult res;
    const QString nothing = tr("Nothing was transmitted.");
    if (now() > c.expires_at) {
        res.message = tr("The confirmation expired after 30 s.") + " " + nothing;
        return res;
    }
    res.issues = validate_bracket(c.draft, c.acks);
    if (blocks(res.issues, c.acks)) {
        res.message = tr("A check failed when the bracket was about to be sent.") + " " + nothing;
        return res;
    }
    const QString broker_id = c.draft.entry.broker;
    auto* b = broker(broker_id);
    if (!b) {
        res.message = tr("The broker is not connected.") + " " + nothing;
        return res;
    }
    if (b->router->connection_generation() != c.generation) {
        res.message = tr("The broker connection changed since you confirmed.") + " " + nothing;
        return res;
    }
    if (c.draft.entry.account != c.account || paper_of(broker_id, c.account) != c.paper) {
        res.message = tr("The account or its paper/live status changed since you confirmed.") + " " + nothing;
        return res;
    }
    // The legs as the draft makes them now, with the confirmed effects: any other leg is a different bracket.
    auto legs = c.draft.legs();
    for (int k = 0; k < 3; ++k) legs[k].effect = c.legs[k].effect;
    if (bracket_hash(legs) != c.hash) {
        res.message = tr("The bracket changed since you confirmed.") + " " + nothing;
        return res;
    }
    if (legs[0].effect != market::PositionEffect::Open ||
        position_effect(Draft{market::OrderOp::Place, legs[0], {}}) != market::PositionEffect::Open) {
        res.message = tr("The entry no longer opens a position (a position or an order changed since you confirmed).") + " " + nothing;
        return res;
    }
    QJsonObject acks;
    for (const auto& a : c.acks) acks[a] = true;
    return send_bracket(legs, acks, c.hash, c.generation, c.paper);
}

BracketSubmitResult OrderService::send_bracket(const std::array<market::OrderRequest, 3>& legs, const QJsonObject& acks, const QByteArray& hash,
                                               quint64 generation, market::PaperFlag paper) {
    BracketSubmitResult res;
    const auto g = send_group({legs[0], legs[1], legs[2]}, acks, hash, generation, paper);
    res.bracket_id = g.id;
    for (int k = 0; k < g.refs.size(); ++k) res.order_refs[k] = g.refs[k];
    res.message = g.message.isEmpty() ? g.refused : g.message;
    res.sent = res.message.isEmpty();
    return res;
}

OrderService::GroupResult OrderService::send_group(QVector<market::OrderRequest> legs, const QJsonObject& acks, const QByteArray& hash,
                                                   quint64 generation, market::PaperFlag paper) {
    GroupResult res;
    const int n = int(legs.size());
    const bool pair = legs[0].exits_only;  // the exits of a position held (0024): a take profit and a stop loss, no entry
    const QString broker_id = legs[0].broker;
    const QString account = legs[0].account;
    auto* b = broker(broker_id);
    const QString id = new_id();
    const Millis deadline = QDateTime::currentMSecsSinceEpoch() + ack_timeout_ms_ - std::min(2000, ack_timeout_ms_ / 5);
    for (auto& l : legs) l.order_ref = new_id();
    QVector<market::OrderOp> ops;
    for (int k = 0; k < n; ++k) {
        auto& l = legs[k];
        l.bracket_id = id;
        if (k > 0 && !pair) l.parent_ref = legs[0].order_ref;
        l.broker = broker_id;
        l.account = account;
        market::OrderOp op;
        op.op_id = new_id();
        op.kind = market::OrderOp::Place;
        op.request = l;
        op.payload_hash = hash;  // the group's one confirmation
        op.profile = broker_id;
        op.account = account;
        op.paper = paper;
        op.connection_generation = generation;
        op.client_id = b->router->client_id();
        op.deadline = deadline;
        ops.push_back(op);
    }
    // All of them or none: if this commit fails, nothing is sent.
    if (!journal_.record_ops(ops, now(), acks)) {
        res.message = pair ? tr("The exits couldn't be recorded in the journal, so nothing was transmitted.")
                           : tr("The bracket couldn't be recorded in the journal, so nothing was transmitted.");
        qWarning().noquote() << "Order journal:" << (pair ? "exits" : "bracket") << "commit failed; nothing sent for" << legs[0].instrument.code;
        return res;
    }
    res.id = id;
    const Millis t = now();
    for (const auto& op : ops) {
        TrackedOrder o;
        o.order_ref = op.request.order_ref;
        o.broker = broker_id;
        o.account = account;
        o.paper = paper;
        o.request = op.request;
        apply(o, OrderState::Submitting, "local");
        o.created = o.updated = t;
        o.client_id = op.client_id;
        o.last_op = op.op_id;
        add_order(o);
        journal_local(o, OrderState::Submitting, {});
        changed(orders_.back());
        res.refs << o.order_ref;
    }
    const auto& first = legs[0];
    remember_sent(pair ? exits_key(broker_id, account, legs[0], legs[1]) : sent_key(broker_id, account, first));
    if (crash_ && crash_(CrashPoint::AfterIntent)) {
        res.message = "stopped after the intent commit (test)";
        return res;
    }
    qInfo().noquote() << "Order:" << (pair ? "exits" : "bracket") << first.instrument.code << side_text(first.side)
                      << QString::number(first.quantity, 'g', 12) << "account" << base::mask_account(account) << "bracket" << id;
    const QStringList refs = res.refs;
    QStringList op_ids;
    for (auto& op : ops) {
        op_ids << op.op_id;
        arm_ack_timer(op.request.order_ref);
        op.still_valid = transmit_check(Draft{market::OrderOp::Place, op.request, {}}, paper);
    }
    // Decision 0020: a live premium bracket's held stop is exempt from its own leg's check, so the entry's carries the
    // group's: the option's quote copied now must still be fresh when the entry is written, or none of the three is.
    if (!pair && ops[0].request.exit_basis == market::ExitBasis::Premium && paper == market::PaperFlag::Live) {
        auto own = ops[0].still_valid;
        auto group = premium_write_check(ops[0].request);
        ops[0].still_valid = [own, group]() -> QString {
            if (own)
                if (QString why = own(); !why.isEmpty()) return why;
            return group();
        };
    }
    QPointer<OrderService> self(this);
    auto in_call = std::make_shared<bool>(true);
    auto refused_now = std::make_shared<QString>();
    auto taken = std::make_shared<QVector<bool>>(n, false);
    const auto done = [self, refs, op_ids, pair, in_call, refused_now, taken](QVector<market::DispatchResult> rs) {
        if (!self) return;
        if (self->crash_ && self->crash_(CrashPoint::AfterTransmit)) return;
        bool any_sent = false, any_refused = false;
        for (int k = 0; k < refs.size(); ++k) {
            if (k >= rs.size()) {
                // No answer for this leg: it may have been written. Unknown, never Rejected (a working order isn't lost).
                if (auto* o = self->find(refs[k]); o && o->state == OrderState::Submitting) {
                    o->maybe_sent = true;
                    self->set_state(*o, OrderState::Unknown, tr("The broker gave no answer for this order; it may have been sent."));
                }
                any_refused = true;
                continue;
            }
            const market::DispatchResult& r = rs[k];
            any_sent = any_sent || r.sent;
            any_refused = any_refused || !r.sent;
            if (r.sent) {
                (*taken)[k] = true;
                self->journal_.mark_dispatched(op_ids[k], self->now(), r.broker_order_id);
                if (auto* o = self->find(refs[k])) {
                    o->dispatched = true;
                    if (!r.broker_order_id.isEmpty()) o->broker_order_id = r.broker_order_id;
                    if (!r.message.isEmpty()) o->message = r.message;  // what the router knows about it (written untransmitted, say)
                    // A reconcile requested from now on sees what was just written (it follows on the same link).
                    o->reconcile_mark = self->reconcile_seq_;
                    self->changed(*o);
                }
                self->arm_ack_timer(refs[k]);
                continue;
            }
            self->stop_ack_timer(refs[k]);
            const QString msg = tr("Not transmitted: %1").arg(r.message.isEmpty() ? tr("the broker connection refused it") : r.message);
            qWarning().noquote() << "Order not transmitted:" << refs[k] << r.message;
            if (auto* o = self->find(refs[k]); o && o->state == OrderState::Submitting) self->set_state(*o, OrderState::Rejected, msg);
            if (*in_call && refused_now->isEmpty()) *refused_now = msg;
            Q_EMIT self->dispatch_failed(refs[k], msg);
        }
        if (pair && rs.size() < refs.size()) {
            // Whatever the router did say: an order nobody answered for may be working, so this never reads as "not sent".
            qWarning().noquote() << "Exits: no answer for both" << refs[0] << refs[1];
            if (*in_call) *refused_now = tr("The broker didn't answer for both exits. Check the Orders panel before you place them again.");
            return;
        }
        if (!any_sent || !any_refused) return;
        if (pair) {
            // Decision 0024: the app cancels nothing. A stop loss alone still protects the position; a take profit alone is
            // said, and flagged on the orders.
            qWarning().noquote() << "Exits: only one of the two was sent" << refs[0] << refs[1];
            if (!*in_call) return;
            const QString why = *refused_now;
            *refused_now = (*taken)[1] ? tr("Only the stop loss was sent, so the position has a stop and no target. Take profit: %1").arg(why)
                                       : tr("Only the take profit was sent, so the position has NO stop. Stop loss: %1").arg(why);
            return;
        }
        // A broker that broke the all-or-none rule: the legs it took are cancelled by the bracket rule (a leg rejected while
        // the entry has filled nothing), once they can be named. Said, so the owner isn't told nothing went out.
        qWarning().noquote() << "Bracket: the broker took only part of it; cancelling the rest" << refs[0];
        if (*in_call) *refused_now = tr("The broker took only part of the bracket, so the app cancels the orders it took.");
    };
    if (pair) b->router->dispatch_exits(ops[0], ops[1], done);
    else b->router->dispatch_bracket(ops[0], ops[1], ops[2], done);
    *in_call = false;
    res.taken = *taken;
    res.refused = *refused_now;
    return res;
}

// ================================================================ exits for a position already held (decision 0024)
std::array<market::OrderRequest, 2> ExitsDraft::legs() const {
    // As a bracket's exits are built, from the entry that would have opened the position.
    BracketDraft b;
    b.entry.broker = broker;
    b.entry.account = account;
    b.entry.instrument = instrument;
    b.entry.contract = contract;
    b.entry.side = other_side(side);
    b.entry.quantity = quantity;
    b.target_price = target_price;
    b.stop_type = stop_type;
    b.stop_price = stop_price;
    b.stop_limit_price = stop_limit_price;
    b.option = option;
    b.exit_basis = exit_basis;
    auto l = b.legs();
    l[1].exits_only = l[2].exits_only = true;
    return {l[1], l[2]};
}

Draft ExitsDraft::single(market::BracketRole role) const {
    Draft d;
    d.request = legs()[role == market::BracketRole::StopLoss ? 1 : 0];
    d.request.bracket_role = market::BracketRole::None;
    d.request.exits_only = false;
    d.request.exit_basis = market::ExitBasis::Own;
    d.request.closes_only = true;
    return d;
}

bool OrderService::is_exit_pair(const QString& bracket_id) const {
    if (bracket_id.isEmpty() || bracket_leg(bracket_id, market::BracketRole::Entry)) return false;
    const auto* tp = bracket_leg(bracket_id, market::BracketRole::TakeProfit);
    const auto* sl = bracket_leg(bracket_id, market::BracketRole::StopLoss);
    return tp && sl && tp->request.exits_only && sl->request.exits_only;
}

QVector<Issue> OrderService::validate_exits(const ExitsDraft& d, const QSet<QString>& acks) const {
    const auto legs = d.legs();
    const auto& tp = legs[0];
    const auto& sl = legs[1];
    QVector<Issue> out;
    auto refuse = [&](const QString& code, const QString& text) { out.push_back(Issue{Issue::Refusal, code, text, {}, false}); };
    // Each order's own checks: the account, the contract, the ticks. What is the same for both is said once; an exit's own
    // refusal names it. What an exit leaves to its bracket's entry (the position, duplicates, cover) is checked below.
    static const QSet<QString> once{"account.on", "quantity", "quantity.whole", "spread", "quote.delayed"};
    QSet<QString> said;
    for (int k = 0; k < 2; ++k)
        for (auto i : validate_order(Draft{market::OrderOp::Place, legs[k], {}}, acks, true)) {
            if (once.contains(i.code) || shared_by_legs(i.code)) {
                if (!said.contains(i.code)) out.push_back(i);
                said.insert(i.code);
            } else if (i.level == Issue::Refusal || i.level == Issue::Warning) {
                i.code = market::bracket_role_key(legs[k].bracket_role) + "." + i.code;
                i.text = (k == 0 ? tr("Take profit") : tr("Stop loss")) + ": " + i.text;
                out.push_back(i);
            }
        }
    if (account_refusal(d.broker, d.account, false)) return out;  // nothing else can be said for an account that can't trade
    const auto caps = broker(d.broker)->router->capabilities();
    const bool option = d.instrument.is_option();
    const bool premium = option && d.exit_basis == market::ExitBasis::Premium;
    const bool watching = option && d.exit_basis == market::ExitBasis::Underlying;
    const bool live = paper_of(d.broker, d.account) == market::PaperFlag::Live;
    if (option) {
        if (watching && !(caps.conditional_exits && caps.option_exit_modes.contains(market::OptionBracketMode::Underlying)))
            refuse("exits.unsupported", tr("This broker can't hold exits that wait for the underlying's price on an option you already hold."));
        else if (premium && !caps.option_exit_modes.contains(market::OptionBracketMode::Premium))
            refuse("exits.unsupported", tr("This broker doesn't link a take profit and a stop loss on an option you already hold. Place one of them."));
        else if (premium && caps.premium_option_brackets_paper_only && paper_of(d.broker, d.account) != market::PaperFlag::Paper)
            refuse("exits.paper", tr("Exits on the option's own price are still being checked on paper with this broker, so they "
                                     "aren't offered on a live account yet."));
    } else if (d.instrument.kind != InstrumentKind::Stock && d.instrument.kind != InstrumentKind::Etf) {
        refuse("exits.kind", tr("Exits are for stocks, ETFs and options."));
    } else if (!caps.exit_pairs) {
        refuse("exits.unsupported", tr("This broker doesn't link a take profit and a stop loss on a position you already hold. Place one of them."));
    }
    if (option ? !((watching && d.option) || (premium && !d.option)) : (d.exit_basis != market::ExitBasis::Own || d.option))
        refuse("exits.basis", !option ? tr("Only an option's exits wait for the underlying's price.")
                                      : tr("An option's exits must say whether they are on the option's price or the underlying's."));
    if (!watching && !market::has_stop(d.stop_type)) refuse("exits.stop.type", tr("The stop loss must be a stop or a stop-limit order."));
    // The position: this connection's, on the side the exits close, and free of every other closing order. Once for the two,
    // since only one of them can fill.
    if (held_position_issues(out, d.broker, d.account, sl)) {
        const auto cc = close_check(d.broker, d.account, sl, nullptr);
        if (!cc.fits()) {
            out.push_back(close_over_issue(d.broker, d.account, sl, cc));
        } else {
            out.push_back(Issue{Issue::Pass, "close.covered", tr("Closes %1 of the %2 held; the size limits don't apply to a close")
                                                                  .arg(qty_text(cc.need), qty_text(cc.held)), {}, false});
            const bool others = std::any_of(orders_.begin(), orders_.end(), [&](const TrackedOrder& o) {
                return o.broker == d.broker && o.account == d.account && o.request.side == d.side && live_order(o) &&
                       o.request.instrument.code.compare(d.instrument.code, Qt::CaseInsensitive) == 0;
            });
            if (others)
                out.push_back(Issue{Issue::Warning, "exits.others",
                                    tr("Other orders that close %1 are working, for %2 of the %3 held. These exits are for the rest.")
                                        .arg(d.instrument.code, qty_text(cc.held - cc.available), qty_text(cc.held)), {}, false});
        }
    }
    unknown_duplicate_issues(out, d.account, sl, {});
    cover_issues(out, d.broker, d.account, sl, nullptr);
    one_side_issues(out, d.broker, d.account, sl);
    if (watching && d.option) {
        // On the underlying: the levels in order, and each on its side of the price now, live from the broker that watches it.
        const bool levels = option_level_issues(out, *d.option, d.instrument, tp.trigger->at_or_above);
        QString why;
        if (!watched_price(d.option->underlying, d.broker, d.option->method, &why)) {
            refuse("exits.data", why);
        } else if (levels) {
            const bool a = trigger_now_issues(out, *tp.trigger, d.broker, "take_profit.trigger", tr("Take profit"));
            const bool z = trigger_now_issues(out, *sl.trigger, d.broker, "stop_loss.trigger", tr("Stop loss"));
            if (a && z)
                out.push_back(Issue{Issue::Pass, "exits.side", tr("%1 between the stop loss and the take profit, live from the broker")
                                                                   .arg(d.option->underlying.code), {}, false});
        }
        option_exit_notes(out, *d.option);
    } else if (market::valid_price(d.target_price) && market::valid_price(d.stop_price)) {
        const bool held_long = d.side == Side::Sell;
        const int before = int(out.size());
        exit_order_issue(out, held_long, d.target_price, d.stop_price);
        const double apart = caps.min_oco_stop_distance;
        auto too_close = [&](double from) { return apart > 0 && std::abs(from - d.stop_price) < apart - kEps; };
        if (too_close(d.target_price))
            refuse("exits.stop.distance", tr("This broker needs the stop loss at least %1 from the take profit.").arg(fmt::price(apart)));
        // Both trade on the same side, so one price checks both. Live: strict and fresh, or refused, for a stop-limit too.
        const QString no_option_quote = premium ? premium_quote_problem(sl) : QString();
        const auto q = quote(d.instrument);
        const auto check = !q   ? market::PriceCheck{std::nullopt, tr("No quote")}
                         : live ? market::price_for(*q, d.side, market::Strictness::Strict, now(), Millis(limits_.market_quote_max_age_s) * 1000)
                                : market::price_for(*q, d.side, market::Strictness::Estimate, now(), freshness_ms_);
        if (!no_option_quote.isEmpty()) {
            refuse("exits.option.quote", tr("A live option's exits are checked against this broker's live quote for the option: %1.").arg(no_option_quote));
        } else if (!check.price) {
            if (live) refuse("stop.quote", tr("Live exits need a fresh real-time quote to check that neither would trade at once: %1.").arg(check.reason));
            else
                out.push_back(Issue{Issue::Notice, "stop.quote", tr("No quote to check the prices against: an exit may trade at once."), {}, false});
        } else {
            const double mkt = *check.price;
            if (held_long ? d.stop_price >= mkt - kEps : d.stop_price <= mkt + kEps)
                refuse("exits.stop.side", (held_long ? tr("A stop loss at %1 is at or above the bid (%2), so it would sell at once.")
                                                     : tr("A stop loss at %1 is at or below the ask (%2), so it would buy at once."))
                                              .arg(fmt::price(d.stop_price), fmt::price(mkt)));
            else if (too_close(mkt))
                refuse("exits.stop.distance", tr("This broker needs the stop loss at least %1 from the market (%2).").arg(fmt::price(apart), fmt::price(mkt)));
            target_reached_issues(out, tp, mkt);
            if (int(out.size()) == before)
                out.push_back(Issue{Issue::Pass, "exits.side", tr("The market between the stop loss and the take profit"), {}, false});
        }
        if (premium)
            out.push_back(Issue{Issue::Warning, "bracket.option.stop_quote",
                                tr("A stop on an option triggers on its quote: on a wide or thin quote it can trigger early and sell well "
                                   "below the stop."), {}, false});
        if (d.stop_type == market::OrderType::StopLimit)
            out.push_back(Issue{Issue::Warning, "bracket.stoplimit",
                                tr("A stop-limit may not fill if the price gaps through it. The position then has no stop."), {}, false});
    }
    // The shape the routers send, as a backstop under the rules above: said only when nothing else was.
    const bool refused = std::any_of(out.cbegin(), out.cend(), [](const Issue& i) { return i.level == Issue::Refusal; });
    if (const QString shape = market::exits_shape_problem(tp, sl); !refused && !shape.isEmpty())
        refuse("exits.shape", tr("Not exits the app places: %1.").arg(shape));
    duplicate_issues(out, exits_key(d.broker, d.account, tp, sl));
    return out;
}

std::optional<ExitsConfirmation> OrderService::confirm_exits(const ExitsDraft& d, const QSet<QString>& acks, QVector<Issue>* issues) {
    const auto list = validate_exits(d, acks);
    if (issues) *issues = list;
    if (blocks(list, acks)) return std::nullopt;
    auto* b = broker(d.broker);
    if (!b) return std::nullopt;
    ExitsConfirmation c;
    c.draft = d;
    c.legs = d.legs();
    for (auto& l : c.legs) l.effect = market::PositionEffect::Close;  // checked above: they close the position held
    c.hash = bracket_hash(c.legs);
    c.generation = b->router->connection_generation();
    c.account = d.account;
    c.paper = paper_of(d.broker, d.account);
    c.acks = acks;
    c.expires_at = now() + kConfirmationMs;
    return c;
}

ExitsSubmitResult OrderService::submit_exits(const ExitsConfirmation& c) {
    ExitsSubmitResult res;
    auto nothing = [&](const QString& why) {
        res.message = why + " " + tr("Nothing was transmitted.");
        return res;
    };
    if (now() > c.expires_at) return nothing(tr("The confirmation expired after 30 s."));
    // The position too: gone, or no longer free, and nothing is sent.
    res.issues = validate_exits(c.draft, c.acks);
    if (blocks(res.issues, c.acks)) return nothing(tr("A check failed when the exits were about to be sent."));
    auto* b = broker(c.draft.broker);
    if (!b) return nothing(tr("The broker is not connected."));
    if (b->router->connection_generation() != c.generation) return nothing(tr("The broker connection changed since you confirmed."));
    if (c.draft.account != c.account || paper_of(c.draft.broker, c.account) != c.paper)
        return nothing(tr("The account or its paper/live status changed since you confirmed."));
    auto legs = c.draft.legs();
    for (auto& l : legs) l.effect = market::PositionEffect::Close;
    if (bracket_hash(legs) != c.hash) return nothing(tr("The exits changed since you confirmed."));
    QJsonObject acks;
    for (const auto& a : c.acks) acks[a] = true;
    const auto g = send_group({legs[0], legs[1]}, acks, c.hash, c.generation, c.paper);
    res.bracket_id = g.id;
    for (int k = 0; k < g.refs.size(); ++k) res.order_refs[k] = g.refs[k];
    res.message = g.message.isEmpty() ? g.refused : g.message;
    res.sent = res.message.isEmpty();
    res.stop_alone = !res.sent && g.taken.size() == 2 && g.taken[1] && !g.taken[0];
    return res;
}

void OrderService::bracket_exit_left_issues(QVector<Issue>& out, const market::OrderRequest& r, const TrackedOrder& target) const {
    using market::BracketRole;
    const auto role = target.request.bracket_role;
    const QString& id = target.request.bracket_id;
    const auto* e = bracket_leg(id, BracketRole::Entry);
    if (!market::is_exit(role) || !e) return;
    if (role_filled(id, role == BracketRole::StopLoss ? BracketRole::TakeProfit : BracketRole::StopLoss) <= kEps) return;
    // The bracket's own fills, not the positions: they lag, and other orders on the symbol aren't this bracket's.
    double bought = role_filled(id, BracketRole::Entry) + (entry_may_fill(*e) ? open_qty(*e) : 0.0);
    if (e->state == OrderState::Filled) bought = std::max(bought, e->request.quantity);  // its last executions may still be on their way
    const double free = std::max(0.0, bought - role_filled(id, BracketRole::TakeProfit) - role_filled(id, BracketRole::StopLoss));
    const double left = r.quantity - target.filled();
    if (left > free + kEps)
        out.push_back(Issue{Issue::Refusal, "close.over",
                            tr("The other exit has filled in part: %1 are left to close, and this exit is still for %2, so changing it could "
                               "sell or buy back too much. Wait for the broker to lower it, then try again; or cancel it.")
                                .arg(qty_text(free), qty_text(left)), {}, false});
}

void OrderService::exit_pair_amend_issues(QVector<Issue>& out, const market::OrderRequest& r, const TrackedOrder& target) const {
    auto refuse = [&](const QString& code, const QString& text) { out.push_back(Issue{Issue::Refusal, code, text, {}, false}); };
    const auto* tp = bracket_leg(target.request.bracket_id, market::BracketRole::TakeProfit);
    const auto* sl = bracket_leg(target.request.bracket_id, market::BracketRole::StopLoss);
    if (!broker_confirmed(tp) || !broker_confirmed(sl))
        refuse("bracket.incomplete", tr("The broker hasn't confirmed both of these exits, so neither can be changed. Cancel them if they don't settle."));
    const bool stop_target = target.order_ref == sl->order_ref;
    if ((stop_target ? tp : sl)->pending_amend)
        refuse("bracket.amend.pending", tr("The other exit has a change the broker hasn't confirmed yet. Wait for it, then try again."));
    const auto& tpr = stop_target ? tp->request : r;
    const auto& slr = stop_target ? r : sl->request;
    QString shape = market::exits_shape_problem(tp->request, sl->request, false);
    if (shape.isEmpty()) shape = market::exits_shape_problem(tpr, slr, false);
    if (!shape.isEmpty()) {
        refuse("bracket.amend.shape", tr("These exits don't fit together as a pair the app places (%1), so neither can be changed. "
                                         "Cancel them if they are still working.").arg(shape));
        return;
    }
    // Only the price changes, but a change sends the quantity again. When the other exit has just filled in part, the app may
    // not have heard yet that the broker lowered this one, and would raise it back above the position. So what this order has
    // left must fit in what is held and free beside this pair, which already allows for fills newer than the positions.
    if (held_position_issues(out, target.broker, target.account, target.request)) {
        const double left = r.quantity - target.filled();
        const double free = closable(target.broker, target.account, target.request.instrument.code, {}, target.request.bracket_id);
        if (left > free + kEps)
            refuse("close.over", tr("This exit is for %1, and only %2 are held and free, so changing it could sell or buy back too much. If "
                                    "the other exit just filled in part, wait for the broker to lower this one; else cancel it.")
                                     .arg(qty_text(left), qty_text(free)));
    }
    if (tpr.trigger && slr.trigger) {
        trigger_order_issue(out, tpr, slr);  // the moved level against the underlying: the trigger rule's own check
        return;
    }
    if (market::valid_price(tpr.limit_price) && market::valid_price(slr.stop_price) &&
        exit_order_issue(out, r.side == Side::Sell, tpr.limit_price, slr.stop_price))
        out.push_back(Issue{Issue::Pass, "bracket.order", tr("Stop loss and take profit in order"), {}, false});
    if (stop_target) {
        // Its side of the market is the stop's own check. An option's must be made on this broker's own quote.
        if (r.exit_basis == market::ExitBasis::Premium && !same_price(r.stop_price, target.request.stop_price))
            if (const QString why = premium_quote_problem(r); !why.isEmpty())
                refuse("exits.option.quote", tr("A live option's exits are checked against this broker's live quote for the option: %1.").arg(why));
    } else if (!same_price(r.limit_price, target.request.limit_price)) {
        target_reached_issues(out, r, estimate_price(r.instrument, r.side));
    }
}

QString OrderService::exit_pair_cancel_text(const TrackedOrder& target) const {
    if (!live_order(target)) return {};
    const QString& id = target.request.bracket_id;
    const bool stop = target.request.bracket_role == market::BracketRole::StopLoss;
    const auto* other = bracket_leg(id, stop ? market::BracketRole::TakeProfit : market::BracketRole::StopLoss);
    const bool other_live = other && live_order(*other);
    const auto* b = broker(target.broker);
    const auto caps = b && b->router ? b->router->capabilities() : market::BrokerCapabilities{};
    const bool takes_other = other_live && (caps.exit_cancel_cancels_other || caps.cancel_cancels_bracket);
    const QString what = stop ? tr("stop loss") : tr("take profit"), other_what = stop ? tr("take profit") : tr("stop loss");
    // What the pair covers, out of what is held (when the positions say).
    const double covers = std::max(open_qty(target), other_live ? open_qty(*other) : 0.0);
    const auto pos = position(target.broker, target.account, target.request.instrument.code);
    const double held = pos ? std::max(0.0, target.request.side == Side::Sell ? *pos : -*pos) : covers;
    if (held < kEps)
        return takes_other ? tr("This broker cancels the %1 with the %2. The account no longer holds the position. Cancel both exits?").arg(other_what, what)
                           : QString();
    const bool option = target.request.instrument.is_option();
    auto units = [&](double v) {
        return qty_text(v) + (option ? (v == 1 ? tr(" contract") : tr(" contracts")) : (v == 1 ? tr(" share") : tr(" shares")));
    };
    const bool part = covers < held - kEps;
    const QString n = part ? tr("%1 of the %2 held").arg(units(covers), qty_text(held)) : tr("the position (%1 held)").arg(units(held));
    if (takes_other)
        return tr("This broker cancels the %1 with the %2: %3 would stay open with no exit. Cancel both exits?").arg(other_what, what, n);
    if (other_live)
        return tr("Without the %1, %2 would keep the %3 but have %4. Cancel the %1?")
            .arg(what, n, other_what, stop ? tr("no stop") : tr("no target"));
    return tr("Without the %1, %2 would stay open with no exit. Cancel the %1?").arg(what, n);
}

QString OrderService::exit_pair_flag(const QString& bracket_id) const {
    const auto* tp = bracket_leg(bracket_id, market::BracketRole::TakeProfit);
    const auto* sl = bracket_leg(bracket_id, market::BracketRole::StopLoss);
    // An exit that ended while the other is still open: refused, or cancelled by someone other than this app, which asks
    // first. Nothing while the other's own cancel is out: some brokers report the linked one first.
    QString gone;
    auto check = [&](const TrackedOrder& x, const TrackedOrder& other, bool stop) {
        const bool refused = x.state == OrderState::Rejected;
        const bool given_up = x.state == OrderState::Unknown && x.resolved;  // the owner's word that it isn't there
        if (!refused && !given_up && !(x.state == OrderState::Cancelled && !x.last_op_cancel)) return;
        if (!live_order(other) || other.pending_cancel) return;
        double open = open_qty(other);
        if (const auto pos = position(other.broker, other.account, other.request.instrument.code))
            open = std::min(open, std::max(0.0, other.request.side == Side::Sell ? *pos : -*pos));
        if (open < kEps) return;  // the size flag says that the position is gone
        const QString how = refused ? tr("refused") : given_up ? tr("marked resolved") : tr("cancelled");
        gone = (stop ? tr("Stop loss %1: %2 have no stop") : tr("Take profit %1: %2 have no target")).arg(how, qty_text(open));
    };
    check(*sl, *tp, true);
    check(*tp, *sl, false);
    const QString size = bracket_size_flag(bracket_id, *sl, sl->request.side);
    return gone.isEmpty() ? size : size.isEmpty() ? gone : gone + QString::fromUtf8(" · ") + size;
}

QString OrderService::bracket_flag(const QString& bracket_id) const {
    const auto* e = bracket_leg(bracket_id, market::BracketRole::Entry);
    if (!e) return is_exit_pair(bracket_id) ? exit_pair_flag(bracket_id) : QString();
    // An exit that ended with nothing filled (cancelled in TWS or on the dashboard, or refused) while the entry may still
    // fill: what it buys would come with no stop, or no target, and so do the shares it already bought (B8). Not while the
    // entry's own cancel is out (the bracket is going), nor once an exit has filled (the other then ends by OCO). The app
    // cancels nothing for it.
    QString gone;
    if (entry_may_fill(*e) && !e->pending_cancel && role_filled(bracket_id, market::BracketRole::TakeProfit) <= kEps &&
        role_filled(bracket_id, market::BracketRole::StopLoss) <= kEps) {
        auto ended = [&](market::BracketRole role) -> QString {
            const auto* x = bracket_leg(bracket_id, role);
            if (!x || (x->state != OrderState::Cancelled && x->state != OrderState::Rejected)) return {};
            return x->state == OrderState::Cancelled ? tr("cancelled") : tr("refused");
        };
        const QString sl = ended(market::BracketRole::StopLoss), tp = ended(market::BracketRole::TakeProfit);
        const double held = role_filled(bracket_id, market::BracketRole::Entry);
        const QString who = held > kEps ? tr("the %1 held and the rest of the entry").arg(qty_text(held)) : tr("the entry would fill");
        if (!sl.isEmpty() && !tp.isEmpty())
            gone = tr("Both exits %1: %2 with no exit").arg(sl == tp ? sl : tr("ended"), who);
        else if (!sl.isEmpty())
            gone = held > kEps ? tr("Stop loss %1: %2 have no stop").arg(sl, who) : tr("Stop loss %1: %2 with no stop").arg(sl, who);
        else if (!tp.isEmpty())
            gone = held > kEps ? tr("Take profit %1: %2 have no target").arg(tp, who) : tr("Take profit %1: %2 with no target").arg(tp, who);
    }
    const QString size = bracket_size_flag(bracket_id, *e, other_side(e->request.side));
    if (gone.isEmpty()) return size;
    return size.isEmpty() ? gone : gone + QString::fromUtf8(" · ") + size;
}

QString OrderService::bracket_size_flag(const QString& bracket_id, const TrackedOrder& any, Side exit_side) const {
    const auto* e = &any;
    if (!positions_complete(e->broker)) return {};
    const QString& sym = e->request.instrument.code;
    const Side entry_side = other_side(exit_side);
    // This bracket's own working exits; nothing to flag without them.
    bool has_exits = false;
    for (const auto& ref : brackets_.value(bracket_id))
        if (const auto* o = order(ref); o && market::is_exit(o->request.bracket_role) && live_order(*o)) has_exits = true;
    if (!has_exits) return {};
    const auto pos = position(e->broker, e->account, sym);
    if (!pos) return {};
    // Over the symbol, not the one bracket: every bracket's exits (once each) and the other working closing orders, against
    // the position (with the fills the list doesn't show yet: it lags them) and what the working entries may still add.
    double closing = bracket_exit_hold(e->broker, e->account, sym, exit_side);
    double held_qty = (entry_side == Side::Buy ? 1 : -1) * *pos, to_come = 0;
    const Millis as_of = positions_of(e->broker).time;
    for (const auto& o : orders_) {
        if (o.broker != e->broker || o.account != e->account || o.request.instrument.code.compare(sym, Qt::CaseInsensitive) != 0) continue;
        for (const auto& [id, x] : o.executions)
            if (x.received > as_of) held_qty += o.request.side == entry_side ? x.qty : -x.qty;
        held_qty += o.request.side == entry_side ? status_only(o) : -status_only(o);
        if (!live_order(o) || market::is_exit(o.request.bracket_role)) continue;
        const double rest = open_qty(o);
        if (o.request.side == exit_side) closing += rest;
        else if (o.request.bracket_role == market::BracketRole::Entry) to_come += rest;
    }
    if (closing <= held_qty + to_come + kEps) return {};
    return tr("Position %1, exits for %2").arg(qty_text(held_qty), qty_text(closing));
}

void OrderService::schedule_orphan_check(const QString& bracket_id) {
    if (bracket_id.isEmpty() || orphan_checks_.contains(bracket_id)) return;
    orphan_checks_.insert(bracket_id);
    // Queued: the check may send cancels, which must not run inside the update that triggered it.
    QTimer::singleShot(0, this, [this, bracket_id] {
        orphan_checks_.remove(bracket_id);
        cancel_orphans(bracket_id);
    });
}

void OrderService::cancel_orphans(const QString& bracket_id) {
    // An entry that ended with nothing filled leaves exits that can only open a position nobody asked for. The brokers are
    // expected to cancel them with it; the app doesn't rely on that (B2). A partly filled entry keeps its exits (D4).
    // Three rules, all only while the entry has filled nothing (a partly filled entry keeps its exits: they protect the
    // filled shares, D4), and only on the broker's own word (a Rejected only an error report said may be overridden):
    //  - the entry ended: its exits can only open a position nobody asked for;
    //  - an exit was rejected (a broker that took only part of the bracket): the entry would fill with one exit or none;
    //  - an exit is absent (B3): never reported by the broker, and not found by a complete reconcile requested after it
    //    was sent. On IB that is a bracket that reached TWS only in part (the app stopped between the writes, or the
    //    connection dropped what the socket hadn't sent): TWS holds the legs it got untransmitted, and the entry is
    //    cancelled rather than ever transmitted without its exits.
    const auto* e = bracket_leg(bracket_id, market::BracketRole::Entry);
    if (!e || role_filled(bracket_id, market::BracketRole::Entry) > kEps) return;
    const bool entry_dead = terminal(e->state) && e->state != OrderState::Replaced && e->state != OrderState::Filled && !e->final_from_error;
    const auto* br = broker(e->broker);
    const quint64 reconciled = br ? br->reconciled_ok_seq : 0;
    bool exit_rejected = false, exit_absent = false;
    for (auto role : {market::BracketRole::TakeProfit, market::BracketRole::StopLoss}) {
        const auto* x = bracket_leg(bracket_id, role);
        if (x && x->state == OrderState::Rejected && !x->final_from_error) exit_rejected = true;
        // Never reported by the broker at all, and not found by a complete reconcile requested after it was sent (or read
        // from the journal): whatever its id, the broker doesn't have it.
        if (x && x->state == OrderState::Unknown && x->broker_status.isEmpty() && reconciled > x->reconcile_mark) exit_absent = true;
    }
    if (!entry_dead && !exit_rejected && !exit_absent) return;
    // Its own changes (the cancels, the messages) don't queue another check: a refused cancel is tried again at the next
    // reconcile, not on every turn of the event loop. The broker's answers to the cancels do queue one, as any change does.
    in_orphan_check_ = true;
    const QString why = entry_dead      ? tr("The entry ended unfilled, so the app cancelled this exit.")
                        : exit_rejected ? tr("An exit of this bracket was rejected, so the app cancelled the rest of the bracket.")
                                        : tr("An exit of this bracket never reached the broker, so the app cancelled the rest of the bracket.");
    for (const auto& ref : brackets_.value(bracket_id)) {
        const auto* x = order(ref);
        if (!x || x->pending_cancel || !x->app_owned) continue;
        if (entry_dead && !market::is_exit(x->request.bracket_role)) continue;
        if (!(x->working() || x->state == OrderState::Unknown)) continue;
        if (!x->cancellable()) {
            // Unknown, or not yet named by the broker: checked again when it reports the order, and at each reconcile.
            continue;
        }
        const auto r = cancel(ref);
        if (auto* o = find(ref)) {
            // A failed cancel stays on the order, and is tried again at the next check (each reconcile, each change).
            o->message = r.sent ? why : tr("%1 The app couldn't send the cancel (%2); it tries again.").arg(why, r.message);
            if (r.sent) journal_local(*o, o->state, why);
            changed(*o);
        }
        if (!r.sent) qWarning().noquote() << "Bracket: couldn't cancel" << ref << r.message;
    }
    in_orphan_check_ = false;
}

const TrackedOrder* OrderService::order(const QString& order_ref) const {
    // The index, not a scan: the Orders table asks for every cell and role. Same answer: the first order with the ref.
    const auto it = by_ref_.constFind(order_ref);
    return it == by_ref_.constEnd() ? nullptr : it.value();
}

TrackedOrder& OrderService::add_order(TrackedOrder o) {
    orders_.push_back(std::move(o));
    TrackedOrder& added = orders_.back();
    added.reconcile_mark = reconcile_seq_;
    if (!by_ref_.contains(added.order_ref)) by_ref_.insert(added.order_ref, &added);  // the first with a ref wins
    if (!added.request.bracket_id.isEmpty() && !brackets_[added.request.bracket_id].contains(added.order_ref))
        brackets_[added.request.bracket_id].append(added.order_ref);
    track_unknown(added);
    return added;
}

void OrderService::track_unknown(const TrackedOrder& o) {
    // An order Alpaca ended for the day is Unknown only in the neutral state: it is shown as ended, not as a problem (A3 item 5).
    const bool ended_for_day = o.broker_status == "done_for_day";
    // Only the app's own orders: one placed outside it (an Inactive order in TWS) is the broker's to explain, not a send the
    // app can't prove (DEF-09). It is still listed, read-only, under its own state.
    if (o.app_owned && o.state == OrderState::Unknown && !o.resolved && !ended_for_day) unknown_refs_.insert(o.order_ref);
    else unknown_refs_.remove(o.order_ref);
}

TrackedOrder* OrderService::find(const QString& ref) {
    const auto it = by_ref_.constFind(ref);
    return it == by_ref_.constEnd() ? nullptr : it.value();
}

TrackedOrder* OrderService::match_exit(const QString& broker_id, const market::OrderDetails& d) {
    // A bracket's exit the broker names only by its parent and role (B4: Alpaca generates the legs' client ids, and the app
    // may have stopped before the reply gave it their ids). Taken only by a leg of that role the broker hasn't named yet.
    if (!market::is_exit(d.bracket_role) || d.parent_broker_id.isEmpty()) return nullptr;
    for (auto& e : orders_) {
        // A pair with no entry (0024) hangs from its take profit: its stop loss is named by that.
        const bool root = e.request.bracket_role == market::BracketRole::Entry ||
                          (e.request.exits_only && e.request.bracket_role == market::BracketRole::TakeProfit &&
                           d.bracket_role == market::BracketRole::StopLoss);
        if (e.broker != broker_id || !e.app_owned || !root) continue;
        if (e.broker_order_id != d.parent_broker_id && e.perm_ref != d.parent_broker_id) continue;
        for (const auto& ref : brackets_.value(e.request.bracket_id)) {
            auto* x = find(ref);
            if (x && x->request.bracket_role == d.bracket_role && x->broker_order_id.isEmpty() && x->perm_ref.isEmpty() &&
                x->replaces.isEmpty())
                return x;
        }
    }
    return nullptr;
}

TrackedOrder* OrderService::match(const QString& broker_id, const QString& order_ref, const QString& broker_order_id,
                                  const QString& perm_ref, const QString& account, const QString& client_id) {
    if (!order_ref.isEmpty())
        if (auto* o = find(order_ref); o && o->broker == broker_id) return o;
    // The app's own order first: an outside row holding the same reference (a bracket leg published before the app
    // could name it, B4) never takes the app's updates.
    for (int pass = 0; pass < 2 && !perm_ref.isEmpty(); ++pass)
        for (auto& o : orders_)
            if (o.broker == broker_id && o.app_owned == (pass == 0) && o.perm_ref == perm_ref) return &o;
    for (auto& o : orders_) {
        if (o.broker != broker_id) continue;
        // Both sides naming a permanent reference must agree, whoever placed the order: a broker order id alone is
        // only as unique as the client that issued it. So must both sides naming a client: an order placed as client 17
        // keeps its id after the client id changes, and client 18's order with the same id is another order.
        if (!broker_order_id.isEmpty() && o.broker_order_id == broker_order_id && (account.isEmpty() || o.account == account) &&
            (o.perm_ref.isEmpty() || perm_ref.isEmpty() || o.perm_ref == perm_ref) &&
            (o.client_id.isEmpty() || client_id.isEmpty() || o.client_id == client_id))
            return &o;
    }
    return nullptr;
}

int OrderService::unknown_count() const { return int(unknown_refs_.size()); }

void OrderService::changed(const TrackedOrder& o) {
    QByteArray key = order_key(o);
    auto it = order_keys_.find(o.order_ref);
    if (it == order_keys_.end()) {
        order_keys_.insert(o.order_ref, std::move(key));
        bump_epoch();  // a new order (or one read from the journal, changing for the first time)
    } else if (*it != key) {
        *it = std::move(key);
        bump_epoch();
    }
    track_unknown(o);
    // A bracket's leg changed: its exits may be orphans now (B2). Checked once the event loop turns.
    if (!o.request.bracket_id.isEmpty() && !in_orphan_check_) schedule_orphan_check(o.request.bracket_id);
    Q_EMIT order_changed(o.order_ref);
    Q_EMIT orders_changed();
    Q_EMIT unknown_changed(unknown_count());
}

void OrderService::schedule_executions_changed() {
    if (executions_pending_) return;
    executions_pending_ = true;
    QTimer::singleShot(0, this, [this] {
        executions_pending_ = false;
        Q_EMIT executions_changed();
    });
}

void OrderService::set_state(TrackedOrder& o, OrderState s, const QString& message, bool journal) {
    apply(o, s, "local");
    if (!message.isEmpty()) o.message = message;
    o.updated = now();
    if (s != OrderState::Unknown) o.resolved = false;
    // Put back to something live: the app's cancel was refused, or came to nothing. The journal's read has the same rule.
    if (s != OrderState::Unknown && s != OrderState::PendingCancel && !terminal(s)) o.last_op_cancel = false;
    if (journal) journal_local(o, s, message);
    changed(o);
}

void OrderService::journal_local(const TrackedOrder& o, OrderState s, const QString& message, const QString& broker_status) {
    market::OrderUpdate u;
    u.handle = {o.broker, o.order_ref, o.broker_order_id};
    u.state = s;
    u.broker_status = broker_status;
    u.message = message;
    u.account = o.account;
    u.source = "local";
    u.app_owned = o.app_owned;  // an outside order's events are marked as such (raw_json.outside)
    u.time = now();
    journal_.append_update(o.order_ref, u, o.last_op);
}

void OrderService::arm_ack_timer(const QString& ref) {
    auto timer = std::make_shared<QTimer>();
    timer->setSingleShot(true);
    timer->setInterval(ack_timeout_ms_);
    QPointer<OrderService> self(this);
    QObject::connect(timer.get(), &QTimer::timeout, this, [self, ref] {
        if (self) self->ack_timeout(ref);
    });
    ack_timers_.insert(ref, timer);
    timer->start();
}

void OrderService::stop_ack_timer(const QString& ref) {
    if (auto t = ack_timers_.take(ref)) t->stop();
}

void OrderService::ack_timeout(const QString& ref) {
    ack_timers_.remove(ref);
    auto* o = find(ref);
    if (!o) return;
    if (o->state == OrderState::Submitting || o->state == OrderState::PendingReplace || o->state == OrderState::PendingCancel) {
        qWarning().noquote() << "Order" << ref << "not acknowledged within 10 s: Unknown";
        // A cancel TWS never confirmed may have reached it: ask the broker where the order stands now, not at the next check.
        const bool cancel_unconfirmed = o->state == OrderState::PendingCancel;
        // A replacement (a broker that replaces on amend: Alpaca) whose order still waits on it: that order has no timer of its
        // own and would stay PendingReplace, not amendable, until the next reconcile. Ask now where both stand (DEF-04).
        const TrackedOrder* replaced = o->replaces.isEmpty() ? nullptr : find(o->replaces);
        const bool replace_unconfirmed = replaced && replaced->state == OrderState::PendingReplace;
        const QString broker = o->broker;
        // The wait is over; what was asked is not forgotten: an amend that may still land keeps counting (pending_amend).
        o->amend_waiting = false;
        o->pending_cancel = false;
        set_state(*o, OrderState::Unknown,
                  cancel_unconfirmed
                      ? tr("The cancel wasn't confirmed within 10 s. Asking the broker where the order stands; it may still be working.")
                      : replace_unconfirmed
                      ? tr("The replacement wasn't acknowledged within 10 s. Not resent: asking the broker where it and the order it "
                           "replaces stand.")
                      : tr("No acknowledgement from the broker within 10 s. Not resent: check again or resolve it."));
        if (cancel_unconfirmed || replace_unconfirmed) reconcile(broker);
    }
}

OrderState OrderService::settled_state(const TrackedOrder& o) const {
    if (o.pending_cancel) return OrderState::PendingCancel;
    if (o.amend_waiting) return OrderState::PendingReplace;
    return o.before_change;
}

void OrderService::clear_pending_amend(TrackedOrder& o) {
    o.pending_amend.reset();
    o.net_floor = 0;
}

void OrderService::end_pending_amend(TrackedOrder& o, OrderState ended) {
    // Filled at exactly the amend's quantity: the amend had landed, though no details said so.
    if (ended == OrderState::Filled && o.pending_amend && std::abs(std::max(o.filled(), o.status_filled) - o.pending_amend->quantity) < kEps)
        o.request = *o.pending_amend;
    clear_pending_amend(o);
}

void OrderService::restore_pending(TrackedOrder& o, const QString& message) {
    // Only an order that still shows a pending state is put back: one that has since ended, or gone Unknown, is left as
    // it is (the flags above are already cleared).
    if (!pending_state(o.state)) {
        changed(o);
        return;
    }
    const OrderState s = settled_state(o);
    if (s != o.state) set_state(o, s, message, true);
    else changed(o);
    // What is still pending (or submitting) keeps waiting for its acknowledgement, from now: the order must not stay in
    // it without end.
    if (pending_state(s) || s == OrderState::Submitting) arm_ack_timer(o.order_ref);
    else stop_ack_timer(o.order_ref);
}

namespace {

// The details an update carries are the unconfirmed amend's: the broker has changed the order.
bool amend_landed(const TrackedOrder& o, const market::OrderUpdate& u) {
    if (!o.pending_amend || !u.details) return false;
    const auto& a = *o.pending_amend;
    return std::abs(u.details->quantity - a.quantity) < kEps &&
           (!market::has_limit(a.type) || std::abs(u.details->limit_price - a.limit_price) < kEps) &&
           (!market::has_stop(a.type) || std::abs(u.details->stop_price - a.stop_price) < kEps) && !u.details->conditions_unread &&
           market::same_trigger(u.details->trigger, a.trigger);
}

// The broker holds other conditions than the app sent (B9): added or removed in TWS, watching something else, or
// conditions the app can't read. An app amend re-sends the whole order, its conditions with it, so it would undo that
// change. A trigger whose level alone differs is the broker's truth about it, as a limit price is (an app amend that
// didn't land, or one moved in TWS): the app takes the broker's level.
bool conditions_changed(const market::OrderRequest& r, const market::OrderDetails& d) {
    return d.conditions_unread || !market::same_trigger_shape(d.trigger, r.trigger);
}

// An app order whose conditions were changed outside the app: it shows the broker's trigger (none, if the app can't read
// it), and the app keeps its hands off but for a cancel.
void adopt_changed_conditions(TrackedOrder& o, const market::OrderDetails& d) {
    std::optional<market::PriceTrigger> t = d.trigger;
    // The broker names the watched contract by its ref only: the app's names for it carry over while it's the same one.
    if (t && o.request.trigger && t->contract_ref == o.request.trigger->contract_ref) {
        t->instrument = o.request.trigger->instrument;
        t->symbol = o.request.trigger->symbol;
    }
    o.request.trigger = t;
    o.changed_outside = true;
    o.conditions_outside = true;
}

// An app order changed outside the app to another type: it takes the broker's type, prices and quantity (never its symbol
// or side, which the broker can't change), and from now on the app keeps its hands off but for a cancel.
void adopt_changed_type(TrackedOrder& o, const market::OrderDetails& d) {
    o.request.type = d.type;
    o.request.limit_price = market::has_limit(d.type) ? d.limit_price : kNaN;
    o.request.stop_price = market::has_stop(d.type) ? d.stop_price : kNaN;
    if (d.quantity > 0) o.request.quantity = d.quantity;
    o.changed_outside = true;
}

// A finished order as the running app showed it: an amend the broker never confirmed isn't part of it, and what the broker
// described is. An amend changes a quantity, prices or a trigger's level, nothing else. (An order that isn't finished keeps
// what was last sent, until the broker describes it.)
void take_described(market::OrderRequest& r, const JournalOrder& j) {
    // Filled at exactly what was last sent, or for more than was placed: the last amend landed, whoever said so.
    if (j.state == OrderState::Filled && std::abs(j.filled - r.quantity) < kEps) return;
    const bool described = j.described && j.described->type == r.type;
    if (!described && j.filled > j.placed.quantity + kEps) return;
    r.quantity = j.placed.quantity;
    r.limit_price = j.placed.limit_price;
    r.stop_price = j.placed.stop_price;
    if (r.trigger && j.placed.trigger) r.trigger->price = j.placed.trigger->price;
    if (!described) return;
    const auto& d = *j.described;
    if (d.quantity > 0) r.quantity = d.quantity;
    if (std::isfinite(d.limit_price)) r.limit_price = d.limit_price;
    if (std::isfinite(d.stop_price)) r.stop_price = d.stop_price;
    if (r.trigger && d.trigger && market::valid_price(d.trigger->price)) r.trigger->price = d.trigger->price;
}

// What an outside order's details tell: the whole of them, every time they arrive (an order changed in TWS keeps
// its row, so a later update must change the row).
void apply_outside_details(TrackedOrder& o, const market::OrderDetails& d) {
    o.request.instrument.code = d.symbol;
    o.request.side = d.side;
    o.request.quantity = d.quantity;
    o.request.type = d.type;
    o.request.limit_price = d.limit_price;
    o.request.stop_price = d.stop_price;
    o.request.trigger = d.trigger;
    o.request.tif = d.tif;
}

}  // namespace

void OrderService::undo_pending(TrackedOrder& o, const QString& message, Change which, bool certain) {
    // The change the broker names; with none named, the only one pending. With both pending and nothing said, neither is
    // undone: the order keeps waiting (and goes Unknown at the timeout) rather than guess which one failed.
    const bool amend = o.amend_waiting, cancel = o.pending_cancel;
    Change c = which;
    if (c == Change::Unspecified) c = amend && !cancel ? Change::Amend : cancel && !amend ? Change::Cancel : Change::Unspecified;
    o.warning = message;
    if (c == Change::Cancel) {
        o.pending_cancel = false;
    } else if (c == Change::Amend) {
        o.amend_waiting = false;
        // Only a known refusal says the amend failed; any other error on the order stops the wait but the amend may
        // still land, so it stays in the netting (and blocks a second amend) until details match it, a certain refusal
        // arrives, or the order ends: details that don't match aren't proof the amend failed.
        if (certain) clear_pending_amend(o);
        o.replaced_by.clear();
    } else {
        changed(o);
        return;
    }
    // Journaled: otherwise the log ends on the refusal (an error's Rejected) and a restart would load the order as final.
    stop_ack_timer(o.order_ref);
    restore_pending(o, message);
}

void OrderService::on_warning(TrackedOrder& o, const market::OrderUpdate& u) {
    o.warning = u.message;
    if (!u.change_refused) {
        changed(o);
        return;
    }
    // An error on an order the broker already has, or a refused change: the order is as it was. Undo what was pending,
    // and ask the broker what the order is now rather than guess.
    const Change which = u.refused == market::OrderUpdate::Refused::Cancel ? Change::Cancel : Change::Unspecified;
    if (pending_state(o.state)) {
        undo_pending(o, u.message, which, u.refusal_certain);
    } else {
        // Not waiting on a change: an amend that went Unknown and is still unconfirmed is refused by this error (an error
        // names the order, and the change is the only thing that was asked of it); a cancel is just dropped.
        if (which == Change::Cancel) o.pending_cancel = false;
        else if (o.pending_amend && !o.pending_cancel && u.refusal_certain) clear_pending_amend(o);
        changed(o);
    }
    const QString id = o.broker;
    QPointer<OrderService> self(this);
    QTimer::singleShot(0, this, [self, id] {
        if (self) self->reconcile(id);
    });
}

void OrderService::on_update(const QString& broker_id, const market::OrderUpdate& u) {
    TrackedOrder* o = match(broker_id, u.handle.order_ref, u.handle.broker_order_id, u.perm_ref, u.account, u.client_id);
    // The app's exit, by its entry and role, over an outside row the same leg made before it was known as the app's.
    if ((!o || !o->app_owned) && u.app_owned && u.details)
        if (auto* e = match_exit(broker_id, *u.details)) o = e;
    if (!o && u.app_owned && !u.handle.order_ref.isEmpty()) o = restore(broker_id, u.handle.order_ref);
    if (!o) {
        // An order this app doesn't know: from outside the app (TWS, another client), shown read-only.
        TrackedOrder n;
        const QString id = !u.perm_ref.isEmpty() ? u.perm_ref : u.handle.broker_order_id;
        n.order_ref = u.app_owned && !u.handle.order_ref.isEmpty() ? u.handle.order_ref : "ext:" + broker_id + ":" + id;
        n.app_owned = false;
        n.broker = broker_id;
        n.account = u.account;
        n.paper = paper_of(broker_id, u.account);
        apply(n, u.warning_only ? OrderState::Unknown : u.state, u.source);
        n.client_id = u.client_id;
        n.created = n.updated = u.time ? u.time : now();
        n.request.broker = broker_id;
        n.request.account = u.account;
        o = &add_order(n);
    } else if (is_echo(*o, u)) {
        return;  // a repeat of what the order already shows (a reconcile's republish): nothing to journal or apply
    }
    if (!u.handle.broker_order_id.isEmpty()) o->broker_order_id = u.handle.broker_order_id;
    if (!u.perm_ref.isEmpty()) o->perm_ref = u.perm_ref;
    if (!u.client_id.isEmpty()) o->client_id = u.client_id;
    if (!u.broker_status.isEmpty()) o->broker_status = u.broker_status;
    if (o->account.isEmpty()) o->account = u.account;
    if (!o->app_owned && u.details) apply_outside_details(*o, *u.details);
    journal_.append_update(o->order_ref, u, o->last_op);
    if (u.warning_only) {
        on_warning(*o, u);
        return;
    }
    o->status_filled = std::max(o->status_filled, u.filled);
    OrderState cur = o->state;
    OrderState next = u.state;
    const bool from_error = u.source == "error";
    // A late status after a final one is kept in the journal, not applied; nor is an error after the broker's own Rejected
    // (O5). Except that the broker's own evidence outranks a Rejected that only an error report said.
    const bool late_error = cur == OrderState::Rejected && next == cur && from_error && !o->final_from_error;
    if (late_error || (terminal(cur) && next != cur)) {
        if (fold_state(cur, o->final_from_error, next, u.source).state == cur) {
            // The report may still have brought the first fill an error's Rejected gives way to (O6).
            if (apply(*o, next, u.source).settled) {
                o->resolved = false;
                journal_local(*o, o->state, {});
            }
            changed(*o);
            return;
        }
        cur = OrderState::Unknown;  // the error's Rejected gives way: what follows sees an order whose state isn't known
    }
    // An error that ends the order while a change to it is pending is the broker refusing the change.
    if (pending_state(cur) && from_error && next == OrderState::Rejected) {
        undo_pending(*o, u.message, Change::Unspecified, true);  // only an explicit rejection is Rejected
        // Still waiting for the other change (or for either: the error didn't say which): the state didn't move, so nothing
        // was journaled after the error's Rejected, and a restart would load the order as final.
        if (o->state == cur) journal_local(*o, cur, {});
        return;
    }
    // An error alone doesn't end an order the broker has acknowledged (it has a permanent reference): the order's own
    // status will say. Unknown until it does; the app asks, and never resends.
    if (from_error && next == OrderState::Rejected && o->app_owned && !o->perm_ref.isEmpty()) {
        o->amend_waiting = false;
        o->pending_cancel = false;
        stop_ack_timer(o->order_ref);
        o->warning = u.message;
        set_state(*o, OrderState::Unknown, tr("The broker reported an error on an order it had accepted (%1). Not treated as rejected: "
                                                "checking it with the broker.").arg(u.message));
        const QString id = broker_id;
        QPointer<OrderService> self(this);
        QTimer::singleShot(0, this, [self, id] {
            if (self) self->reconcile(id);
        });
        return;
    }
    // O6: an error's Rejected never ends an order that has fills. apply() has the same rule; it is asked here because what
    // follows goes by `next`.
    bool by_fills = false;
    if (from_error && next == OrderState::Rejected)
        if (const auto s = fill_state(o->filled(), o->largest_quantity())) {
            next = *s;
            by_fills = true;
        }
    const bool live_next = next == OrderState::Working || next == OrderState::PartiallyFilled || next == OrderState::Submitting;
    if (cur == OrderState::PendingReplace && o->pending_amend) {
        if (live_next) {
            // Only an update that carries the order's details, and whose details are the amend's, acknowledges it: a status
            // alone (or an openOrder from before the modify) says nothing about whether the change landed.
            if (!amend_landed(*o, u)) {
                changed(*o);
                return;
            }
            o->request = *o->pending_amend;
            clear_pending_amend(*o);
            o->amend_waiting = false;
            if (next == OrderState::Submitting) next = OrderState::Working;
        } else if (terminal(next)) {
            end_pending_amend(*o, next);
        }
    }
    if (cur == OrderState::PendingCancel && live_next) {
        // A status from before the cancel took effect. An amend's acknowledgement in it is still taken.
        if (o->pending_amend && amend_landed(*o, u)) {
            o->request = *o->pending_amend;
            clear_pending_amend(*o);
            o->amend_waiting = false;
        }
        changed(*o);
        return;
    }
    if (cur != OrderState::PendingReplace) {
        // No change is waiting for its acknowledgement (or the wait ended: the order went Unknown, or the app restarted
        // and the journal only knows what was sent). What the broker reports about the order is the truth about it, except
        // that details which aren't an unconfirmed amend's are not proof that the amend failed: it stays pending (and in
        // the netting, as the larger quantity) until the details match it, the order ends, or an error refuses it.
        if (terminal(next)) {
            end_pending_amend(*o, next);
        } else if (o->app_owned && u.details && live_next && u.details->quantity > 0 && u.details->type != o->request.type) {
            // The broker reports another type than the app sent: the order was changed outside the app (an app amend
            // never changes the type). Show the broker's order and stop amending it; a pending amend can't land now.
            adopt_changed_type(*o, *u.details);
            o->message = tr("Changed outside the app to %1: the app no longer modifies it, but can cancel it.")
                             .arg(market::order_type_code(u.details->type));
        } else if (o->app_owned && u.details && live_next && u.details->quantity > 0 && u.details->type == o->request.type) {
            if (conditions_changed(o->request, *u.details) && !amend_landed(*o, u)) {
                // B9: the broker holds other conditions than the app sent (changed in TWS, or added there). The app would
                // undo them with its next amend, so it no longer amends the order; it shows the broker's, each time. A
                // pending amend stays in the netting, as with a changed type.
                if (!o->conditions_outside)
                    o->message = tr("Its conditions were changed outside the app: the app no longer modifies it, but can cancel it.");
                adopt_changed_conditions(*o, *u.details);
            }
            if (amend_landed(*o, u)) {
                o->request = *o->pending_amend;
                clear_pending_amend(*o);
            } else {
                o->request.quantity = u.details->quantity;  // what is shown; the netting still counts the amend
                if (std::isfinite(u.details->limit_price)) o->request.limit_price = u.details->limit_price;
                if (std::isfinite(u.details->stop_price)) o->request.stop_price = u.details->stop_price;
                // B9: the same shape (taken above when it wasn't), so only the level can differ.
                if (o->request.trigger && u.details->trigger && market::valid_price(u.details->trigger->price))
                    o->request.trigger->price = u.details->trigger->price;
            }
        }
    }
    // The link is set when the replacement is sent; a replaced event that names no ref (the stream's) keeps it (review M3).
    if (next == OrderState::Replaced && u.replaced_by && !u.replaced_by->order_ref.isEmpty()) {
        o->replaced_by = u.replaced_by->order_ref;
        if (auto* n = find(u.replaced_by->order_ref)) n->replaces = o->order_ref;
    }
    if (next == OrderState::Submitting && o->dispatched) next = cur == OrderState::Unknown ? OrderState::Working : cur;
    // A replacement the broker never took leaves the order it was to replace as it was: the change is undone (plan A3;
    // review B3). In replace mode (Alpaca) the old order is PendingReplace with no pending_amend, so the test is the state.
    if (next == OrderState::Rejected && !o->replaces.isEmpty()) {
        if (auto* old = find(o->replaces); old && old->state == OrderState::PendingReplace) undo_pending(*old, u.message, Change::Amend, true);
    }
    o->message = u.message.isEmpty() ? o->message : u.message;
    apply(*o, next, u.source);
    if (by_fills) journal_local(*o, o->state, {});  // the error's own row says Rejected
    if (next == OrderState::PendingCancel) o->pending_cancel = true;
    else if (next == OrderState::PendingReplace) o->amend_waiting = true;
    else o->pending_cancel = o->amend_waiting = false;
    o->updated = u.time ? u.time : now();
    if (next != OrderState::Unknown) o->resolved = false;
    // Working after the app's cancel stopped waiting (it timed out, or the app restarted): that cancel came to nothing. Written
    // as the app's own word, since a report from before the cancel took effect looks the same in the journal.
    if (o->last_op_cancel && (o->state == OrderState::Working || o->state == OrderState::PartiallyFilled)) {
        o->last_op_cancel = false;
        journal_local(*o, o->state, {});
    }
    // An error that leaves the order Unknown (not an explicit rejection), or that its fills contradict: ask the broker what
    // it is.
    if (from_error && (next == OrderState::Unknown || by_fills)) {
        const QString id = broker_id;
        QPointer<OrderService> self(this);
        QTimer::singleShot(0, this, [self, id] {
            if (self) self->reconcile(id);
        });
    }
    // The wait for an acknowledgement ends when the update resolves what was pending: not for a status that leaves the
    // order submitting or pending (those returned above, or keep it waiting).
    if (next != OrderState::Submitting && next != OrderState::PendingReplace && next != OrderState::PendingCancel)
        stop_ack_timer(o->order_ref);
    changed(*o);
}

void OrderService::on_execution(const QString& broker_id, const market::Execution& x) {
    if (x.exec_id.isEmpty()) return;
    TrackedOrder* o = match(broker_id, x.order_ref, x.broker_order_id, x.perm_ref, x.account, x.client_id);
    if (!o) o = restore(broker_id, x.order_ref);
    if (!o) {
        TrackedOrder n;
        const QString id = !x.perm_ref.isEmpty() ? x.perm_ref : x.broker_order_id;
        n.order_ref = "ext:" + broker_id + ":" + (id.isEmpty() ? x.exec_id : id);
        n.app_owned = false;
        n.broker = broker_id;
        n.account = x.account;
        n.paper = paper_of(broker_id, x.account);
        n.broker_order_id = x.broker_order_id;
        n.perm_ref = x.perm_ref;
        n.client_id = x.client_id;
        n.request.instrument.code = x.symbol;
        n.request.side = x.side;
        n.request.broker = broker_id;
        n.request.account = x.account;
        apply(n, OrderState::Filled, "execution");
        n.created = n.updated = x.time;
        o = &add_order(n);
    } else if (o->corrected.count(x.exec_id)) {
        // A correction replaced this one. IB's client forgets that with the connection, and sends the original again before its
        // correction (or with a late commission): counting both could take a working order for a filled one, for good.
        return;
    } else if (x.corrects.isEmpty()) {
        // An execution the order already holds, unchanged (a reconcile reads them all again): nothing to journal or apply.
        // A commission arriving for it later is a change.
        if (auto it = o->executions.find(x.exec_id); it != o->executions.end()) {
            const auto& held = it->second;
            const bool same_commission = !x.commission || (held.commission && std::abs(*held.commission - *x.commission) < kEps);
            if (std::abs(held.qty - x.qty) < kEps && std::abs(held.price - x.price) < kEps && same_commission) return;
        }
    }
    // A fill the order already holds under another id is the same fill (plan A3; review B1). The stream's execution id and the
    // FILL activity's id are not known to match, and a restart forgets the router's watermark, so the total decides: an
    // execution whose cumulative quantity the held total already covers adds nothing.
    if (x.corrects.isEmpty() && x.cum_qty > 0 && o->executions.count(x.exec_id) == 0) {
        double held = 0;
        for (const auto& [id, held_x] : o->executions) held += held_x.qty;
        if (x.cum_qty <= held + kEps) return;
    }
    if (!x.corrects.isEmpty()) {
        o->executions.erase(x.corrects);
        o->corrected.insert(x.corrects);
    }
    // A new live fill (not a replay, a repeat or a correction) records its underlying's price with it, if it is an option
    // (0016, C1). The mark goes into the journal row only; nothing here reads it.
    const bool live_new = x.corrects.isEmpty() && x.received != 0 && o->executions.count(x.exec_id) == 0;
    market::Execution e = x;
    if (auto it = o->executions.find(x.exec_id); it != o->executions.end() && !e.commission) e.commission = it->second.commission;
    o->executions[x.exec_id] = e;
    if (!o->app_owned) o->request.quantity = std::max({o->request.quantity, x.cum_qty, o->filled()});
    if (o->client_id.isEmpty()) o->client_id = x.client_id;
    journal_.append_execution(o->order_ref, e, o->last_op, live_new ? underlying_mark_for(*o, x) : std::nullopt);
    // Fill evidence moves an order forward (never back from a final state; a Rejected that only an error said gives way).
    const OrderState before = o->state;
    const bool moved = apply_fills(*o).moved;
    if (moved || !(terminal(before) || pending_state(before))) {
        o->resolved = false;
        if (terminal(o->state)) end_pending_amend(*o, o->state);
    }
    // The state the fills moved the order to is journaled: the replay folds state events, and an order filled by its
    // executions alone (the Filled status lost with the connection) must reload as filled, not as it was before.
    if (moved) journal_local(*o, o->state, {});
    o->updated = std::max(o->updated, x.time);
    changed(*o);
    schedule_executions_changed();
}

std::optional<UnderlyingMark> OrderService::underlying_mark_for(const TrackedOrder& o, const market::Execution& x) const {
    try {
        if (!market::symbology::looks_like_occ(x.symbol) || !market::symbology::parse_occ(x.symbol)) return std::nullopt;
        // An app order's contract names its underlying (from the chain), if this store knows the contract (a restored
        // order whose code this store didn't resolve keeps its id 0, and its underlying id is another store's). Any other
        // order's underlying is asked of the master.
        const Instrument& in = o.request.instrument;
        InstrumentId underlying = in.is_option() && in.id != 0 && in.code == x.symbol ? in.underlying : 0;
        if (!underlying && env_.underlying_of) underlying = env_.underlying_of(x.symbol);
        if (!underlying) return std::nullopt;
        const auto s = hub_.last(hub::SnapshotTopic{underlying});
        if (!s) return std::nullopt;
        const auto f = hub_.last(hub::FeedStatusTopic{underlying});
        return underlying_mark(*s, f && f->state == "delayed", x.received);
    } catch (...) {
        return std::nullopt;
    }
}

void OrderService::reconcile(const QString& broker_id) {
    for (const auto& b : brokers_) {
        if (!broker_id.isEmpty() && b->id != broker_id) continue;
        const QString id = b->id;
        watch_open_orders(*b);
        QPointer<OrderService> self(this);
        const quint64 asked = ++reconcile_seq_;
        b->router->reconcile([self, id, asked](market::ReconcileResult r) {
            if (!self) return;
            // One queued turn later: the router's reports reach the service through the hub, one more queued step than this
            // answer. Every report the router published before it answered is applied first, so an exit TWS listed isn't
            // taken for one it never had (the bracket's orphan check reads the reconcile's count; found in B9's tests).
            QMetaObject::invokeMethod(self, [self, id, asked, r] {
                if (self) self->reconciled(id, asked, r);
            }, Qt::QueuedConnection);
        });
    }
}

void OrderService::reconciled(const QString& id, quint64 asked, const market::ReconcileResult& r) {
    auto* br = broker(id);
    if (!br) return;
    br->last_reconcile = now();
    if (r.ok) br->reconciled_ok_seq = std::max(br->reconciled_ok_seq, asked);
    for (auto& o : orders_)
        if (o.broker == id && o.state == OrderState::Unknown) {
            o.checked = r.sources;
            if (!r.ok && !r.message.isEmpty()) o.message = r.message;
            changed(o);
        }
    qInfo().noquote() << "Orders reconciled with" << id << (r.ok ? "" : "(incomplete: " + r.message + ")") << r.sources.join(", ");
    // Every bracket of this broker is checked again: a check lost to a restart (the journal already said the entry ended;
    // the broker's report is an echo) or a cancel that failed is made here (B2).
    for (auto it = brackets_.cbegin(); it != brackets_.cend(); ++it)
        if (const auto* e = order(it.value().value(0)); e && e->broker == id) schedule_orphan_check(it.key());
}

void OrderService::watch_open_orders(Broker& b) const {
    // The app's orders not ended on this broker. Not those still being sent: their answer, or their own lookup, decides
    // them, and a lookup now could find nothing only because the send hasn't reached the broker yet.
    QVector<market::IOrderRouter::WatchedOrder> list;
    for (const auto& o : orders_) {
        if (o.broker != b.id || !o.app_owned || !still_open(o) || o.state == OrderState::Submitting) continue;
        const bool exit = market::is_exit(o.request.bracket_role);
        market::IOrderRouter::WatchedOrder w{o.order_ref, o.account, o.state == OrderState::Unknown, exit ? o.broker_order_id : QString(),
                                             o.request.bracket_role, exit ? o.request.parent_ref : QString(), o.request.exits_only, {}};
        if (o.request.exits_only && o.request.bracket_role == market::BracketRole::StopLoss)
            if (const auto* tp = bracket_leg(o.request.bracket_id, market::BracketRole::TakeProfit)) w.take_profit_ref = tp->order_ref;
        list.push_back(w);
    }
    b.router->watch_orders(list);
}

Millis OrderService::last_reconcile(const QString& broker_id) const {
    auto* b = broker(broker_id);
    return b ? b->last_reconcile : 0;
}

void OrderService::mark_resolved(const QString& order_ref) {
    auto* o = find(order_ref);
    // Only the app's own orders: the journal reads back no event for an order placed outside the app (DEF-09).
    if (!o || !o->app_owned || o->state != OrderState::Unknown) return;
    o->resolved = true;
    o->message = tr("Marked resolved by you");
    journal_local(*o, OrderState::Unknown, o->message, "resolved");
    changed(*o);
}

bool OrderService::show_earlier() {
    const bool whole = load_journal(false);
    Q_EMIT orders_changed();
    return whole;
}

market::OrderRequest OrderService::current_request(market::OrderRequest r) const {
    if (!env_.current_instrument) return r;
    // Matched by code and kind: the stored id belongs to the store that wrote the journal, not necessarily this one.
    const auto now_in = env_.current_instrument(r.instrument);
    if (now_in && now_in->kind == r.instrument.kind && now_in->code.compare(r.instrument.code, Qt::CaseInsensitive) == 0)
        r.instrument = *now_in;
    else
        r.instrument.id = 0;  // not known here: no quote, no live price check, no amend
    // The watched stock too (B10 reads its quote to check a moved level): by its symbol; not known here, no id, so a moved
    // level is refused for want of live data rather than checked against another instrument's price.
    if (r.trigger) {
        Instrument u;
        u.id = r.trigger->instrument;
        u.code = r.trigger->symbol;
        const auto now_u = u.code.isEmpty() ? std::nullopt : env_.current_instrument(u);
        r.trigger->instrument = now_u && !now_u->is_option() && now_u->code.compare(u.code, Qt::CaseInsensitive) == 0 ? now_u->id : 0;
    }
    return r;
}

bool OrderService::load_journal(bool startup) {
    // At startup this year's orders and the unfinished ones are read, all of them (decision A of the cleanup plan; the
    // portfolio's transactions are this year's executions, RUNTIME_MODEL.md D2). The Orders panel shows today's finished
    // orders unless "Show earlier orders" is on; show_earlier reads the earlier years too (DEF-03).
    const Millis since = startup ? start_of_year(now()) : 0;
    QSet<QString> in_memory;
    for (const auto& o : orders_) in_memory.insert(o.order_ref);
    bool failed = false;
    const auto read = journal_.load(since, &failed);
    if (failed && !startup) {
        // Whether trading is on is the start read's to say (it reads every order that may be open). Nothing is added: an order whose events weren't
        // read would show as one that may still be working.
        qWarning().noquote() << "Orders: the earlier orders can't be read from the order journal";
        return false;
    }
    if (failed) journal_not_read();
    for (const auto& j : read) {
        if (in_memory.contains(j.order_ref)) continue;
        const TrackedOrder& added = add_order(from_journal(j));
        order_keys_.insert(added.order_ref, order_key(added));  // as read: its first echo from the broker is no change
    }
    schedule_executions_changed();  // the portfolio's transactions include what was read
    return !failed;
}

void OrderService::journal_not_read() {
    if (std::exchange(journal_unread_, true)) return;
    qCritical().noquote() << "Orders: the order journal can't be read to its end - placing and changing orders is off (orders it could read can be cancelled)";
    // Queued: a broker's report may be half applied here. The forms check again what they may send.
    QMetaObject::invokeMethod(this, [this] { Q_EMIT accounts_changed(); }, Qt::QueuedConnection);
}

TrackedOrder* OrderService::restore(const QString& broker_id, const QString& order_ref) {
    // An app order the broker reports that isn't in memory: one finished before the days a restart reads (IB's completed
    // orders go back further). Read back from the journal, it is the app's own order with its executions, not one "from
    // outside the app" (DEF-08). Once per order: if the journal doesn't have it, the outside order made from the report
    // carries the ref from then on.
    if (order_ref.isEmpty() || order_ref.startsWith("ext:") || find(order_ref)) return nullptr;
    bool failed = false;
    const auto found = journal_.load_order(order_ref, &failed);
    if (failed) journal_not_read();
    if (!found || found->broker != broker_id) return nullptr;
    TrackedOrder& added = add_order(from_journal(*found));
    qInfo().noquote() << "Order" << order_ref << "read back from the journal: the broker reported it";
    changed(added);
    schedule_executions_changed();
    return &added;
}

TrackedOrder OrderService::from_journal(const JournalOrder& j) const {
    TrackedOrder o;
    o.order_ref = j.order_ref;
    o.broker = j.broker;
    o.account = j.account;
    o.paper = j.paper;
    o.request = current_request(j.request);
    o.broker_order_id = j.broker_order_id;
    o.perm_ref = j.perm_ref;
    o.client_id = j.client_id;
    o.last_op = j.last_op_id;
    o.last_op_cancel = j.last_op_kind == "cancel" && !j.cancel_undone;
    o.broker_status = j.broker_status;
    o.message = j.message;
    o.replaces = j.replaces_ref;
    o.created = j.created_at;
    o.updated = j.updated_at;
    o.dispatched = j.last_op_dispatched;
    o.status_filled = o.status_restored = j.status_filled;
    for (const auto& x : j.executions) o.executions[x.exec_id] = x;
    o.corrected.insert(j.corrected.begin(), j.corrected.end());
    // The broker last described it as another type: it was changed outside the app before the restart.
    if (j.reported && j.reported->type != o.request.type) adopt_changed_type(o, *j.reported);
    else if (j.reported && o.app_owned && conditions_changed(o.request, *j.reported)) adopt_changed_conditions(o, *j.reported);
    apply_restore(o, j);
    if (terminal(o.state)) {
        if (!o.changed_outside || o.conditions_outside) take_described(o.request, j);
    } else {
        o.resolved = j.state == OrderState::Unknown && j.resolved;
        o.maybe_sent = !j.last_op_dispatched;
        if (o.message.isEmpty() || !o.resolved)
            o.message = o.maybe_sent ? tr("Recorded, but the app stopped before the broker confirmed it was sent. Not resent.")
                                     : tr("Sent before the app stopped; waiting for the broker to confirm its state.");
        // The last amend may or may not have reached the broker: the larger of what was placed and what was asked
        // counts in the netting until the broker's details say (the order shows the amend, as it was last sent).
        if (j.last_op_kind == "amend") o.pending_amend = o.request;
        // So does a larger quantity the broker last described (raised outside the app).
        const double most = std::max(j.max_quantity, j.reported ? j.reported->quantity : 0.0);
        if (most > o.request.quantity) o.net_floor = most;
    }
    return o;
}

}  // namespace swa::orders

namespace swa::orders {

QVector<market::Execution> OrderService::executions_of(const QString& broker_id) const {
    QVector<market::Execution> out;
    for (const auto& o : orders_)
        if (o.broker == broker_id)
            for (const auto& [id, x] : o.executions) out.push_back(x);
    return out;
}

}  // namespace swa::orders
