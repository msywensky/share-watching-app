// SPDX-License-Identifier: Apache-2.0
#include "options/options.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QTimeZone>
#include <QLocale>
#include <QMetaObject>
#include <QPointer>

#include <algorithm>
#include <cmath>

#include "market/symbology.hpp"

namespace swa::options {

namespace {

// Concurrent requests for the same key share one provider call, whichever chain service asks.
base::InflightMerger<QString, market::ChainContracts>& contract_merger() {
    static base::InflightMerger<QString, market::ChainContracts> m;
    return m;
}
base::InflightMerger<QString, market::ChainSpec>& spec_merger() {
    static base::InflightMerger<QString, market::ChainSpec> m;
    return m;
}

QDate third_friday(int year, int month) {
    QDate d(year, month, 1);
    while (d.dayOfWeek() != Qt::Friday) d = d.addDays(1);
    return d.addDays(14);
}

bool is_trading_day(const QDate& d) {
    return d.dayOfWeek() <= Qt::Friday && !market::UsCalendar::holiday(d);
}

}  // namespace

// ================================================================ expiries
bool is_monthly(const QDate& expiry) {
    if (!expiry.isValid()) return false;
    const QDate f = third_friday(expiry.year(), expiry.month());
    if (is_trading_day(f)) return expiry == f;
    // The third Friday is a holiday: the monthly expiry moves to the trading day before it.
    QDate d = f.addDays(-1);
    while (!is_trading_day(d)) d = d.addDays(-1);
    return expiry == d;
}

int days_to_expiry(const QDate& expiry, const QDate& today) {
    if (!expiry.isValid() || !today.isValid()) return 0;
    return int(today.daysTo(expiry));
}

QString expiry_label(const QDate& expiry, const QDate& today) {
    const QLocale c = QLocale::c();
    return QString("%1 · %2d · %3").arg(c.toString(expiry, "ddd d MMM yyyy")).arg(days_to_expiry(expiry, today)).arg(is_monthly(expiry) ? "M" : "W");
}

// ================================================================ classes and strikes
QString default_root(const market::ChainSpec& spec, const QString& underlying) {
    for (const auto& r : spec.roots)
        if (r.root.compare(underlying, Qt::CaseInsensitive) == 0 && std::abs(r.multiplier - 100) < 1e-9) return r.root;
    for (const auto& r : spec.roots)
        if (r.standard && std::abs(r.multiplier - 100) < 1e-9) return r.root;
    return spec.roots.isEmpty() ? QString() : spec.roots.front().root;
}

int nearest_strike(const QVector<double>& strikes, double price) {
    if (strikes.isEmpty() || !std::isfinite(price)) return -1;
    int best = 0;
    for (int i = 1; i < strikes.size(); ++i)
        if (std::abs(strikes[i] - price) < std::abs(strikes[best] - price)) best = i;
    return best;
}

QPair<int, int> strikes_around(const QVector<double>& strikes, double price, int each_side) {
    const int n = int(strikes.size());
    if (!std::isfinite(price)) return {0, n};
    // A strike the price sits on counts as at it, whatever the last bits say.
    const int above = int(std::lower_bound(strikes.begin(), strikes.end(), price - 1e-9) - strikes.begin());
    return {std::max(0, above - each_side), std::min(n, above + each_side)};
}

int strike_beyond(const QVector<double>& strikes, double price, bool above) {
    if (!std::isfinite(price)) return -1;
    // As in strikes_around: a strike the price sits on is at it, whatever the last bits say.
    if (above) {
        const auto it = std::upper_bound(strikes.begin(), strikes.end(), price + 1e-9);
        return it == strikes.end() ? -1 : int(it - strikes.begin());
    }
    return int(std::lower_bound(strikes.begin(), strikes.end(), price - 1e-9) - strikes.begin()) - 1;
}

QPair<int, int> strike_window(int n, int centre, int count) {
    if (n <= 0) return {0, 0};
    if (count <= 0 || count >= n) return {0, n};
    centre = std::clamp(centre, 0, n - 1);
    int first = centre - count / 2;
    first = std::clamp(first, 0, n - count);
    return {first, first + count};
}

bool merge_tick(hub::OptionTick& into, const hub::OptionTick& t) {
    bool changed = false;
    auto field = [&changed](hub::OptionField& a, const hub::OptionField& b) {
        if (!b.valid()) return;
        // A snapshot older than a streamed value never overwrites it.
        if (b.origin == hub::FieldOrigin::Snapshot && a.origin == hub::FieldOrigin::Stream && b.time < a.time) return;
        if (a.value == b.value && a.origin == b.origin && a.time == b.time) return;
        a = b;
        changed = true;
    };
    field(into.bid, t.bid);
    field(into.ask, t.ask);
    field(into.last, t.last);
    field(into.volume, t.volume);
    field(into.open_interest, t.open_interest);
    field(into.iv, t.iv);
    field(into.delta, t.delta);
    field(into.gamma, t.gamma);
    field(into.theta, t.theta);
    field(into.vega, t.vega);
    field(into.model_price, t.model_price);
    field(into.und_price, t.und_price);
    field(into.previous_close, t.previous_close);
    if (changed) {
        into.instrument = t.instrument;
        into.provider = t.provider;
        into.generation = std::max(into.generation, t.generation);
    }
    return changed;
}

// ================================================================ OptionChainService
int OptionChainService::merged_requests() { return contract_merger().merged() + spec_merger().merged(); }

OptionChainService::OptionChainService(hub::DataHub& hub, market::InstrumentMaster& master, market::MarketCalendar& calendar,
                                       QObject* parent, Clock clock)
    : QObject(parent), hub_(hub), master_(master), cal_(calendar), clock_(std::move(clock)) {
    expiry_timer_.setSingleShot(true);
    expiry_timer_.setInterval(kExpiryDebounceMs);
    connect(&expiry_timer_, &QTimer::timeout, this, &OptionChainService::flush_expiry);
    recentre_timer_.setInterval(1000);
    connect(&recentre_timer_, &QTimer::timeout, this, &OptionChainService::check_recentre);
    live_symbols_sub_ = hub_.subscribe(hub::LiveSymbolsTopic{}, this, [this](const QVector<hub::LiveSymbol>& rows) { on_live_symbols(rows); });
    live_gen_sub_ = hub_.subscribe(hub::LiveGenerationTopic{}, this, [this](const quint64& g) {
        if (g == live_generation_) return;
        const bool had = live_generation_ != 0;
        live_generation_ = g;
        if (had) clear_values();  // a live-provider switch or reconnect: values from before are not current
    });
}

OptionChainService::~OptionChainService() { *alive_ = false; }

Millis OptionChainService::now() const { return clock_ ? clock_() : QDateTime::currentMSecsSinceEpoch(); }

QDate OptionChainService::today() const { return cal_.trading_date("USOPT", now()); }

void OptionChainService::bump() {
    ++generation_;
    contracts_ = {};
    strikes_.clear();
    rows_.clear();
    row_of_.clear();
    row_subs_.clear();
    centre_ = -1;
    centred_on_price_ = false;
    drift_since_ = 0;
}

void OptionChainService::set_status(const QString& s, bool loading) {
    if (s == status_ && loading == loading_) return;
    status_ = s;
    loading_ = loading;
    Q_EMIT status_changed();
}

void OptionChainService::set_provider(market::IOptionChainProvider* p) {
    if (p == provider_) return;
    provider_ = p;
    spec_cache_.clear();
    bump();
    spec_ = {};
    Q_EMIT rows_changed();
    Q_EMIT spec_changed();
    if (underlying_.valid()) load_spec();
    else set_status(provider_ ? QString() : QString("No option chain provider"), false);
}

void OptionChainService::set_underlying(const Instrument& raw) {
    Instrument in = raw;
    if (in.is_option()) {
        std::optional<Instrument> u;
        if (in.underlying) u = master_.by_id(in.underlying);
        if (!u) {
            // The shared root rule (0016 C2): DEMO1's options are DEMO1's, AAPL1's are AAPL's, SPXW's are SPX's.
            QString root = in.option_root;
            if (root.isEmpty())
                if (auto occ = market::symbology::parse_occ(in.code)) root = occ->root;
            const QString und = master_.underlying_of_root(root);
            if (!und.isEmpty()) u = master_.resolve(und);
        }
        if (!u) return;
        in = *u;
    }
    if (!in.valid() || in.id == underlying_.id) return;
    underlying_ = in;
    und_last_ = und_prev_ = kNaN;
    if (auto snap = hub_.last(hub::SnapshotTopic{in.id})) {
        und_last_ = snap->last;
        und_prev_ = snap->previous_close;
    }
    bump();
    spec_ = {};
    expiry_ = pending_expiry_ = {};
    expiry_timer_.stop();
    root_.clear();
    subscribe_underlying();
    Q_EMIT underlying_changed();
    Q_EMIT rows_changed();
    Q_EMIT spec_changed();
    load_spec();
}

void OptionChainService::subscribe_underlying() {
    und_sub_.reset();
    if (!active_ || !underlying_.valid()) return;
    QPointer<OptionChainService> self(this);
    und_sub_ = hub_.subscribe(
        hub::SnapshotTopic{underlying_.id}, this,
        [self, id = underlying_.id](const hub::QuoteSnapshot& s) {
            if (!self || id != self->underlying_.id) return;
            if (std::isfinite(s.last)) self->und_last_ = s.last;
            if (std::isfinite(s.previous_close)) self->und_prev_ = s.previous_close;
            Q_EMIT self->underlying_changed();
            if (!self->centred_on_price_ && !self->strikes_.isEmpty() && std::isfinite(self->und_last_)) {
                self->centre_now();  // the first price: centre on it
                return;
            }
            self->check_recentre();
        },
        hub::Throttle::latest(250), hub::ChainUnderlyingDemand);
}

void OptionChainService::set_expiry(const QDate& expiry) {
    if (!expiry.isValid()) return;
    pending_expiry_ = expiry;
    expiry_timer_.start();
}

void OptionChainService::flush_expiry() {
    expiry_timer_.stop();
    if (!pending_expiry_.isValid()) return;
    const QDate e = pending_expiry_;
    pending_expiry_ = {};
    if (e == expiry_) return;
    expiry_ = e;
    bump();
    Q_EMIT rows_changed();
    load_contracts();
}

void OptionChainService::set_root(const QString& root) {
    if (root == root_ || root.isEmpty()) return;
    root_ = root;
    bump();
    Q_EMIT rows_changed();
    load_contracts();
}

void OptionChainService::set_strike_count(int count) {
    if (count == strike_count_) return;
    strike_count_ = count;
    rebuild_rows();
}

void OptionChainService::set_row_channels(std::uint8_t channels) {
    channels |= hub::QuotesChannel;
    if (channels == row_channels_) return;
    row_channels_ = channels;
    resubscribe();
}

void OptionChainService::set_active(bool on) {
    if (on == active_) return;
    active_ = on;
    if (on) recentre_timer_.start();
    else recentre_timer_.stop();
    subscribe_underlying();
    resubscribe();
}

QVector<QDate> OptionChainService::expiries() const {
    QVector<QDate> out;
    const QDate t = today();
    for (const auto& d : spec_.expiries)
        if (d >= t) out.push_back(d);
    return out;
}

QVector<double> OptionChainService::strikes() const { return strikes_; }

double OptionChainService::centre_strike() const {
    return centre_ >= 0 && centre_ < strikes_.size() ? strikes_[centre_] : kNaN;
}

int OptionChainService::streaming() const {
    int n = 0;
    for (const auto& r : rows_) n += (r.call.valid() && r.call_streaming) + (r.put.valid() && r.put_streaming);
    return active_ ? n : 0;
}

int OptionChainService::not_streaming() const {
    int n = 0;
    for (const auto& r : rows_) n += (r.call.valid() && !r.call_streaming) + (r.put.valid() && !r.put_streaming);
    return active_ ? n : 0;
}

QString OptionChainService::greeks_source() const {
    for (const auto& r : rows_)
        for (const auto* t : {&r.call_tick, &r.put_tick})
            for (const auto* f : {&t->iv, &t->delta}) {
                if (f->origin == hub::FieldOrigin::LocalModel) return "local";
                if (f->origin == hub::FieldOrigin::BrokerModel) return "broker";
            }
    return {};
}

// ---------------------------------------------------------------- loading
void OptionChainService::load_spec() {
    if (!provider_ || !underlying_.valid()) return;
    const QString key = provider_->id() + "|" + provider_->feed() + "|" + underlying_.symbol();
    const QDate t = today();
    if (auto it = spec_cache_.find(key); it != spec_cache_.end() && it->first == t) {
        on_spec(it->second, generation_);
        return;
    }
    set_status("Loading expiries…", true);
    const quint64 gen = generation_;
    std::weak_ptr<bool> alive = alive_;
    QPointer<OptionChainService> self(this);
    auto* p = provider_;
    const Instrument und = underlying_;
    spec_merger().request(
        key,
        [self, alive, gen, key, t](const market::ChainSpec& spec) {
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, alive, gen, key, t, spec] {
                if (alive.expired() || !self) return;
                if (spec.error == market::FetchError::None && !spec.expiries.isEmpty()) self->spec_cache_.insert(key, {t, spec});
                self->on_spec(spec, gen);
            }, Qt::QueuedConnection);
        },
        [p, und, gen](std::function<void(market::ChainSpec)> complete) { p->expiries(und, gen, std::move(complete)); });
}

void OptionChainService::on_spec(const market::ChainSpec& spec, quint64 gen) {
    if (gen != generation_) return;  // the user has moved on (or the provider changed)
    spec_ = spec;
    if (spec.error != market::FetchError::None || spec.expiries.isEmpty()) {
        const QString why = spec.error != market::FetchError::None ? market::fetch_error_text(spec.error)
                                                                   : QString("No listed options for %1").arg(underlying_.symbol());
        set_status(why, false);
        Q_EMIT spec_changed();
        return;
    }
    std::sort(spec_.expiries.begin(), spec_.expiries.end());
    std::sort(spec_.strikes.begin(), spec_.strikes.end());
    bool root_listed = false;
    for (const auto& r : spec_.roots) root_listed = root_listed || r.root == root_;
    if (!root_listed) root_ = default_root(spec_, underlying_.symbol());
    if (root_.isEmpty()) root_ = underlying_.symbol();
    const auto live = expiries();
    if (!live.contains(expiry_)) expiry_ = live.isEmpty() ? QDate() : live.front();
    Q_EMIT spec_changed();
    if (expiry_.isValid()) load_contracts();
    else set_status("Every listed expiry has passed", false);
}

void OptionChainService::load_contracts() {
    if (!provider_ || !underlying_.valid() || !expiry_.isValid() || root_.isEmpty()) return;
    const store::ChainKey key{provider_->id(), provider_->feed(), underlying_.id, expiry_, root_};
    const quint64 gen = generation_;
    // Reused within the trading day it was fetched on.
    if (auto at = master_.store().chain_fetched_at(key); at && cal_.trading_date("USOPT", *at) == today()) {
        Contracts c;
        for (const auto& r : master_.store().chain(underlying_.id, expiry_, root_)) {
            c.list.push_back(r.instrument);
            if (std::isfinite(r.open_interest)) {
                c.oi.insert(r.instrument.id, r.open_interest);
                c.oi_date.insert(r.instrument.id, r.oi_date);
            }
        }
        if (!c.list.isEmpty()) {
            on_contracts(c, gen);
            return;
        }
    }
    set_status("Loading contracts…", true);
    ++requests_;
    std::weak_ptr<bool> alive = alive_;
    QPointer<OptionChainService> self(this);
    auto* p = provider_;
    const Instrument und = underlying_;
    const QDate expiry = expiry_;
    const QString root = root_;
    contract_merger().request(
        key.str(),
        [self, alive, gen, key, und](const market::ChainContracts& r) {
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, alive, gen, key, und, r] {
                if (alive.expired() || !self) return;
                if (gen != self->generation_) return;  // a response for an expiry or underlying already left
                if (r.error != market::FetchError::None) {
                    self->set_status(market::fetch_error_text(r.error), false);
                    return;
                }
                const auto stored = self->master_.upsert_chain(und, key.expiry, key.provider, key.feed, key.root, r.contracts,
                                                               self->now());
                Contracts c;
                c.list = stored;
                QHash<QString, const market::ChainContract*> by;
                for (const auto& x : r.contracts) by.insert(x.instrument.code, &x);
                for (const auto& in : stored)
                    if (auto* x = by.value(in.code); x && std::isfinite(x->open_interest)) {
                        c.oi.insert(in.id, x->open_interest);
                        c.oi_date.insert(in.id, x->oi_date);
                    }
                self->on_contracts(c, gen);
            }, Qt::QueuedConnection);
        },
        [p, und, expiry, root, gen](std::function<void(market::ChainContracts)> complete) {
            p->contracts(und, expiry, root, gen, std::move(complete));
        });
}

void OptionChainService::on_contracts(const Contracts& c, quint64 gen) {
    if (gen != generation_) return;
    contracts_ = c;
    strikes_.clear();
    for (const auto& in : c.list)
        if (in.option_root == root_ || root_.isEmpty()) strikes_.push_back(in.strike);
    std::sort(strikes_.begin(), strikes_.end());
    strikes_.erase(std::unique(strikes_.begin(), strikes_.end()), strikes_.end());
    centre_ = nearest_strike(strikes_, und_last_);
    centred_on_price_ = centre_ >= 0;
    if (centre_ < 0) centre_ = int(strikes_.size()) / 2;
    set_status(strikes_.isEmpty() ? QString("No contracts for this expiry") : QString(), false);
    rebuild_rows();
}

void OptionChainService::rebuild_rows() {
    const auto [first, last] = strike_window(int(strikes_.size()), centre_, strike_count_);
    QHash<double, QPair<Instrument, Instrument>> by_strike;
    for (const auto& in : contracts_.list) {
        if (in.option_root != root_) continue;
        auto& pr = by_strike[in.strike];
        (in.right == 'C' ? pr.first : pr.second) = in;
    }
    // Keep the values of contracts that stay visible.
    QHash<InstrumentId, hub::OptionTick> keep;
    for (const auto& r : rows_) {
        if (r.call.valid()) keep.insert(r.call.id, r.call_tick);
        if (r.put.valid()) keep.insert(r.put.id, r.put_tick);
    }
    rows_.clear();
    row_of_.clear();
    auto seed = [this, &keep](const Instrument& in) {
        hub::OptionTick t = keep.value(in.id);
        t.instrument = in.id;
        if (contracts_.oi.contains(in.id) && !t.open_interest.valid()) {
            const QDate d = contracts_.oi_date.value(in.id);
            t.open_interest = {contracts_.oi.value(in.id), d.isValid() ? QDateTime(d, QTime(0, 0), QTimeZone::UTC).toMSecsSinceEpoch() : 0,
                               hub::FieldOrigin::Snapshot};
        }
        return t;
    };
    for (int i = first; i < last; ++i) {
        ChainRow r;
        r.strike = strikes_[i];
        const auto pr = by_strike.value(r.strike);
        r.call = pr.first;
        r.put = pr.second;
        if (r.call.valid()) {
            r.call_tick = seed(r.call);
            r.call_streaming = live_state_.value(r.call.id) == "streaming";
            row_of_.insert(r.call.id, {int(rows_.size()), true});
        }
        if (r.put.valid()) {
            r.put_tick = seed(r.put);
            r.put_streaming = live_state_.value(r.put.id) == "streaming";
            row_of_.insert(r.put.id, {int(rows_.size()), false});
        }
        rows_.push_back(r);
    }
    resubscribe();
    Q_EMIT rows_changed();
    Q_EMIT status_changed();
}

void OptionChainService::resubscribe() {
    row_subs_.clear();
    if (!active_) return;
    row_subs_.reserve(row_of_.size());
    for (auto it = row_of_.begin(); it != row_of_.end(); ++it) {
        const InstrumentId id = it.key();
        row_subs_.push_back(hub_.subscribe(hub::OptionTickTopic{id}, this, [this, id](const hub::OptionTick& t) { on_tick(id, t); },
                                           hub::Throttle::latest(100), hub::ChainDemand, row_channels_, true));
    }
}

void OptionChainService::on_tick(InstrumentId id, const hub::OptionTick& t) {
    if (hub::stale_generation(t.generation, live_generation_)) return;  // from before a provider switch or reconnect
    auto it = row_of_.find(id);
    if (it == row_of_.end()) return;
    auto& row = rows_[it->first];
    if (merge_tick(it->second ? row.call_tick : row.put_tick, t)) Q_EMIT row_updated(it->first);
}

void OptionChainService::on_live_symbols(const QVector<hub::LiveSymbol>& rows) {
    live_state_.clear();
    for (const auto& r : rows) live_state_.insert(r.instrument, r.state);
    bool changed = false;
    for (int i = 0; i < rows_.size(); ++i) {
        auto& r = rows_[i];
        const bool c = r.call.valid() && live_state_.value(r.call.id) == "streaming";
        const bool p = r.put.valid() && live_state_.value(r.put.id) == "streaming";
        if (c != r.call_streaming || p != r.put_streaming) {
            r.call_streaming = c;
            r.put_streaming = p;
            changed = true;
            Q_EMIT row_updated(i);
        }
    }
    if (changed) Q_EMIT status_changed();
}

void OptionChainService::clear_values() {
    for (int i = 0; i < rows_.size(); ++i) {
        auto& r = rows_[i];
        // Open interest from the contract list stays; streamed and modelled values are cleared.
        const auto coi = r.call_tick.open_interest, poi = r.put_tick.open_interest;
        r.call_tick = {};
        r.put_tick = {};
        r.call_tick.instrument = r.call.id;
        r.put_tick.instrument = r.put.id;
        if (coi.origin == hub::FieldOrigin::Snapshot) r.call_tick.open_interest = coi;
        if (poi.origin == hub::FieldOrigin::Snapshot) r.put_tick.open_interest = poi;
        Q_EMIT row_updated(i);
    }
}

// ---------------------------------------------------------------- centring
void OptionChainService::centre_now() {
    drift_since_ = 0;
    const int idx = nearest_strike(strikes_, und_last_);
    if (idx >= 0) centred_on_price_ = true;
    const int c = idx >= 0 ? idx : int(strikes_.size()) / 2;
    if (c == centre_ && !rows_.isEmpty()) return;
    centre_ = c;
    rebuild_rows();
}

void OptionChainService::check_recentre() {
    const int idx = nearest_strike(strikes_, und_last_);
    if (idx < 0 || centre_ < 0) return;
    if (std::abs(idx - centre_) <= 1) {
        drift_since_ = 0;
        return;
    }
    const Millis t = now();
    if (!drift_since_) {
        drift_since_ = t;
        return;
    }
    if (recentre_held_) return;  // the pointer is over the chain: later
    if (t - drift_since_ >= kRecentreHoldMs) centre_now();
}

}  // namespace swa::options
