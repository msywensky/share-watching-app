// SPDX-License-Identifier: Apache-2.0
#include "trades/trade_history.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QPointer>
#include <QTimeZone>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <random>

#include "market/symbology.hpp"
#include "trading/journal.hpp"

namespace swa::trades {

// ================================================================ sources
QVector<orders::FillRow> JournalFillSource::read(qint64 after_id, int limit) { return journal_.read_fills(after_id, limit); }

SyntheticFillSource::SyntheticFillSource(const Env& env, quint32 seed, PriceAt price) {
    // mt19937's raw outputs are fixed by the standard, unlike its distributions, so every platform gets the same fills.
    std::mt19937 rng(seed);
    auto u = [&rng] { return double(rng() >> 8) / double(1u << 24); };  // [0, 1)
    auto pick = [&u](int n) { return std::min(n - 1, int(u() * n)); };
    auto tick = [](double p) { return std::max(0.05, std::round(p * 20) / 20); };
    const Millis now = env.now ? env.now() : now_ms();
    const QDate today = env.trading_date ? env.trading_date(now) : QDate::currentDate();
    auto at = [&env](const QDate& d, int minute) {
        if (env.ny_time) return env.ny_time(d, minute);
        return QDateTime(d, QTime(0, 0), QTimeZone::UTC).toMSecsSinceEpoch() + (qint64(minute) + 5 * 60) * 60000;
    };
    qint64 id = 0;
    int order = 0;
    auto add = [&](const QString& symbol, market::Side side, double qty, double price, Millis t, double commission, double mult) {
        orders::FillRow r;
        r.id = ++id;
        r.source = "execution";
        r.order_ref = QString("synthetic-%1").arg(++order);
        r.exec_id = QString("synthetic-x%1").arg(r.id);
        r.qty = qty;
        r.price = price;
        r.time = t;
        r.account = "DEMO001";
        r.symbol = symbol;
        r.side = side;
        r.broker = "demo";
        r.paper = market::PaperFlag::Paper;
        r.multiplier = mult;
        rows_.push_back(r);
        orders::FillRow c;
        c.id = ++id;
        c.source = "commission";
        c.order_ref = r.order_ref;
        c.exec_id = r.exec_id;
        c.commission = std::round(commission * 100) / 100;
        c.time = t;
        c.account = r.account;
        c.broker = r.broker;
        c.paper = r.paper;
        c.multiplier = mult;
        rows_.push_back(c);
    };
    struct Root {
        const char* root;
        double price;
        bool dailies;  // expiries every day
    };
    static const Root roots[] = {{"SPY", 580, true},  {"QQQ", 495, true},  {"IWM", 220, true},  {"AAPL", 230, false},
                                 {"TSLA", 250, false}, {"NVDA", 140, false}, {"AMD", 160, false}, {"META", 590, false}};
    struct Stock {
        const char* code;
        double price;
    };
    static const Stock stocks[] = {{"DEMO1", 152.40}, {"DEMO2", 418.00}, {"DEMOETF", 265.00}};
    const auto opp = [](market::Side s) { return s == market::Side::Buy ? market::Side::Sell : market::Side::Buy; };

    // The latest session with at least 15 minutes behind it holds the fixed set (0016's chart smoke test).
    const auto trading = [&env](const QDate& d) { return d.dayOfWeek() <= 5 && !(env.holiday && env.holiday(d)); };
    const auto close_of = [&env](const QDate& d) { return env.early_close ? env.early_close(d).value_or(16 * 60) : 16 * 60; };
    for (QDate d = today, stop = today.addDays(-10); d > stop; d = d.addDays(-1))
        if (trading(d) && at(d, 9 * 60 + 45) <= now) {
            showcase_ = d;
            break;
        }

    for (QDate day(today.year() - 2, 1, 1); day <= today; day = day.addDays(1)) {
        if (!trading(day) || day == showcase_) continue;
        const double r = u();
        const int count = r < 0.15 ? 0 : r < 0.40 ? 1 : r < 0.70 ? 2 : r < 0.90 ? 3 : 4;
        int cursor = 9 * 60 + 35 + pick(20);
        const int close_minute = env.early_close ? env.early_close(day).value_or(16 * 60) : 16 * 60;
        for (int k = 0; k < count && cursor < close_minute - 40; ++k) {
            const bool win = u() < 0.64;
            const double size = 0.1 + u() * (win ? 0.7 : 0.6);  // the move, as a share of the entry
            const int hold = 2 + pick(90);
            const int close_at = std::min(close_minute - 5, cursor + hold);
            const Millis t_open = at(day, cursor), t_close = at(day, close_at);
            if (t_close >= now) break;
            if (u() < 0.8) {
                const Root& rt = roots[pick(int(std::size(roots)))];
                const double strike = std::round(rt.price * (1 + (u() - 0.5) * 0.04));
                const QChar right = u() < 0.6 ? QChar('C') : QChar('P');
                QDate expiry = day;
                if (!(rt.dailies && u() < 0.5)) {
                    expiry = day.addDays(1);
                    while (expiry.dayOfWeek() != 5) expiry = expiry.addDays(1);
                }
                const market::symbology::Occ occ{rt.root, expiry, right, strike};
                const QString sym = market::symbology::occ_compact(occ);
                const bool is_long = u() < 0.7;
                const market::Side open_side = is_long ? market::Side::Buy : market::Side::Sell;
                const double entry = tick(0.4 + u() * 4.6);
                const double qty = 1 + pick(10);
                const bool gain_up = is_long == win;  // a long wins when the price rises, a short when it falls
                const double exit = tick(entry * (gain_up ? 1 + size : 1 - size));
                // Some trades scale in or out in two fills.
                if (qty >= 2 && u() < 0.2) {
                    const double first = std::floor(qty / 2);
                    add(sym, open_side, first, entry, t_open, 0.65 * first, 100);
                    add(sym, open_side, qty - first, tick(entry + (u() - 0.5) * 0.3), t_open + (2 + pick(6)) * 60000,
                        0.65 * (qty - first), 100);
                } else {
                    add(sym, open_side, qty, entry, t_open, 0.65 * qty, 100);
                }
                // A few 0DTE longs are left to expire (D3).
                if (expiry == day && is_long && !win && u() < 0.25) {
                    cursor = close_at + 5 + pick(55);
                    continue;
                }
                if (qty >= 2 && u() < 0.25) {
                    const double first = std::ceil(qty / 2);
                    add(sym, opp(open_side), first, tick(exit + (u() - 0.5) * 0.2), t_close - 60000, 0.65 * first, 100);
                    add(sym, opp(open_side), qty - first, exit, t_close, 0.65 * (qty - first), 100);
                } else {
                    add(sym, opp(open_side), qty, exit, t_close, 0.65 * qty, 100);
                }
            } else {
                const Stock& st = stocks[pick(int(std::size(stocks)))];
                const double entry = std::round(st.price * (1 + (u() - 0.5) * 0.06) * 100) / 100;
                const double qty = 10 * (1 + pick(20));
                const double move = (win ? 1 : -1) * (0.002 + u() * 0.013);
                const double exit = std::round(entry * (1 + move) * 100) / 100;
                const double fee = std::max(1.0, 0.005 * qty);
                add(st.code, market::Side::Buy, qty, entry, t_open, fee, 1);
                add(st.code, market::Side::Sell, qty, exit, t_close, fee, 1);
            }
            cursor = close_at + 5 + pick(55);
        }
    }

    // The fixed set, spread over the part of the session that has passed (0016: markers on DEMO1's and DEMO2's charts).
    if (!showcase_.isValid()) return;
    const QDate d = showcase_;
    const Millis open = at(d, 9 * 60 + 30);
    const Millis end = std::min(at(d, close_of(d)), now - 60000);
    auto when = [&](double f) { return open + Millis(double(end - open) * f) / 1000 * 1000; };
    auto stock_px = [&](const QString& sym, Millis t, double fallback) {
        const auto p = price ? price(sym, t) : std::nullopt;
        return std::round((p && std::isfinite(*p) && *p > 0 ? *p : fallback) * 100) / 100;
    };
    auto friday_after = [](QDate x) {
        x = x.addDays(1);
        while (x.dayOfWeek() != 5) x = x.addDays(1);
        return x;
    };
    auto option = [](const QString& root, const QDate& expiry, QChar right, double strike) {
        return market::symbology::occ_compact({root, expiry, right, strike});
    };
    // DEMO1: a stock round trip.
    const double d1 = stock_px("DEMO1", open, 152.40);
    add("DEMO1", market::Side::Buy, 100, stock_px("DEMO1", when(0.10), d1), when(0.10), 1.0, 1);
    add("DEMO1", market::Side::Sell, 100, stock_px("DEMO1", when(0.30), d1), when(0.30), 1.0, 1);
    // An option fill with the underlying's price recorded with it, as the order service records a live fill's (0016 C1):
    // the demo's own price at the fill, basis "last", so the chart's hover card shows one.
    auto add_option = [&](const QString& symbol, const QString& underlying, market::Side side, double qty, double px, Millis t) {
        add(symbol, side, qty, px, t, 0.65 * qty, 100);
        const auto p = price ? price(underlying, t) : std::nullopt;
        if (!p || !std::isfinite(*p) || *p <= 0) return;
        auto& r = rows_[rows_.size() - 2];  // the execution row add() just wrote, before its commission row
        r.underlying_px = std::round(*p * 100) / 100;
        r.underlying_basis = "last";
        r.underlying_at = t;
    };
    // DEMO1: a 0DTE call bought in one fill and sold in two (the chart's fan of lines).
    const QString call = option("DEMO1", d, 'C', std::round(d1));
    add_option(call, "DEMO1", market::Side::Buy, 4, 1.20, when(0.20));
    add_option(call, "DEMO1", market::Side::Sell, 2, 1.65, when(0.45));
    add_option(call, "DEMO1", market::Side::Sell, 2, 0.95, when(0.60));
    // DEMO1: a short put (bullish: below the bars), bought back.
    const QString put = option("DEMO1", friday_after(d), 'P', std::round(d1) - 5);
    add_option(put, "DEMO1", market::Side::Sell, 2, 0.80, when(0.50));
    add_option(put, "DEMO1", market::Side::Buy, 2, 0.45, when(0.80));
    // DEMO2: an open stock position and an open call.
    const double d2 = stock_px("DEMO2", open, 418.00);
    add("DEMO2", market::Side::Buy, 50, stock_px("DEMO2", when(0.40), d2), when(0.40), 1.0, 1);
    add_option(option("DEMO2", friday_after(d), 'C', std::round(d2 / 5) * 5), "DEMO2", market::Side::Buy, 3, 2.10, when(0.70));
}

QVector<orders::FillRow> SyntheticFillSource::read(qint64 after_id, int limit) {
    QVector<orders::FillRow> out;
    auto it = std::upper_bound(rows_.cbegin(), rows_.cend(), after_id, [](qint64 id, const orders::FillRow& r) { return id < r.id; });
    for (; it != rows_.cend() && out.size() < limit; ++it) out.push_back(*it);
    return out;
}

// ================================================================ service
struct TradeHistoryService::InstrumentCache {
    std::mutex m;
    QHash<QString, std::optional<InstrumentInfo>> map;
};

TradeHistoryService::TradeHistoryService(std::unique_ptr<FillSource> source, Env env, hub::DataHub* hub, QObject* parent)
    : QObject(parent), source_(std::move(source)), env_(std::move(env)), hub_(hub), instruments_(std::make_shared<InstrumentCache>()) {
    setProperty("swaLiveUser", "Trade history");
    clock_.setSingleShot(true);
    connect(&clock_, &QTimer::timeout, this, &TradeHistoryService::on_clock);
}

TradeHistoryService::~TradeHistoryService() {
    // A worker's Env reaches the calendar and the stores, which main.cpp destroys after this service.
    if (work_.isValid()) work_.waitForFinished();
}

void TradeHistoryService::set_env(Env env) {
    env_ = std::move(env);
    instruments_ = std::make_shared<InstrumentCache>();
    if (loaded_) rebuild(true);
}

void TradeHistoryService::set_include_demo(bool on) {
    if (include_demo_ == on) return;
    include_demo_ = on;
    if (loaded_) rebuild(true);
}

QDate TradeHistoryService::today() const {
    const Millis now = env_.now ? env_.now() : now_ms();
    return env_.trading_date ? env_.trading_date(now) : QDateTime::fromMSecsSinceEpoch(now, QTimeZone::UTC).date();
}

QDate TradeHistoryService::through() const {
    const QDate d = today();
    const QDate lands = fill_date(env_.now ? env_.now() : now_ms(), env_);
    return lands.isValid() && lands > d && lands.year() == d.year() ? lands : d;
}

QVector<Timeframe> TradeHistoryService::timeframes() const {
    auto out = trades::timeframes(today());
    if (!out.isEmpty() && out[0].ytd) out[0].to = through();
    return out;
}

void TradeHistoryService::on_instruments_changed() {
    instruments_ = std::make_shared<InstrumentCache>();
    if (!loaded_) return;
    if (active()) rebuild(true);
    else stale_ = true;
}

TradeHistoryService::Lease TradeHistoryService::lease() {
    if (++leases_ == 1) activate(true);
    return Lease(this);
}

void TradeHistoryService::Lease::release() {
    if (auto* s = svc_.data()) {
        svc_ = nullptr;
        if (--s->leases_ == 0) s->activate(false);
    }
}

void TradeHistoryService::activate(bool on) {
    if (!on) {
        position_subs_.clear();
        watched_brokers_.clear();
        return;
    }
    // What changed while nobody looked is built whole, and every chart draws it again.
    if (dirty_ || stale_) pending_.full = true;
    if (!loaded_ || dirty_) schedule_read();
    else if (stale_) rebuild(true);
    watch_positions();
}

void TradeHistoryService::on_executions_changed() {
    dirty_ = true;
    if (active()) schedule_read();
}

void TradeHistoryService::refresh() {
    instruments_ = std::make_shared<InstrumentCache>();
    rows_.clear();
    row_count_ = 0;
    accounts_seen_.clear();
    answers_.clear();
    pending_.full = true;
    watermark_ = 0;
    loaded_ = false;
    dirty_ = true;
    if (active()) schedule_read();
}

std::optional<Millis> TradeHistoryService::history_start(const QString& broker, const QString& account) const {
    return env_.history_start ? env_.history_start(broker, account) : std::nullopt;
}

void TradeHistoryService::reload_settings() {
    if (!loaded_) return;
    if (active()) rebuild(true);
    else stale_ = true;
}

void TradeHistoryService::schedule_read() {
    // One read per event-loop turn, however many signals asked for it.
    if (read_scheduled_) return;
    read_scheduled_ = true;
    QPointer<TradeHistoryService> self(this);
    QTimer::singleShot(0, this, [self] {
        if (self) self->read_step();
    });
}

void TradeHistoryService::read_step() {
    read_scheduled_ = false;
    if (!reading_) {
        reading_ = true;
        dirty_ = false;  // what is written from here on arrives in this read or sets it again
        Q_EMIT reading_changed(true);
    }
    QElapsedTimer clock;
    clock.start();
    const auto part = source_->read(watermark_, chunk_);
    longest_read_ms_ = std::max(longest_read_ms_, clock.elapsed());
    const qint64 read_us = clock.nsecsElapsed() / 1000;
    ++reads_;
    if (!part.isEmpty()) {
        for (const auto& r : part) {
            rows_[r.broker].push_back(r);
            pending_.brokers.insert(r.broker);
            if (!r.broker.isEmpty() && r.source == "execution") accounts_seen_[r.broker].insert(r.account);
        }
        row_count_ += int(part.size());
        watermark_ = part.back().id;
    }
    // A full chunk: there may be more. The next one runs on the next turn, so the app stays responsive between chunks.
    if (part.size() >= chunk_) {
        schedule_read();
        return;
    }
    reading_ = false;
    loaded_ = true;
    Q_EMIT reading_changed(false);
    cost_.read = read_us;
    rebuild(false);
    // An execution signalled while this read ran, and not covered by it, asks again.
    if (dirty_ && active()) schedule_read();
}

TradeHistoryService::Built TradeHistoryService::compute(Job job) {
    Built b;
    b.generation = job.generation;
    b.now = job.now;
    b.full = job.scope.full;
    if (b.full) {
        b.derived = rebuild_all(job.rows, job.env, job.include_demo, &b.cost);
    } else {
        b.derived = std::move(job.derived);
        b.underlyings = rebuild_brokers(b.derived, job.rows, job.scope.brokers, job.env, job.include_demo, &b.cost);
    }
    b.missing = std::move(*job.missing);
    return b;
}

Env TradeHistoryService::rebuild_env(Millis now) {
    Env e = env_;
    e.now = [now] { return now; };
    // GUI-thread functions, resolved here for every broker and account the rows name. An account's paper flag is known only
    // from its login on, and a rate or a history start may have been changed: that broker's rows are then normalised again.
    for (auto it = accounts_seen_.cbegin(); it != accounts_seen_.cend(); ++it) {
        const QString& broker = it.key();
        Answers a;
        if (env_.reports_commission) a.reports_commission = env_.reports_commission(broker);
        if (env_.fee_rate) a.rate = env_.fee_rate(broker);
        for (const auto& account : *it) {
            Answers::Of of;
            if (env_.paper_of) of.paper = env_.paper_of(broker, account);
            if (env_.history_start) of.start = env_.history_start(broker, account);
            a.accounts.insert(account, of);
        }
        auto& last = answers_[broker];
        if (last == a) continue;
        last = std::move(a);
        pending_.brokers.insert(broker);
    }
    e.paper_of = [all = answers_](const QString& b, const QString& a) { return all.value(b).accounts.value(a).paper; };
    e.reports_commission = [all = answers_](const QString& b) { return all.value(b).reports_commission; };
    e.fee_rate = [all = answers_](const QString& b) { return all.value(b).rate; };
    e.history_start = [all = answers_](const QString& b, const QString& a) { return all.value(b).accounts.value(a).start; };
    if (env_.instrument)
        e.instrument = [cache = instruments_, lookup = env_.instrument](const QString& symbol) -> std::optional<InstrumentInfo> {
            {
                std::lock_guard lock(cache->m);
                auto it = cache->map.constFind(symbol);
                if (it != cache->map.constEnd()) return *it;
            }
            const auto info = lookup(symbol);  // outside the lock: it reads the store
            std::lock_guard lock(cache->m);
            cache->map.insert(symbol, info);
            return info;
        };
    return e;
}

void TradeHistoryService::rebuild(bool full) {
    ++generation_;
    // A change marked while no lease was held (stale_) is covered by this rebuild too, also when a read that was already
    // scheduled then asks for a partial one.
    pending_.full |= full || stale_;
    stale_ = false;
    // One worker at a time: a rebuild asked for while one runs starts when it lands.
    if (!worker_busy_) start_rebuild();
}

void TradeHistoryService::start_rebuild() {
    const Millis now = env_.now ? env_.now() : now_ms();
    // The clock's timer is due but hasn't run: options have expired in contracts no new row touches.
    if (next_clock_ > 0 && now >= next_clock_) pending_.full = true;
    // An expired option was valued without its underlying's close, which is in the price cache now.
    if (!pending_.full && env_.close_on)
        pending_.full = std::any_of(missing_closes_.cbegin(), missing_closes_.cend(),
                                    [this](const auto& c) { return env_.close_on(c.first, c.second).has_value(); });
    QElapsedTimer t;
    t.start();
    Job job;
    job.env = rebuild_env(now);
    job.missing = std::make_shared<Closes>();
    if (env_.close_on)
        job.env.close_on = [ask = env_.close_on, missing = job.missing, from = today().addDays(-7)](const QString& s, const QDate& d) {
            const auto close = ask(s, d);
            if (!close && d >= from) missing->insert({s, d});
            return close;
        };
    cost_.env = t.nsecsElapsed() / 1000;
    running_ = std::exchange(pending_, {});
    job.generation = generation_;
    job.now = now;
    job.scope = running_;
    job.include_demo = include_demo_;
    job.rows = rows_;
    qsizetype size = running_.full ? row_count_ : 0;
    if (!running_.full)
        for (const auto& b : std::as_const(running_.brokers)) size += rows_.value(b).size();
    cost_.worker = size >= worker_rows_;
    if (!cost_.worker) {
        if (!job.scope.full) job.derived = std::move(derived_);  // changed in place
        apply(compute(std::move(job)));
        return;
    }
    // A large part of the journal: the work runs on a worker over copies, and the result returns to this thread. The
    // previous result stays shown meanwhile.
    if (!job.scope.full) job.derived = derived_;
    worker_busy_ = true;
    work_ = QtConcurrent::run([job = std::move(job)]() mutable { return compute(std::move(job)); });
    work_.then(this, [this](Built b) {
        worker_busy_ = false;
        if (b.generation == generation_) {
            apply(std::move(b));
            return;
        }
        // The rows or settings moved on meanwhile: the result is dropped, and what it covered is built with them.
        pending_.add(std::exchange(running_, {}));
        if (loaded_) start_rebuild();  // else a refresh is reading: its end rebuilds
    });
}

void TradeHistoryService::apply(Built b) {
    QElapsedTimer t;
    t.start();
    static_cast<RebuildCost&>(cost_) = b.cost;
    cost_.full = b.full;
    built_ = true;
    applied_generation_ = b.generation;
    if (b.full) {
        all_changed_ = b.generation;
        underlying_changed_.clear();
        missing_closes_ = std::move(b.missing);
    } else {
        missing_closes_ += b.missing;
        for (const auto& u : std::as_const(b.underlyings)) underlying_changed_.insert(u, b.generation);
    }
    derived_ = std::move(b.derived);
    last_rebuild_ms_ = b.cost.total / 1000;
    cache_.clear();
    log_new_skips();
    if (active()) watch_positions();
    arm_clock(b.now);
    cost_.apply = t.nsecsElapsed() / 1000;
    t.restart();
    Q_EMIT changed();
    cost_.listeners = t.nsecsElapsed() / 1000;
}

void TradeHistoryService::log_new_skips() {
    QStringList other, dups;
    int no_broker = 0, malformed = 0;
    for (const auto& s : derived_.normalised.skipped) {
        if (logged_.contains(s.id)) continue;
        logged_.insert(s.id);
        switch (s.reason) {
        case Skipped::Reason::OtherInstrument: other << s.symbol; break;
        case Skipped::Reason::NoBroker: ++no_broker; break;
        case Skipped::Reason::Malformed: ++malformed; break;
        }
    }
    for (qint64 id : derived_.normalised.duplicates)
        if (!logged_.contains(id)) {
            logged_.insert(id);
            dups << QString::number(id);
        }
    if (!other.isEmpty()) {
        other.removeDuplicates();
        qInfo().noquote() << "Trade history: skipped" << other.size()
                          << "symbol(s) that are neither a US stock or ETF the master knows nor an option (D15):" << other.mid(0, 20).join(", ");
    }
    if (no_broker) qInfo().noquote() << "Trade history: skipped" << no_broker << "execution(s) whose broker the journal doesn't name";
    if (malformed) qInfo().noquote() << "Trade history: skipped" << malformed << "unreadable execution row(s)";
    if (!dups.isEmpty())
        qInfo().noquote() << "Trade history: counted" << dups.size() << "execution(s) once that repeat another under a second id (events"
                          << dups.mid(0, 20).join(", ") + ")";
}

void TradeHistoryService::arm_clock(Millis from) {
    // The next regular close today (options expiring today close, D3), else the next New York midnight (YTD and the date).
    // From the result's time: a close passed while a worker ran is still to come for it.
    const Millis now = env_.now ? env_.now() : now_ms();
    const QDate d = env_.trading_date ? env_.trading_date(from) : QDateTime::fromMSecsSinceEpoch(from, QTimeZone::UTC).date();
    auto ny = [this](const QDate& date, int minute) {
        if (env_.ny_time) return env_.ny_time(date, minute);
        return QDateTime(date, QTime(0, 0), QTimeZone::UTC).toMSecsSinceEpoch() + (qint64(minute) + 5 * 60) * 60000;
    };
    const int close_min = env_.early_close ? env_.early_close(d).value_or(16 * 60) : 16 * 60;
    const Millis close_t = ny(d, close_min);
    next_clock_ = from < close_t ? close_t : ny(d.addDays(1), 0);
    clock_.start(int(std::clamp<Millis>(next_clock_ - now + 1000, 1000, 24LL * 3600 * 1000)));
}

void TradeHistoryService::on_clock() {
    instruments_ = std::make_shared<InstrumentCache>();  // the master refreshes daily
    if (loaded_) {
        if (active()) rebuild(true);
        else stale_ = true;
    }
    arm_clock(env_.now ? env_.now() : now_ms());
}

void TradeHistoryService::watch_positions() {
    if (!hub_ || source_->synthetic()) return;
    QSet<QString> brokers;
    for (const auto& a : std::as_const(derived_.accounts)) brokers.insert(a.broker);
    for (const auto& b : brokers) {
        if (watched_brokers_.contains(b)) continue;
        watched_brokers_.insert(b);
        position_subs_.push_back(hub_->subscribe(market::PositionsTopic{b}, this, [this](const market::PositionList&) {
            Q_EMIT completeness_changed();
        }));
    }
}

Completeness TradeHistoryService::completeness(const QString& broker, const QString& account) const {
    QHash<QString, market::PositionList> lists;
    // Synthetic fills (--demo-trade-history) aren't the demo broker's: its positions can't be compared with them.
    if (hub_ && !source_->synthetic())
        if (auto l = hub_->last(market::PositionsTopic{broker})) lists.insert(broker, *l);
    // A complete list speaks for the accounts of the broker's current login only.
    auto on_login = [this](const QString& b, const QString& a) {
        return !env_.paper_of || env_.paper_of(b, a) != market::PaperFlag::Unknown;
    };
    int skipped = 0;  // this account's, and those no broker is known for
    for (const auto& s : derived_.normalised.skipped)
        if (s.broker.isEmpty() || (s.broker == broker && s.account == account)) ++skipped;
    return trades::completeness(derived_.trades.open, lists, skipped, on_login, broker, account, derived_.trades.closed);
}

namespace {
QString selection_key(const Selection& s) {
    return QStringList{s.from.toString(Qt::ISODate), s.to.toString(Qt::ISODate), QString::number(s.month), s.broker, s.account,
                       s.underlying, QString::number(int(s.kind))}
        .join(QChar(0x1f));
}
}  // namespace

TradeHistoryService::Results TradeHistoryService::results(const Selection& s) const {
    const QString key = selection_key(s);
    auto it = cache_.constFind(key);
    if (it != cache_.constEnd()) return *it;
    Results r;
    r.summary = summarise(derived_.trades.closed, s);
    r.curve = cumulative(derived_.trades.closed, s);
    r.tickers = by_ticker(derived_.trades.closed, s);
    r.calls_puts = trades::calls_puts(derived_.trades.closed, s);
    r.underlyings = underlyings(derived_.trades.closed, s);
    r.latest_month = latest_month(derived_.trades.closed, s);
    return *cache_.insert(key, r);
}

MonthGrid TradeHistoryService::month_grid(const Selection& s, int year, int month) const {
    return trades::month_grid(derived_.trades.closed, s, year, month, env_);
}

QVector<Trade> TradeHistoryService::closing_between(const Selection& s, const QDate& from, const QDate& to) const {
    return trades::closing_between(derived_.trades.closed, s, from, to);
}

}  // namespace swa::trades
