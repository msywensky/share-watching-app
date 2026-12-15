// SPDX-License-Identifier: Apache-2.0
#include "demo/demo.hpp"

#include <QDateTime>
#include <QRandomGenerator>
#include <QtConcurrent/QtConcurrentRun>

#include <cmath>
#include <random>

#include "demo/demo_broker.hpp"
#include "market/black_scholes.hpp"
#include "market/symbology.hpp"

namespace swa::demo {

namespace {
constexpr std::int64_t kDayMs = 86400000;
constexpr int kHistoryDays = 760;

std::uint64_t hash_str(const QString& s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (QChar c : s) {
        h ^= c.unicode();
        h *= 1099511628211ULL;
    }
    return h;
}

double ushape(double f) {  // intraday volume profile over the regular session, f in [0, 1]
    return 0.6 + 2.2 * std::pow(2.0 * f - 1.0, 2.0);
}
}  // namespace

QVector<DemoSpec> DemoMarket::specs() {
    return {
        {"DEMO1", "US", "Demo Industries Inc (synthetic)", InstrumentKind::Stock, "USD", 152.40, 0.28, 0.06, 18000},
        {"DEMO2", "US", "Demo Technologies Inc (synthetic)", InstrumentKind::Stock, "USD", 418.00, 0.35, 0.10, 9000},
        {"DEMOETF", "US", "Demo Total Market ETF (synthetic)", InstrumentKind::Etf, "USD", 265.00, 0.16, 0.07, 22000},
    };
}

DemoMarket::DemoMarket(hub::DataHub& hub, market::MarketCalendar& calendar, QObject* parent)
    : QObject(parent), hub_(hub), cal_(calendar) {}

DemoMarket::~DemoMarket() { stop_feed(); }

void DemoMarket::stop_feed() { feed_.stop(); }

QVector<Instrument> DemoMarket::instruments() const {
    QVector<Instrument> out;
    for (const auto& s : specs()) {
        Instrument i;
        i.code = s.code;
        i.exchange = s.exchange;
        i.name = s.name;
        i.kind = s.kind;
        i.primary_exchange = "DEMO";
        i.currency = s.currency;
        i.synthetic = true;
        out.push_back(i);
    }
    return out;
}

int DemoMarket::max_range_days(SourceInterval iv) const {
    switch (iv) {
        case SourceInterval::M1: return 120;
        case SourceInterval::M5: return 600;
        default: return 7200;
    }
}

DemoMarket::Model& DemoMarket::model(const QString& symbol) {
    std::lock_guard lock(mu_);
    auto it = models_.find(symbol);
    if (it != models_.end()) return it->second;
    Model m;
    for (const auto& s : specs())
        if (s.code.compare(symbol, Qt::CaseInsensitive) == 0) m.spec = s;
    if (m.spec.code.isEmpty()) m.spec = specs().front();
    const auto sess = cal_.sessions(m.spec.exchange);
    const auto zone = cal_.zone(sess.timezone);
    const auto& ext = sess.extended.segments.empty() ? sess.regular : sess.extended;
    const std::int64_t today = trading::time::floor_div(zone->utc_to_local(QDateTime::currentMSecsSinceEpoch()), kDayMs);
    double price = m.spec.start_price;
    std::mt19937_64 drift_rng(hash_str(symbol) ^ 0xD1B54A32D192ED03ULL);
    std::normal_distribution<double> nd(0.0, 1.0);
    for (std::int64_t d = today - kHistoryDays; d <= today; ++d) {
        const int wd = trading::time::weekday_from_days(d);
        if (!(ext.day_mask & (1u << wd))) continue;
        Day day;
        day.day = d;
        day.seed = hash_str(symbol) ^ (static_cast<std::uint64_t>(d) * 0x9E3779B97F4A7C15ULL);
        const int ext_start = ext.segments.front().start_minute;
        const int ext_end = ext.segments.back().end_minute;
        day.start = zone->local_to_utc(d * kDayMs + std::int64_t(ext_start) * 60000);
        day.minutes = ext_end - ext_start;
        const int reg_start = sess.regular.segments.front().start_minute;
        const int reg_end = sess.regular.segments.back().end_minute;
        day.reg_start = zone->local_to_utc(d * kDayMs + std::int64_t(reg_start) * 60000);
        day.reg_end = zone->local_to_utc(d * kDayMs + std::int64_t(reg_end) * 60000);
        // Overnight gap.
        price *= std::exp(0.004 * nd(drift_rng) * std::sqrt(m.spec.annual_vol / 0.25));
        day.open = price;
        m.days.push_back(day);
        QVector<BarRec> mins;
        day_minutes(m, m.days.back(), mins);
        Day& dd = m.days.back();
        dd.close = mins.isEmpty() ? price : mins.back().c;
        price = dd.close;
        BarRec dbar;
        bool first = true;
        for (const auto& b : mins) {
            if (b.t < dd.reg_start || b.t >= dd.reg_end) continue;
            if (first) {
                dbar.o = b.o;
                dbar.h = b.h;
                dbar.l = b.l;
                dbar.v = 0;
                first = false;
            }
            dbar.h = std::max(dbar.h, b.h);
            dbar.l = std::min(dbar.l, b.l);
            dbar.c = b.c;
            dbar.v += std::isfinite(b.v) ? b.v : 0;
        }
        if (first) dbar = mins.isEmpty() ? BarRec{} : mins.front();
        dbar.t = cal_.daily_bar_time(m.spec.exchange, QDate::fromJulianDay(d + 2440588));
        dbar.t_end = dbar.t + kDayMs;
        dd.daily = dbar;
    }
    std::lock_guard lock2(mu_);
    return models_.emplace(symbol, std::move(m)).first->second;
}

void DemoMarket::day_minutes(const Model& m, const Day& d, QVector<BarRec>& out) const {
    std::mt19937_64 rng(d.seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    std::uniform_real_distribution<double> ud(0.0, 1.0);
    const double per_day = 390.0;
    const double sigma = m.spec.annual_vol / std::sqrt(252.0 * per_day);
    const double mu = m.spec.drift / (252.0 * per_day);
    double p = d.open;
    const double reg_len = std::max<double>(1.0, (d.reg_end - d.reg_start) / 60000.0);
    out.reserve(out.size() + d.minutes);
    for (int k = 0; k < d.minutes; ++k) {
        BarRec b;
        b.t = d.start + std::int64_t(k) * 60000;
        b.t_end = b.t + 60000;
        const bool regular = b.t >= d.reg_start && b.t < d.reg_end;
        const double s = regular ? sigma : sigma * 0.35;
        b.o = p;
        b.c = p * std::exp(mu + s * nd(rng));
        const double wig = std::fabs(s * nd(rng)) * 0.6;
        b.h = std::max(b.o, b.c) * std::exp(wig);
        b.l = std::min(b.o, b.c) * std::exp(-std::fabs(s * nd(rng)) * 0.6);
        if (m.spec.base_volume > 0) {
            const double f = regular ? (b.t - d.reg_start) / 60000.0 / reg_len : 0.0;
            const double base = regular ? m.spec.base_volume * ushape(f) : m.spec.base_volume * 0.04;
            b.v = std::round(base * std::exp(0.5 * nd(rng)) * (0.5 + ud(rng)));
        } else {
            b.v = kNaN;
            (void)ud(rng);
        }
        b.status = 0;
        p = b.c;
        out.push_back(b);
    }
}

QVector<BarRec> DemoMarket::minute_bars(const QString& symbol, Millis from, Millis to, Millis now) {
    Model& m = model(symbol);
    QVector<BarRec> out;
    for (const auto& d : m.days) {
        if (d.start + std::int64_t(d.minutes) * 60000 <= from || d.start >= to || d.start > now) continue;
        QVector<BarRec> mins;
        day_minutes(m, d, mins);
        for (auto& b : mins) {
            if (b.t < from || b.t >= to || b.t_end > now) continue;
            b.status = (now - b.t_end) > 3LL * 3600000 && b.t_end <= d.start + std::int64_t(d.minutes) * 60000 &&
                               (d.start + std::int64_t(d.minutes) * 60000) < now
                           ? 0
                           : 1;
            out.push_back(b);
        }
    }
    return out;
}

QVector<BarRec> DemoMarket::daily_bars(const QString& symbol, Millis from, Millis to, Millis now) {
    Model& m = model(symbol);
    QVector<BarRec> out;
    for (const auto& d : m.days) {
        BarRec b = d.daily;
        if (b.t < from || b.t >= to || d.reg_start > now) continue;
        if (d.reg_end > now) {
            // Today's session in progress: aggregate the completed minutes only (provisional).
            auto mins = minute_bars(symbol, d.reg_start, d.reg_end, now);
            if (mins.isEmpty()) continue;
            b.o = mins.front().o;
            b.h = mins.front().h;
            b.l = mins.front().l;
            b.v = 0;
            for (const auto& x : mins) {
                b.h = std::max(b.h, x.h);
                b.l = std::min(b.l, x.l);
                b.c = x.c;
                b.v += std::isfinite(x.v) ? x.v : 0;
            }
            if (m.spec.base_volume <= 0) b.v = kNaN;
            b.status = 1;
        } else {
            b.status = 0;
            if (m.spec.base_volume <= 0) b.v = kNaN;
        }
        out.push_back(b);
    }
    return out;
}

double DemoMarket::price_at(const QString& symbol, Millis t) {
    auto bars = minute_bars(symbol, t - 6 * kDayMs, t + 60000, t + 60000);
    return bars.isEmpty() ? kNaN : bars.back().c;
}

void DemoMarket::fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) {
    const QString sym = in.symbol();
    (void)QtConcurrent::run([this, sym, iv, from, to, done] {
        const Millis now = QDateTime::currentMSecsSinceEpoch();
        market::FetchResult r;
        if (iv == SourceInterval::D1) {
            r.bars = daily_bars(sym, from, to, now);
        } else {
            auto mins = minute_bars(sym, from, to, now);
            if (iv == SourceInterval::M1) {
                r.bars = mins;
            } else {
                const qint64 len = qint64(source_minutes(iv)) * 60000;
                for (const auto& b : mins) {
                    const Millis bucket = (b.t / len) * len;  // clock-aligned like the vendor's 5m/1h bars
                    if (r.bars.isEmpty() || r.bars.back().t != bucket) {
                        BarRec n = b;
                        n.t = bucket;
                        n.t_end = bucket + len;
                        r.bars.push_back(n);
                    } else {
                        auto& x = r.bars.back();
                        x.h = std::max(x.h, b.h);
                        x.l = std::min(x.l, b.l);
                        x.c = b.c;
                        if (std::isfinite(b.v)) x.v = (std::isfinite(x.v) ? x.v : 0) + b.v;
                        x.status = std::max(x.status, b.status);
                    }
                }
                // Drop the incomplete last bucket.
                if (!r.bars.isEmpty() && r.bars.back().t_end > now) r.bars.removeLast();
            }
        }
        done(std::move(r));
    });
}

void DemoMarket::search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) {
    QVector<Instrument> out;
    for (const auto& i : instruments())
        if (i.code.contains(q, Qt::CaseInsensitive) || i.name.contains(q, Qt::CaseInsensitive)) out.push_back(i);
    if (out.size() > limit) out.resize(limit);
    done(out);
}

void DemoMarket::refresh_master(std::function<void(QVector<Instrument>)> done) { done(instruments()); }

QVector<market::ResourcePool> DemoMarket::pools() const { return {{"lines", capacity_}}; }

QVector<market::ResourceCost> DemoMarket::stream_cost(const market::LiveDemand&) const { return {{"lines", 1}}; }

QHash<InstrumentId, market::SubState> DemoMarket::states() const {
    std::lock_guard lock(mu_);
    QHash<InstrumentId, market::SubState> out;
    for (auto it = live_.begin(); it != live_.end(); ++it) out.insert(it.key(), market::SubState::Acknowledged);
    return out;
}

int DemoMarket::streaming() const {
    std::lock_guard lock(mu_);
    return int(live_.size());
}

void DemoMarket::apply(const market::DemandDiff& diff) {
    bool any = false;
    {
        std::lock_guard lock(mu_);
        if (diff.generation != generation_) {
            // A new generation (provider switch or reconnect): the diff's `added` is the whole set again.
            live_.clear();
            generation_ = diff.generation;
        }
        for (const auto id : diff.removed) live_.remove(id);
        for (const auto& d : diff.added) live_[d.instrument.id] = {d.instrument.symbol(), d.channels, d.instrument.is_option()};
        for (const auto& d : diff.changed) live_[d.instrument.id] = {d.instrument.symbol(), d.channels, d.instrument.is_option()};
        any = !live_.isEmpty();
    }
    for (const auto& d : diff.added)
        hub_.publish(hub::FeedStatusTopic{d.instrument.id}, hub::FeedStatus{d.instrument.id, "demo", "synthetic demo feed"});
    if (any && !feed_.running()) {
        feed_.start([this](QObject* ctx) {
            auto* t = new QTimer(ctx);  // lives and dies on the feed thread
            t->setInterval(500);
            QObject::connect(t, &QTimer::timeout, ctx, [this] { tick(); });
            t->start();
        });
    } else if (!any && feed_.running()) {
        feed_.stop();
    }
}

std::optional<BarRec> DemoMarket::current_bar(const QString& sym, Millis now, int offset) {
    Model& m = model(sym);
    const Millis minute = (now / 60000) * 60000 + Millis(offset) * 60000;
    const Day* day = nullptr;
    for (auto it = m.days.rbegin(); it != m.days.rend(); ++it)
        if (minute >= it->start && minute < it->start + std::int64_t(it->minutes) * 60000) {
            day = &*it;
            break;
        }
    if (!day) return std::nullopt;
    std::lock_guard lock(mu_);
    if (!today_cache_.contains(sym) || today_day_.value(sym) != day->day) {
        QVector<BarRec> mins;
        day_minutes(m, *day, mins);
        today_cache_[sym] = mins;
        today_day_[sym] = day->day;
    }
    const auto& mins = today_cache_[sym];
    const int k = static_cast<int>((minute - day->start) / 60000);
    if (k < 0 || k >= mins.size()) return std::nullopt;
    return mins[k];
}

hub::SessionStats DemoMarket::session_stats(InstrumentId id, const QString& sym, Millis now, double last) {
    hub::SessionStats st;
    st.instrument = id;
    st.provider = "demo";
    Model& m = model(sym);
    // Today's (or the latest) session and the one before it.
    const Day* today = nullptr;
    const Day* prev = nullptr;
    for (int k = int(m.days.size()) - 1; k >= 0; --k) {
        if (m.days[k].start <= now) {
            today = &m.days[k];
            if (k > 0) prev = &m.days[k - 1];
            break;
        }
    }
    if (!today) return st;
    if (prev) st.previous_close = prev->daily.c;
    st.session_open_time = today->daily.t;
    if (now >= today->reg_end) {
        st.open = today->daily.o;
        st.high = today->daily.h;
        st.low = today->daily.l;
        st.last = today->daily.c;
        st.volume = today->daily.v;
        st.time = today->reg_end;
        return st;
    }
    if (now < today->reg_start) {
        // Before the open: the previous session's figures stand; last is the latest extended price.
        st.last = std::isfinite(last) ? last : (prev ? prev->daily.c : kNaN);
        st.time = now;
        if (prev) st.session_open_time = prev->daily.t;
        return st;
    }
    auto mins = minute_bars(sym, today->reg_start, today->reg_end, now);
    if (mins.isEmpty()) return st;
    st.open = mins.front().o;
    st.high = mins.front().h;
    st.low = mins.front().l;
    st.volume = 0;
    for (const auto& x : mins) {
        st.high = std::max(st.high, x.h);
        st.low = std::min(st.low, x.l);
        st.volume += std::isfinite(x.v) ? x.v : 0;
    }
    st.last = std::isfinite(last) ? last : mins.back().c;
    st.high = std::max(st.high, st.last);
    st.low = std::min(st.low, st.last);
    st.time = now;
    return st;
}

double DemoMarket::live_price(const QString& sym, Millis now) {
    // Within the current minute the price walks open -> low/high -> high/low -> close.
    const Millis minute = (now / 60000) * 60000;
    const double f = (now - minute) / 60000.0;
    auto b = current_bar(sym, now);
    if (!b) return kNaN;
    const bool up = b->c >= b->o;
    const double first = up ? b->l : b->h, second = up ? b->h : b->l;
    if (f < 0.3) return b->o + (first - b->o) * (f / 0.3);
    if (f < 0.7) return first + (second - first) * ((f - 0.3) / 0.4);
    return second + (b->c - second) * ((f - 0.7) / 0.3);
}

void DemoMarket::publish_values(InstrumentId id, const QString& sym, Millis now, std::uint8_t channels, hub::FieldOrigin origin,
                                quint64 gen) {
    auto b = current_bar(sym, now);
    double price = kNaN;
    if (b) {
        price = live_price(sym, now);
        if (channels & market::Trades) {
            hub::TradeEvent e;
            e.instrument = id;
            e.price = price;
            e.size = origin == hub::FieldOrigin::Snapshot || !std::isfinite(b->v)
                         ? kNaN
                         : std::max(1.0, std::round(b->v / 120.0 * (0.5 + QRandomGenerator::global()->generateDouble())));
            e.time = now;
            e.market_status = "open";
            e.synthetic = true;
            e.origin = origin;
            e.provider = "demo";
            e.generation = gen;
            hub_.publish(hub::TradeTopic{id}, e);
        }
        if (channels & market::Quotes) {
            // Bid and ask about one tick around the trade (a cent, or a hundredth of a cent under $1).
            const double tick = price >= 1.0 ? 0.01 : 0.0001;
            hub::QuoteEvent q;
            q.instrument = id;
            q.bid = std::floor(price / tick) * tick;
            q.ask = q.bid + tick;
            q.bid_size = 100 * (1 + QRandomGenerator::global()->bounded(5));
            q.ask_size = 100 * (1 + QRandomGenerator::global()->bounded(5));
            q.time = now;
            q.origin = origin;
            q.provider = "demo";
            q.generation = gen;
            hub_.publish(hub::QuoteTopic{id}, q);
        }
    }
    if (channels & market::SessionBar) {
        auto st = session_stats(id, sym, now, price);
        st.origin = origin;
        st.generation = gen;
        hub_.publish(hub::SessionTopic{id}, st);
    }
}

void DemoMarket::snapshot(const QVector<Instrument>& batch, std::uint8_t missing_channels, Millis,
                          std::function<void(QVector<market::SnapshotResult>)> done) {
    quint64 gen;
    {
        std::lock_guard lock(mu_);
        gen = generation_;
    }
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    QVector<market::SnapshotResult> results;
    for (const auto& in : batch) {
        if (in.is_option()) {
            auto t = option_tick(in.id, in.symbol(), now, hub::FieldOrigin::Snapshot);
            t.generation = gen;
            hub_.publish(hub::OptionTickTopic{in.id}, t);
            results.push_back({in.id, t.bid.valid() || t.ask.valid(), market::FetchError::None, now});
            continue;
        }
        const std::uint8_t ch = missing_channels & std::uint8_t(~market::FinalBars);
        publish_values(in.id, in.symbol(), now, ch ? ch : std::uint8_t(market::Trades | market::SessionBar), hub::FieldOrigin::Snapshot, gen);
        results.push_back({in.id, true, market::FetchError::None, now});
    }
    QMetaObject::invokeMethod(this, [done, results] { done(results); }, Qt::QueuedConnection);
}

void DemoMarket::tick() {
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis minute = (now / 60000) * 60000;
    QHash<InstrumentId, Live> live;
    quint64 gen;
    {
        std::lock_guard lock(mu_);
        live = live_;
        gen = generation_;
    }
    const bool session_due = ticks_++ % 10 == 0;
    const bool minute_done = last_minute_ != 0 && minute > last_minute_;
    for (auto it = live.begin(); it != live.end(); ++it) {
        const auto& l = *it;
        if (l.option) {
            auto t = option_tick(it.key(), l.symbol, now, hub::FieldOrigin::Stream);
            t.generation = gen;
            hub_.publish(hub::OptionTickTopic{it.key()}, t);
            continue;
        }
        std::uint8_t ch = l.channels & std::uint8_t(market::Trades | market::Quotes);
        if (session_due) ch |= l.channels & market::SessionBar;
        publish_values(it.key(), l.symbol, now, ch, hub::FieldOrigin::Stream, gen);
        if (minute_done && (l.channels & market::FinalBars))
            if (auto b = current_bar(l.symbol, now, -1)) {
                hub::LiveBar lb;
                lb.instrument = it.key();
                lb.bar = *b;
                lb.bar.status = 0;
                lb.final = true;
                lb.closed = true;
                lb.provider = "demo";
                lb.generation = gen;
                hub_.publish(hub::LiveBarTopic{it.key()}, lb);
            }
    }
    last_minute_ = minute;
}

// ================================================================ option chains
QString DemoMarket::option_root(const QString& underlying) {
    // OCC roots have at most 6 characters: DEMOETF lists its options under DEMOE.
    return underlying.size() <= 6 ? underlying.toUpper() : underlying.left(5).toUpper();
}

double DemoMarket::reference_price(const QString& sym, Millis now) {
    Model& m = model(sym);
    for (int k = int(m.days.size()) - 1; k >= 0; --k)
        if (m.days[k].reg_end <= now) return m.days[k].daily.c;
    return m.spec.start_price;
}

QVector<double> DemoMarket::strike_list(const QString& underlying, Millis now) {
    const double ref = reference_price(underlying, now);
    const double step = ref < 50 ? 1.0 : ref < 200 ? 2.5 : 5.0;
    QVector<double> out;
    for (double k = std::ceil(ref * 0.7 / step) * step; k <= ref * 1.3 + 1e-9; k += step) out.push_back(std::round(k * 1000) / 1000);
    return out;
}

QVector<QDate> DemoMarket::expiry_list(Millis now) const {
    const QDate today = cal_.trading_date("USOPT", now);
    auto trading = [](QDate d) {  // a holiday Friday moves to the trading day before it
        while (d.dayOfWeek() > Qt::Friday || market::UsCalendar::holiday(d)) d = d.addDays(-1);
        return d;
    };
    QVector<QDate> out;
    QDate f = today;
    while (f.dayOfWeek() != Qt::Friday) f = f.addDays(1);
    for (int w = 0; w < 8; ++w) out.push_back(trading(f.addDays(7 * w)));
    for (int k = 0; k < 4; ++k) {  // the next monthlies (third Fridays)
        QDate m(today.year(), today.month(), 1);
        m = m.addMonths(k);
        while (m.dayOfWeek() != Qt::Friday) m = m.addDays(1);
        out.push_back(trading(m.addDays(14)));
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    QVector<QDate> live;
    for (const auto& d : out)
        if (d >= today) live.push_back(d);
    return live;
}

void DemoMarket::expiries(const Instrument& underlying, quint64 generation, std::function<void(market::ChainSpec)> done) {
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    market::ChainSpec spec;
    spec.provider = "demo";
    spec.feed = "demo";
    spec.generation = generation;
    bool known = false;
    for (const auto& sp : specs()) known = known || sp.code.compare(underlying.symbol(), Qt::CaseInsensitive) == 0;
    if (known) {
        spec.expiries = expiry_list(now);
        spec.strikes = strike_list(underlying.symbol(), now);
        spec.roots.push_back({option_root(underlying.symbol()), 100, true});
        if (underlying.symbol().compare("DEMO2", Qt::CaseInsensitive) == 0) spec.roots.push_back({"DEMO21", 100, false});
    }
    QMetaObject::invokeMethod(this, [done, spec] { done(spec); }, Qt::QueuedConnection);
}

void DemoMarket::contracts(const Instrument& underlying, const QDate& expiry, const QString& root, quint64 generation,
                           std::function<void(market::ChainContracts)> done) {
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    market::ChainContracts r;
    r.generation = generation;
    const QDate yesterday = cal_.trading_date("USOPT", now).addDays(-1);
    for (double k : strike_list(underlying.symbol(), now))
        for (QChar right : {QChar('C'), QChar('P')}) {
            market::symbology::Occ o{root, expiry, right, k};
            market::ChainContract c;
            c.instrument.code = market::symbology::occ_compact(o);
            c.instrument.kind = InstrumentKind::Option;
            c.instrument.exchange = "USOPT";
            c.instrument.expiry = expiry;
            c.instrument.strike = k;
            c.instrument.right = right;
            c.instrument.multiplier = 100;
            c.instrument.option_root = root;
            c.instrument.synthetic = true;
            c.instrument.name = market::symbology::occ_display(o) + " (synthetic)";
            const auto t = option_tick(0, c.instrument.code, now, hub::FieldOrigin::Snapshot);
            c.open_interest = t.open_interest.value;
            c.oi_date = yesterday;
            r.contracts.push_back(c);
        }
    QMetaObject::invokeMethod(this, [done, r] { done(r); }, Qt::QueuedConnection);
}

std::optional<std::pair<double, double>> DemoMarket::bid_ask(const Instrument& in, Millis now) {
    if (in.is_option()) {
        const auto t = option_tick(in.id, in.code, now, hub::FieldOrigin::LocalModel);
        if (!t.bid.valid() || !t.ask.valid()) return std::nullopt;
        return std::pair{t.bid.value, t.ask.value};
    }
    bool known = false;
    for (const auto& sp : specs()) known = known || sp.code == in.code;
    if (!known) return std::nullopt;
    const double price = live_price(in.code, now);
    if (!std::isfinite(price)) return std::nullopt;
    const double tick = price >= 1.0 ? 0.01 : 0.0001;
    const double bid = std::floor(price / tick) * tick;
    return std::pair{bid, bid + tick};
}

hub::OptionTick DemoMarket::option_tick(InstrumentId id, const QString& occ_code, Millis now, hub::FieldOrigin origin) {
    hub::OptionTick t;
    t.instrument = id;
    t.provider = "demo";
    t.snapshot = origin == hub::FieldOrigin::Snapshot;
    const auto occ = market::symbology::parse_occ(occ_code);
    if (!occ) return t;
    QString und;
    for (const auto& sp : specs())
        if (option_root(sp.code) == occ->root || (sp.code == "DEMO2" && occ->root == "DEMO21")) und = sp.code;
    if (und.isEmpty()) return t;
    const Model& m = model(und);
    double spot = live_price(und, now);
    if (!std::isfinite(spot)) spot = reference_price(und, now);
    const double years = std::max(cal_.years_to_expiry(occ->expiry, now), 1.0 / (365.0 * 24 * 60));
    // A smile: volatility rises away from the money, a little more for puts below it.
    const double mny = std::log(occ->strike / spot);
    const double vol = std::clamp(m.spec.annual_vol * (1.0 + 2.0 * mny * mny - 0.3 * mny), 0.05, 3.0);
    market::bs::Inputs in{spot, occ->strike, years, hub::risk_free_rate(hub_.last(hub::OptionModelTopic{})), vol, occ->right == 'C'};
    const auto g = market::bs::greeks(in);
    if (!g) return t;
    const double price = std::max(0.01, g->price);
    const double tick = price < 3.0 ? 0.01 : 0.05;
    const double half = std::max(tick, price * 0.02);
    const double bid = std::max(0.0, std::floor((price - half) / tick) * tick);
    const double ask = std::max(bid + tick, std::ceil((price + half) / tick) * tick);
    // Deterministic per contract: open interest and a daily volume that accrues over the session.
    const std::uint64_t h = hash_str(occ_code);
    const double liquidity = std::exp(-6.0 * mny * mny) * (0.5 + double(h % 1000) / 1000.0);
    double session = 0;
    for (int k = int(m.days.size()) - 1; k >= 0; --k)
        if (m.days[k].reg_start <= now) {
            const auto& d = m.days[k];
            session = std::clamp(double(now - d.reg_start) / double(std::max<Millis>(1, d.reg_end - d.reg_start)), 0.0, 1.0);
            break;
        }
    auto f = [now, origin](double v) { return hub::OptionField{v, now, origin}; };
    auto model = [now](double v) { return hub::OptionField{v, now, hub::FieldOrigin::LocalModel}; };
    t.bid = f(bid);
    t.ask = f(ask);
    t.last = f(std::round(price * 100) / 100);
    t.volume = f(std::floor(4000.0 * liquidity * session));
    t.open_interest = {std::floor(9000.0 * liquidity), now, hub::FieldOrigin::Snapshot};
    t.und_price = f(spot);
    t.iv = model(vol);
    t.delta = model(g->delta);
    t.gamma = model(g->gamma);
    t.theta = model(g->theta_per_day);
    t.vega = model(g->vega_per_point);
    t.model_price = model(g->price);
    // The previous close: the model price at yesterday's close, with the same smile.
    double prev_spot = reference_price(und, now);
    const double prev_years = years + 1.0 / 365.0;
    market::bs::Inputs pin = in;
    pin.spot = prev_spot;
    pin.years = prev_years;
    const double prev = market::bs::price(pin);
    if (std::isfinite(prev)) t.previous_close = {std::round(std::max(0.01, prev) * 100) / 100, now, hub::FieldOrigin::Snapshot};
    return t;
}

// ================================================================ load generator
LoadGenerator::LoadGenerator(hub::DataHub& hub, Config cfg, QObject* parent) : QObject(parent), hub_(hub), cfg_(cfg) {}

LoadGenerator::~LoadGenerator() { stop(); }

void LoadGenerator::start() {
    feed_.start([this](QObject* ctx) {
        auto* t = new QTimer(ctx);
        t->setTimerType(Qt::PreciseTimer);
        t->setInterval(10);
        next_due_ = QDateTime::currentMSecsSinceEpoch() + 10;
        QObject::connect(t, &QTimer::timeout, ctx, [this] { tick(); });
        t->start();
    });
}

void LoadGenerator::stop() { feed_.stop(); }

void LoadGenerator::tick() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    lateness_ = std::max<qint64>(lateness_, now - next_due_);
    next_due_ = now + 10;
    carry_ += cfg_.rate / 100.0;
    const int n = int(carry_);
    carry_ -= n;
    for (int i = 0; i < n; ++i, ++seq_) {
        const int kind = int(seq_ % 10);  // 5 trades, 3 quotes, 2 option ticks in every 10 messages
        if (kind < 5) {
            const InstrumentId id = cfg_.first_id + (seq_ / 2) % cfg_.symbols;
            hub::TradeEvent e;
            e.instrument = id;
            e.price = 100.0 + double(seq_ % 100) / 100.0;
            e.size = 100;
            e.time = QDateTime::currentMSecsSinceEpoch();
            e.provider = "perf";
            hub_.publish(hub::TradeTopic{id}, e);
            ++trades_;
        } else if (kind < 8) {
            const InstrumentId id = cfg_.first_id + (seq_ / 3) % cfg_.symbols;
            hub::QuoteEvent q;
            q.instrument = id;
            q.bid = 99.99;
            q.ask = 100.01;
            q.time = QDateTime::currentMSecsSinceEpoch();
            q.provider = "perf";
            hub_.publish(hub::QuoteTopic{id}, q);
            ++quotes_;
        } else if (cfg_.chain_rows > 0) {
            // Every row in turn (seq_ / 5 would only reach the odd rows: option ticks fall on seq_ % 10 = 8, 9).
            const InstrumentId id = cfg_.first_id + cfg_.symbols + InstrumentId(ticks_ % cfg_.chain_rows);
            hub::OptionTick o;
            o.instrument = id;
            o.bid = {1.0, QDateTime::currentMSecsSinceEpoch(), hub::FieldOrigin::Stream};
            o.ask = {1.1, QDateTime::currentMSecsSinceEpoch(), hub::FieldOrigin::Stream};
            o.provider = "perf";
            hub_.publish(hub::OptionTickTopic{id}, o);
            ++ticks_;
        }
    }
}

// ================================================================ registry entry
namespace {
class DemoInstance final : public market::BrokerInstance {
public:
    explicit DemoInstance(const market::BrokerContext& ctx) : market_(*ctx.hub, *ctx.calendar), broker_(*ctx.hub, DemoBroker::Options{}) {
        broker_.set_market(&market_);
    }
    market::IHistoryProvider* history() override { return &market_; }
    // A paper account with synthetic fills, so the portfolio and the trading UI run offline (Phase 8).
    market::IBrokerAccount* account() override { return &broker_; }
    market::IOrderRouter* router() override { return &broker_; }
    market::ILiveProvider* live() override { return &market_; }
    market::ISymbolProvider* symbols() override { return &market_; }
    market::IOptionChainProvider* chain() override { return &market_; }
    QVector<Instrument> builtin_instruments() override { return market_.instruments(); }
    void start() override { broker_.start(); }  // publishes BrokerStatusTopic{"demo"} with the paper account
    void stop() override {
        broker_.stop();
        market_.stop_feed();
    }
    DemoMarket& market() { return market_; }

private:
    DemoMarket market_;
    DemoBroker broker_;
};
}  // namespace

market::BrokerEntry registry_entry() {
    market::BrokerEntry e;
    e.id = "demo";
    e.name = "Demo (synthetic)";
    e.features = market::History | market::Live | market::Symbols | market::OptionChain | market::Account | market::Orders;
    e.default_rank = 9;
    e.synthetic = true;
    e.market_db_file = store::kDemoMarketDbFile;
    e.configured = [](const market::BrokerSettings&) { return true; };
    e.create = [](const market::BrokerSettings&, const market::BrokerContext& ctx) -> std::unique_ptr<market::BrokerInstance> {
        return std::make_unique<DemoInstance>(ctx);
    };
    e.test = [](const market::BrokerSettings&, std::function<void(bool, QString)> done) { done(true, "The demo needs no connection."); };
    return e;
}

}  // namespace swa::demo
