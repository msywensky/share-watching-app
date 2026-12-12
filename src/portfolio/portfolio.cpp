// SPDX-License-Identifier: Apache-2.0
#include "portfolio/portfolio.hpp"

#include <QDateTime>
#include <QObject>

#include <algorithm>
#include <cmath>

#include "market/market.hpp"

namespace swa::portfolio {

QString no_broker_text(const QStringList& hints) {
    QString text = QObject::tr("Connect a broker to see positions, balances and P&L.");
    for (const auto& h : hints)
        if (!h.isEmpty()) text += "\n" + h;
    return text;
}

namespace {

bool usable(double v) { return std::isfinite(v) && v > 0; }

}  // namespace

std::optional<LiveMark> mark_from(const MarkInputs& in, Millis now, int freshness_ms) {
    if (in.delayed) return std::nullopt;
    const bool quote_fresh = in.quote_stream && in.quote_time > 0 && now - in.quote_time <= freshness_ms;
    if (quote_fresh && usable(in.bid) && usable(in.ask) && in.ask >= in.bid) return LiveMark{(in.bid + in.ask) / 2, "mid", in.quote_time};
    const bool last_fresh = in.last_stream && in.last_time > 0 && now - in.last_time <= freshness_ms;
    if (last_fresh && usable(in.last)) return LiveMark{in.last, "last", in.last_time};
    return std::nullopt;
}

// ================================================================ rows
std::optional<double> PositionRow::last() const {
    if (live()) return mark->price;
    return pos.market_price;
}

std::optional<double> PositionRow::market_value() const {
    if (live()) return pos.qty * mark->price * pos.multiplier;
    return pos.market_value;
}

std::optional<double> PositionRow::unrealised() const {
    if (live()) return (mark->price - pos.avg_cost) * pos.qty * pos.multiplier;
    return pos.unrealised;
}

double PositionRow::cost() const { return std::abs(pos.avg_cost * pos.qty * pos.multiplier); }

std::optional<double> PositionRow::unrealised_pct() const {
    const auto u = unrealised();
    const double c = cost();
    if (!u || c <= 0) return std::nullopt;
    return *u / c * 100.0;
}

// ================================================================ service
BrokerPortfolioService::BrokerPortfolioService(hub::DataHub& hub, market::InstrumentMaster& master, QObject* parent)
    : QObject(parent), hub_(hub), master_(master), now_([] { return QDateTime::currentMSecsSinceEpoch(); }) {
    setProperty("swaLiveUser", "Portfolio");  // how the Live symbols panel names this demand
    tick_.setInterval(1000);
    connect(&tick_, &QTimer::timeout, this, [this] { refresh_marks(); });
}

BrokerPortfolioService::~BrokerPortfolioService() {
    feeds_.clear();
    for (auto& b : brokers_)
        if (b->account) b->account->stop();
}

BrokerPortfolioService::Broker* BrokerPortfolioService::broker(const QString& id) {
    for (auto& b : brokers_)
        if (b->id == id) return b.get();
    return nullptr;
}

void BrokerPortfolioService::add_account(market::IBrokerAccount* account) {
    if (!account || broker(account->broker_id())) return;
    auto b = std::make_shared<Broker>();
    b->account = account;
    b->id = account->broker_id();
    const QString id = b->id;
    brokers_.push_back(b);
    b->status_sub = hub_.subscribe(hub::BrokerStatusTopic{id}, this, [this, id](const hub::BrokerStatus& s) { on_status(id, s); });
    b->positions_sub = hub_.subscribe(market::PositionsTopic{id}, this,
                                      [this, id](const market::PositionList& p) { on_positions(id, p.positions); });
    b->executions_sub = hub_.subscribe(market::ExecutionsTopic{id}, this, [this, id](const market::Execution& e) {
        auto* br = broker(id);
        if (!br || e.exec_id.isEmpty()) return;
        if (!e.corrects.isEmpty()) br->executions.remove(e.corrects);  // a broker's correction replaces the original
        br->executions.insert(e.exec_id, e);  // the same exec id again (e.g. with its commission) replaces it
        Q_EMIT executions_changed();
    }, hub::Throttle::ordered());
    account->start();
}

bool BrokerPortfolioService::connected() const {
    for (const auto& b : brokers_)
        if (b->status.state == "connected" && !b->status.accounts.isEmpty()) return true;
    return false;
}

QVector<AccountInfo> BrokerPortfolioService::accounts() const {
    QVector<AccountInfo> out;
    for (const auto& b : brokers_) {
        if (b->status.state != "connected") continue;
        for (const auto& a : b->status.accounts) out.push_back({b->id, a.account, a.paper});
    }
    return out;
}

void BrokerPortfolioService::on_status(const QString& id, const hub::BrokerStatus& s) {
    auto* b = broker(id);
    if (!b) return;
    QStringList before, after;
    for (const auto& a : b->status.accounts) before << a.account + QString::number(int(a.paper));
    const bool was = b->status.state == "connected";
    b->status = s;
    for (const auto& a : s.accounts) after << a.account + QString::number(int(a.paper));
    // One summary subscription per account (AccountSummaryTopic is keyed by broker and account).
    for (const auto& a : s.accounts) {
        if (b->summary_subs.count(a.account)) continue;
        const QString acct = a.account;
        b->summary_subs.emplace(acct, hub_.subscribe(market::AccountSummaryTopic{id, acct}, this, [this, id, acct](const market::AccountSummary& sum) {
            if (auto* br = broker(id)) {
                br->summaries.insert(acct, sum);
                Q_EMIT summary_changed();
            }
        }));
    }
    if (before != after || was != (s.state == "connected")) {
        if (!selected_.isEmpty()) {
            bool still = false;
            for (const auto& a : accounts()) still = still || a.key() == selected_;
            if (!still) selected_.clear();
        }
        Q_EMIT accounts_changed();
        Q_EMIT summary_changed();
    }
}

void BrokerPortfolioService::on_positions(const QString& id, const QVector<market::Position>& p) {
    auto* b = broker(id);
    if (!b) return;
    b->positions = p;
    rebuild_rows();
}

std::optional<Instrument> BrokerPortfolioService::resolve(const market::Position& p) {
    if (!p.kind) return std::nullopt;  // other kinds: the broker's values only
    if (auto it = resolved_.constFind(p.symbol); it != resolved_.cend()) return *it;
    std::optional<Instrument> in = master_.resolve(p.symbol);
    if (!in && *p.kind != InstrumentKind::Option) {  // a stock the symbol list doesn't have yet
        Instrument s;
        s.code = p.symbol;
        s.kind = InstrumentKind::Stock;
        s.currency = p.currency;
        if (const InstrumentId id = master_.ensure(s)) in = master_.by_id(id);
    }
    resolved_.insert(p.symbol, in);
    return in;
}

void BrokerPortfolioService::rebuild_rows() {
    // Carry each row's live mark over to the new list (same broker, account and symbol).
    QHash<QString, std::pair<std::optional<LiveMark>, bool>> marks;
    for (const auto& r : rows_) marks.insert(r.broker + '\x1f' + r.pos.account + '\x1f' + r.pos.symbol, {r.mark, r.delayed});
    std::vector<PositionRow> next;
    for (const auto& b : brokers_)
        for (const auto& p : b->positions) {
            PositionRow r;
            r.broker = b->id;
            r.pos = p;
            r.instrument = resolve(p);
            const auto m = marks.value(r.broker + '\x1f' + p.account + '\x1f' + p.symbol);
            r.mark = m.first;
            r.delayed = m.second;
            next.push_back(std::move(r));
        }
    std::stable_sort(next.begin(), next.end(), [](const PositionRow& a, const PositionRow& b) {
        if (a.broker != b.broker) return a.broker < b.broker;
        if (a.pos.account != b.pos.account) return a.pos.account < b.pos.account;
        return a.pos.symbol < b.pos.symbol;
    });
    rows_ = std::move(next);
    update_feeds();
    Q_EMIT positions_changed();
    Q_EMIT summary_changed();
}

bool BrokerPortfolioService::in_view(const PositionRow& r) const {
    return selected_.isEmpty() || r.broker + "/" + r.pos.account == selected_;
}

void BrokerPortfolioService::set_selected(const QString& key) {
    if (key == selected_) return;
    selected_ = key;
    if (!key.isEmpty()) {
        const QString id = key.section('/', 0, 0), account = key.section('/', 1);
        if (auto* b = broker(id); b && b->account) b->account->set_detail_account(account);
    }
    Q_EMIT positions_changed();
    Q_EMIT summary_changed();
    Q_EMIT executions_changed();
}

std::optional<market::AccountSummary> BrokerPortfolioService::account_summary(const QString& id, const QString& account) const {
    for (const auto& b : brokers_)
        if (b->id == id) {
            const auto it = b->summaries.constFind(account);
            if (it != b->summaries.cend()) return *it;
        }
    return std::nullopt;
}

SummaryView BrokerPortfolioService::summary() const {
    SummaryView v;
    QVector<market::AccountSummary> in;
    for (const auto& a : accounts())
        if (selected_.isEmpty() || a.key() == selected_)
            if (auto s = account_summary(a.broker, a.account)) in.push_back(*s);
    if (in.isEmpty()) return v;
    QSet<QString> currencies;
    for (const auto& s : in)
        if (!s.currency.isEmpty()) currencies.insert(s.currency);
    if (currencies.size() > 1) {
        v.mixed_currencies = true;  // never a sum across currencies (no FX)
        return v;
    }
    v.currency = currencies.isEmpty() ? QString() : *currencies.begin();
    using F = std::optional<double> market::AccountSummary::*;
    using G = std::optional<double> SummaryView::*;
    const std::pair<F, G> fields[] = {
        {&market::AccountSummary::net_liquidation, &SummaryView::net_liquidation},
        {&market::AccountSummary::cash, &SummaryView::cash},
        {&market::AccountSummary::buying_power, &SummaryView::buying_power},
        {&market::AccountSummary::maintenance_margin, &SummaryView::maintenance_margin},
        {&market::AccountSummary::day_pnl, &SummaryView::day_pnl},
        {&market::AccountSummary::unrealised, &SummaryView::unrealised},
        {&market::AccountSummary::realised, &SummaryView::realised},
    };
    for (const auto& [from, to] : fields) {
        // A total only when every account reports the value: a partial sum would look complete.
        double sum = 0;
        bool all = true;
        for (const auto& s : in) {
            if (!(s.*from)) {
                all = false;
                break;
            }
            sum += *(s.*from);
        }
        if (all) v.*to = sum;
    }
    return v;
}

std::optional<double> BrokerPortfolioService::pct_of_net_liq(const PositionRow& r) const {
    const auto mv = r.market_value();
    if (!mv) return std::nullopt;
    // Of the view's net liquidation: the account's own, or the All total when it is in one currency.
    std::optional<double> nl;
    QString currency;
    if (selected_.isEmpty()) {
        const SummaryView v = summary();
        if (v.mixed_currencies) return std::nullopt;
        nl = v.net_liquidation;
        currency = v.currency;
    } else if (auto s = account_summary(r.broker, r.pos.account)) {
        nl = s->net_liquidation;
        currency = s->currency;
    }
    if (!nl || *nl == 0) return std::nullopt;
    if (!currency.isEmpty() && !r.pos.currency.isEmpty() && currency != r.pos.currency) return std::nullopt;  // no cross-currency ratios
    return *mv / *nl * 100.0;
}

QVector<market::Execution> BrokerPortfolioService::executions() const {
    QVector<market::Execution> out;
    for (const auto& b : brokers_)
        for (const auto& e : b->executions)
            if (selected_.isEmpty() || b->id + "/" + e.account == selected_) out.push_back(e);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.time != b.time ? a.time > b.time : a.exec_id > b.exec_id; });
    return out;
}

// ================================================================ live marks
void BrokerPortfolioService::set_live(bool on) {
    if (on == live_) return;
    live_ = on;
    if (on) {
        tick_.start();
    } else {
        tick_.stop();
        for (int i = 0; i < int(rows_.size()); ++i)
            if (rows_[size_t(i)].mark) {
                rows_[size_t(i)].mark.reset();
                Q_EMIT row_changed(i);
            }
    }
    update_feeds();
}

void BrokerPortfolioService::update_feeds() {
    QSet<InstrumentId> want;
    if (live_)
        for (const auto& r : rows_)
            if (r.instrument && r.instrument->valid()) want.insert(r.instrument->id);
    for (auto it = feeds_.begin(); it != feeds_.end();) {
        if (want.contains(it->first)) ++it;
        else it = feeds_.erase(it);  // releases the demand
    }
    for (const InstrumentId id : want) {
        if (feeds_.count(id)) continue;
        const bool option = std::any_of(rows_.begin(), rows_.end(), [id](const PositionRow& r) {
            return r.instrument && r.instrument->id == id && r.instrument->is_option();
        });
        Feed& f = feeds_[id];
        // The demand subscription is also where the values come from: Portfolio priority (the lowest), with quotes.
        if (option) {
            f.demand = hub_.subscribe(hub::OptionTickTopic{id}, this, [this, id](const hub::OptionTick& t) {
                auto it = feeds_.find(id);
                if (it == feeds_.end()) return;
                auto& in = it->second.in;
                if (t.bid.valid() && t.ask.valid()) {
                    in.bid = t.bid.value;
                    in.ask = t.ask.value;
                    in.quote_time = std::max(t.bid.time, t.ask.time);
                    in.quote_stream = t.bid.origin == hub::FieldOrigin::Stream && t.ask.origin == hub::FieldOrigin::Stream;
                }
                if (t.last.valid()) {
                    in.last = t.last.value;
                    in.last_time = t.last.time;
                    in.last_stream = t.last.origin == hub::FieldOrigin::Stream;
                }
                on_inputs(id);
            }, hub::Throttle::latest(250), hub::PortfolioDemand, hub::QuotesChannel | hub::TradesChannel);
        } else {
            f.demand = hub_.subscribe(hub::SnapshotTopic{id}, this, [this, id](const hub::QuoteSnapshot& q) {
                auto it = feeds_.find(id);
                if (it == feeds_.end()) return;
                auto& in = it->second.in;
                in.bid = q.bid;
                in.ask = q.ask;
                in.quote_time = q.quote_time;
                in.quote_stream = q.quote_origin == hub::FieldOrigin::Stream;
                in.last = q.last;
                in.last_time = q.time;
                in.last_stream = q.last_origin == hub::FieldOrigin::Stream;
                on_inputs(id);
            }, hub::Throttle::latest(250), hub::PortfolioDemand);
            const auto row = std::find_if(rows_.begin(), rows_.end(), [id](const PositionRow& r) {
                return r.instrument && r.instrument->id == id;
            });
            if (quotes_ && row != rows_.end()) f.hold = quotes_->hold(*row->instrument);
        }
        f.feed_status = hub_.subscribe(hub::FeedStatusTopic{id}, this, [this, id](const hub::FeedStatus& s) {
            auto it = feeds_.find(id);
            if (it == feeds_.end()) return;
            it->second.in.delayed = s.state == "delayed";
            on_inputs(id);
        });
    }
}

void BrokerPortfolioService::on_inputs(InstrumentId id) {
    const auto f = feeds_.find(id);
    if (f == feeds_.end() || !live_) return;
    const MarkInputs& in = f->second.in;
    const auto mark = mark_from(in, now_(), freshness_ms_);
    for (int i = 0; i < int(rows_.size()); ++i) {
        auto& r = rows_[size_t(i)];
        if (!r.instrument || r.instrument->id != id) continue;
        const bool same = r.delayed == in.delayed && r.mark.has_value() == mark.has_value() &&
                          (!mark || (r.mark->price == mark->price && r.mark->basis == mark->basis && r.mark->time == mark->time));
        if (same) continue;
        r.mark = mark;
        r.delayed = in.delayed;
        Q_EMIT row_changed(i);
    }
}

void BrokerPortfolioService::refresh_marks() {
    std::vector<InstrumentId> ids;
    for (const auto& [id, f] : feeds_) ids.push_back(id);
    for (const InstrumentId id : ids) on_inputs(id);
}

}  // namespace swa::portfolio
