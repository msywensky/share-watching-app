// SPDX-License-Identifier: Apache-2.0
// The trade history's partial rebuild (DE8, decision 0021): after any batch of new rows it gives what a full rebuild gives,
// and the service falls back to a full one where a part isn't enough. Synthetic only.
#include "trades_rig.hpp"

#include <QThread>

#include <atomic>
#include <random>

#include "trades/chart_trades.hpp"
#include "trades/rebuild.hpp"

using namespace swa_test;
using trades::Derived;
using trades::TradeHistoryService;

namespace {

// Random fill rows as the journal may hold them: three brokers and a row without one, two accounts each, stocks, options (of
// which some expire), an unknown symbol, malformed rows, corrections and commissions (late, before their execution, and under
// another account), one fill under two exec ids, exec ids shared between brokers, and few distinct times, so many trades
// open and close at the same one.
struct RandomRows {
    TradesRig& r;
    std::mt19937 rng;
    QVector<FillRow> execs;
    explicit RandomRows(TradesRig& rig, quint32 seed) : r(rig), rng(seed) {}
    int pick(int n) { return int(rng() % quint32(n)); }

    void add(FillRow x) {
        x.id = r.next_id++;
        if (x.exec_id.isEmpty()) x.exec_id = QString("x%1").arg(pick(12) == 0 ? pick(int(x.id)) : int(x.id));
        r.rows.push_back(x);
    }
    void step() {
        static const QStringList symbols{"AAPL", "TSLA", "SPY", "AAPL261016C00260000", "AAPL261019P00250000", "SPY261016C00582000",
                                         "SPY261120P00570000", "SPXW261016C05800000", "AAPL1261120C00100000", "EURUSD"};
        const int what = pick(20);
        if (what < 13 || execs.isEmpty()) {
            FillRow x;
            x.source = "execution";
            x.broker = QStringList{"ib", "alpaca", "demo", "ib", ""}[pick(5)];
            x.account = pick(2) ? "A1" : "A2";
            x.order_ref = QString("o%1").arg(r.next_id);
            x.symbol = symbols[pick(int(symbols.size()))];
            x.side = pick(2) ? market::Side::Buy : market::Side::Sell;
            x.qty = pick(40) == 0 ? 0 : 1 + pick(3);
            x.price = 1 + pick(8) * 0.25;
            x.time = r.ny(2026, 10, 14 + pick(3), 10 + pick(4));
            if (pick(6) == 0) x.paper = pick(2) ? market::PaperFlag::Paper : market::PaperFlag::Live;
            if (pick(3) == 0) x.cum_qty = x.qty;
            if (pick(4) == 0) x.multiplier = 100;
            if (pick(3) == 0) {
                x.underlying_px = 250 + pick(20);
                x.underlying_basis = "mid";
                x.underlying_at = x.time;
            }
            if (pick(10) == 0) {  // its commission first
                FillRow c = x;
                c.source = "commission";
                c.exec_id = QString("x%1").arg(r.next_id + 1);
                c.commission = 0.5;
                add(c);
                x.exec_id = c.exec_id;
            }
            add(x);
            execs.push_back(r.rows.back());
            return;
        }
        FillRow x = execs[pick(int(execs.size()))];
        if (pick(4) == 0) x.account = x.account == "A1" ? "A2" : "A1";
        if (pick(12) == 0) x.broker.clear();
        if (what < 16) {
            x.source = "commission";
            x.commission = 0.25 * (1 + pick(8));
            add(x);
        } else if (what < 18) {
            x.corrects = x.exec_id;
            x.exec_id.clear();
            x.price += 0.25;
            x.underlying_px.reset();
            add(x);
            execs.push_back(r.rows.back());
        } else {  // the same fill under a second id
            x.exec_id.clear();
            x.cum_qty = x.qty;
            add(x);
            add(x);
        }
    }
};

trades::RowsByBroker by_broker(const QVector<FillRow>& rows) {
    trades::RowsByBroker out;
    for (const auto& r : rows) out[r.broker].push_back(r);
    return out;
}

QSet<QString> brokers_of(const QVector<FillRow>& rows, qsizetype from) {
    QSet<QString> out;
    for (auto i = from; i < rows.size(); ++i) out.insert(rows[i].broker);
    return out;
}

// The engine's own functions over every row, with no parts.
Derived whole(const QVector<FillRow>& rows, const trades::Env& env) {
    Derived d;
    d.normalised = trades::normalise(rows, env);
    d.accounts = trades::accounts(d.normalised.fills, env.is_demo);
    trades::apply_history_start(d.normalised, env);
    d.trades = trades::build_trades(d.normalised.fills, env);
    return d;
}

bool same(const Derived& a, const Derived& b) {
    CHECK(a.normalised.fills == b.normalised.fills);
    CHECK(a.normalised.skipped == b.normalised.skipped);
    CHECK(a.normalised.duplicates == b.normalised.duplicates);
    CHECK(a.normalised.corrected == b.normalised.corrected);
    CHECK(a.normalised.before_start == b.normalised.before_start);
    CHECK(a.trades.closed == b.trades.closed);
    CHECK(a.trades.open == b.trades.open);
    CHECK(a.accounts == b.accounts);
    return a.normalised == b.normalised && a.trades == b.trades && a.accounts == b.accounts;
}

Derived shown(const TradeHistoryService& s) {
    Derived d;
    d.normalised.fills = s.fills();
    d.trades = s.trades();
    d.accounts = s.accounts();
    return d;
}

// The service against the engine over the same rows: what it shows.
bool shows(const TradeHistoryService& s, const TradesRig& r) {
    const auto all = whole(r.rows, r.env());
    CHECK(s.fills() == all.normalised.fills);
    CHECK(s.trades().closed == all.trades.closed);
    CHECK(s.trades().open == all.trades.open);
    CHECK(s.accounts() == all.accounts);
    CHECK(s.skipped() == all.normalised.skipped.size());
    CHECK(s.before_start() == all.normalised.before_start);
    return s.fills() == all.normalised.fills && s.trades() == all.trades && s.accounts() == all.accounts;
}

// RowsSource, with a call before the next read.
struct HookedSource final : trades::FillSource {
    RowsSource rows;
    std::function<void()>& before;
    HookedSource(const QVector<FillRow>* r, std::function<void()>& f) : rows(r), before(f) {}
    QVector<FillRow> read(qint64 after_id, int limit) override {
        if (const auto f = std::exchange(before, {})) f();
        return rows.read(after_id, limit);
    }
};

struct RowsRig : TradesRig {
    std::function<void()> before_read;
    std::unique_ptr<TradeHistoryService> svc;
    TradeHistoryService::Lease lease;
    std::atomic<bool> hold{false};  // a worker waits in its first date lookup while set
    ~RowsRig() { hold = false; }
    void start() {
        auto e = env();
        e.trading_date = [this, date = e.trading_date, gui = QThread::currentThread()](Millis t) {
            while (hold && QThread::currentThread() != gui) QThread::msleep(1);
            return date(t);
        };
        svc = std::make_unique<TradeHistoryService>(std::make_unique<HookedSource>(&rows, before_read), std::move(e));
        lease = svc->lease();
        REQUIRE(settle());
    }
    bool settle() {
        return wait_until([this] { return svc->row_count() == rows.size() && !svc->reading() && !svc->rebuilding() &&
                                          svc->applied_generation() == svc->generation(); }, 5000);
    }
    // Tells the service of the rows added since, and waits for them.
    void read() {
        svc->on_executions_changed();
        REQUIRE(settle());
    }
};

}  // namespace

TEST_CASE("after every batch of rows a partial rebuild gives what a full one gives", "[trades][rebuild]") {
    int corrected = 0, dups = 0, skips = 0, ties = 0, expired = 0, left_out = 0, exercised = 0, settled = 0;
    // Seeds 1 to 40; SWA_REBUILD_SEED and SWA_REBUILD_SEEDS (at least 40) name others. DE8 ran 1 to 1,000.
    const quint32 first = std::max(1, qEnvironmentVariableIntValue("SWA_REBUILD_SEED"));
    const quint32 count = std::max(40, qEnvironmentVariableIntValue("SWA_REBUILD_SEEDS"));
    for (quint32 seed = first; seed < first + count; ++seed) {
        CAPTURE(seed);
        TradesRig r;
        r.now = r.ny(2026, 10, 16, seed % 2 ? 20 : 12);  // after or before the 16 October expiry's close
        r.login = {{"ib/A1", market::PaperFlag::Live}, {"ib/A2", market::PaperFlag::Paper}, {"alpaca/A1", market::PaperFlag::Paper}};
        r.rates["alpaca"] = trades::FeeRate{0.65, 0.01};
        if (seed % 4) r.closes = {{"SPX 2026-10-16", 5812.5}, {"AAPL 2026-10-16", 262.0}};  // both calls in the money
        if (seed % 3 == 0)
            r.stores.user->set_setting(trades::history_start_key("ib", "A2"), QString::number(r.ny(2026, 10, 15, 0)));
        RandomRows make(r, seed);
        const auto env = r.env();
        for (int i = 0; i < 30; ++i) make.step();
        Derived part = trades::rebuild_all(by_broker(r.rows), env, false);
        REQUIRE(same(part, whole(r.rows, env)));
        for (int batch = 0; batch < 25; ++batch) {
            CAPTURE(batch);
            const auto from = r.rows.size();
            for (int n = 1 + make.pick(5); n > 0; --n) make.step();
            const auto before = part.trades;
            const auto rows = by_broker(r.rows);
            const auto touched = trades::rebuild_brokers(part, rows, brokers_of(r.rows, from), env, false);
            const auto full = trades::rebuild_all(rows, env, false);
            REQUIRE(same(part, full));
            REQUIRE(same(part, whole(r.rows, env)));
            for (auto it = full.parts.cbegin(); it != full.parts.cend(); ++it) {
                REQUIRE(part.parts.contains(it.key()));
                CHECK(part.parts[it.key()].normalised == it->normalised);
                CHECK(part.parts[it.key()].accounts == it->accounts);
            }
            // An underlying not named has the trades it had.
            auto on = [](const trades::Trades& t, const QString& u) {
                QVector<trades::Trade> out;
                for (const auto* l : {&t.closed, &t.open})
                    for (const auto& x : *l)
                        if (x.underlying.toUpper() == u) out.push_back(x);
                return out;
            };
            for (const char* u : {"AAPL", "TSLA", "SPY", "SPX"})
                if (!touched.contains(u)) CHECK(on(before, u) == on(part.trades, u));
        }
        corrected += part.normalised.corrected;
        dups += int(part.normalised.duplicates.size());
        skips += int(part.normalised.skipped.size());
        left_out += part.normalised.before_start;
        const auto& c = part.trades.closed;
        for (int i = 1; i < c.size(); ++i) ties += c[i].close_time == c[i - 1].close_time && c[i].open_time == c[i - 1].open_time;
        for (const auto& t : c) {
            expired += t.expired;
            exercised += t.check == trades::Trade::Check::MayBeExercised;
            settled += t.expired && t.root == "SPXW" && t.check == trades::Trade::Check::None;
        }
    }
    // The batches held what they are for.
    CHECK(corrected > 100);
    CHECK(dups > 100);
    CHECK(skips > 100);
    CHECK(ties > 40);
    CHECK(expired > 20);
    CHECK(exercised > 5);
    CHECK(settled > 5);
    CHECK(left_out > 20);
}

TEST_CASE("a correction and a commission join their execution under another account, and never another broker's",
          "[trades][rebuild]") {
    TradesRig r;
    r.reports["alpaca"] = true;
    r.buy("AAPL", 10, 100, r.ny(2026, 10, 15, 10), std::nullopt, "DU1", "ib").exec_id = "same";
    r.buy("AAPL", 10, 100, r.ny(2026, 10, 15, 10), std::nullopt, "PA1", "alpaca").exec_id = "same";
    const auto env = r.env();
    Derived d = trades::rebuild_all(by_broker(r.rows), env, false);
    auto& c = r.buy("AAPL", 10, 0, r.ny(2026, 10, 15, 10), std::nullopt, "DU2", "ib");
    c.source = "commission";
    c.exec_id = "same";
    c.commission = 1.25;
    CHECK(trades::rebuild_brokers(d, by_broker(r.rows), {"ib"}, env, false) == QSet<QString>{"AAPL"});
    REQUIRE(d.normalised.fills.size() == 2);
    CHECK(d.normalised.fills[0].fee == Catch::Approx(1.25));
    CHECK(d.normalised.fills[1].fee_state == trades::FeeState::Pending);
    r.buy("AAPL", 10, 101, r.ny(2026, 10, 15, 10), std::nullopt, "DU2", "ib").corrects = "same";
    trades::rebuild_brokers(d, by_broker(r.rows), {"ib"}, env, false);
    REQUIRE(d.normalised.fills.size() == 2);
    CHECK(d.normalised.corrected == 1);
    CHECK(d.normalised.fills[0].broker == "alpaca");
    CHECK(d.normalised.fills[1].price == Catch::Approx(101));
    CHECK(same(d, whole(r.rows, env)));
}

TEST_CASE("the synthetic history read in parts gives what it gives whole", "[trades][rebuild]") {
    TradesRig r;
    r.now = r.ny(2026, 12, 14, 12);
    for (const char* s : {"DEMO1", "DEMO2"}) r.master.insert(s, {InstrumentKind::Stock, 1, {}});
    trades::SyntheticFillSource source(r.env());
    r.rows = source.read(0, 1 << 30);
    REQUIRE(r.rows.size() > 1000);
    const auto env = r.env();
    std::mt19937 rng(7);
    QVector<FillRow> rows = r.rows.mid(0, r.rows.size() * 9 / 10);
    Derived part = trades::rebuild_all(by_broker(rows), env, true);
    while (rows.size() < r.rows.size()) {
        const auto from = rows.size();
        rows += r.rows.mid(from, 1 + rng() % 9);
        trades::rebuild_brokers(part, by_broker(rows), brokers_of(rows, from), env, true);
        const auto full = trades::rebuild_all(by_broker(rows), env, true);
        REQUIRE((part.normalised == full.normalised && part.trades == full.trades && part.accounts == full.accounts));
    }
    CHECK(part.trades.closed.size() > 300);
}

TEST_CASE("the service shows the same after partial rebuilds as after a full one, on either thread", "[trades][service][rebuild]") {
    for (const int worker_rows : {1 << 30, 0, 60}) {
        CAPTURE(worker_rows);
        RowsRig r;
        r.now = r.ny(2026, 10, 16, 12);
        r.rates["alpaca"] = trades::FeeRate{0.65, 0.01};
        RandomRows make(r, 99);
        for (int i = 0; i < 80; ++i) make.step();
        r.start();
        CHECK(r.svc->last_cost().full);
        r.svc->set_worker_rows(worker_rows);
        for (int batch = 0; batch < 25; ++batch) {
            CAPTURE(batch);
            for (int n = 1 + make.pick(4); n > 0; --n) make.step();
            // Another answer from the Env, with no word to the service: the broker's rows count again.
            if (batch == 8) r.login["ib/A1"] = market::PaperFlag::Paper;
            if (batch == 12) r.rates["alpaca"] = trades::FeeRate{1.0, 0.02};
            if (batch == 16) r.stores.user->set_setting(trades::history_start_key("ib", "A1"), QString::number(r.ny(2026, 10, 15, 0)));
            r.read();
            CHECK_FALSE(r.svc->last_cost().full);
            REQUIRE(shows(*r.svc, r));
        }
        const auto part = shown(*r.svc);
        r.svc->refresh();
        REQUIRE(r.settle());
        CHECK(r.svc->last_cost().full);
        CHECK(same(part, shown(*r.svc)));
    }
}

TEST_CASE("rows that arrive while a worker rebuilds are in the next result, with what the dropped one covered",
          "[trades][service][rebuild]") {
    RowsRig r;
    r.buy("AAPL", 100, 200, r.ny(2026, 10, 15, 10));
    r.start();
    r.svc->set_worker_rows(0);
    const auto fill = [&](const QString& symbol, const QString& broker) {
        r.buy(symbol, 1, 10, r.ny(2026, 10, 15, 11), 0.0, "A1", broker);
        r.svc->on_executions_changed();
    };
    // The first worker is still out when the second broker's row is read.
    r.hold = true;
    fill("TSLA", "ib");
    REQUIRE(wait_until([&] { return r.svc->rebuilding(); }, 2000));
    fill("SPY", "alpaca");
    REQUIRE(wait_until([&] { return r.svc->row_count() == r.rows.size() && !r.svc->reading(); }, 2000));
    CHECK(r.svc->trades().open.size() == 1);
    r.hold = false;
    REQUIRE(r.settle());
    CHECK(r.svc->trades().open.size() == 3);
    CHECK_FALSE(r.svc->last_cost().full);
    CHECK(shows(*r.svc, r));
    // A worker that lands between two chunks of a read: the first chunk's broker isn't forgotten.
    r.hold = true;
    fill("MSFT", "ib");
    REQUIRE(wait_until([&] { return r.svc->rebuilding(); }, 2000));
    r.svc->set_chunk(2);  // two of these six rows a turn
    r.before_read = [&] {  // the first chunk: the worker's result is then in the event loop before the second
        r.hold = false;
        QThread::msleep(250);
    };
    bool between = false;
    const auto c = QObject::connect(r.svc.get(), &TradeHistoryService::changed, [&] { between |= r.svc->reading(); });
    fill("NVDA", "alpaca");
    fill("QQQ", "demo");
    fill("QQQ", "demo");
    REQUIRE(r.settle());
    QObject::disconnect(c);
    CHECK(between);
    CHECK(shows(*r.svc, r));
}

TEST_CASE("an option that expires with no new fill closes at the clock, after a partial rebuild too", "[trades][service][rebuild]") {
    const QString call = "AAPL261016C00260000";
    RowsRig r;
    const Millis close = r.ny(2026, 10, 16, 16);
    r.now = close - 3600000;
    r.buy(call, 1, 2.0, r.ny(2026, 10, 16, 10));
    r.start();
    auto stock = [&](int minute) { r.buy("TSLA", 1, 250, r.ny(2026, 10, 16, 15, minute)); };
    SECTION("the clock") {
        stock(30);
        r.read();
        CHECK_FALSE(r.svc->last_cost().full);
        CHECK(r.svc->trades().closed.isEmpty());
        CHECK(r.svc->next_clock() == close);
        r.now = close + 1000;
        r.svc->on_clock();
        REQUIRE(r.settle());
        REQUIRE(r.svc->trades().closed.size() == 1);
        CHECK(r.svc->trades().closed[0].expired);
    }
    SECTION("a fill read after the close and before the clock's timer") {
        r.now = close + 500;
        stock(59);
        r.read();
        CHECK(r.svc->last_cost().full);
        REQUIRE(r.svc->trades().closed.size() == 1);
        CHECK(r.svc->next_clock() == r.ny(2026, 10, 17, 0));
    }
    SECTION("a worker that starts before the close and lands after it") {
        r.svc->set_worker_rows(0);
        r.hold = true;
        stock(59);
        r.svc->on_executions_changed();
        REQUIRE(wait_until([&] { return r.svc->rebuilding(); }, 2000));
        r.now = close + 500;
        r.hold = false;
        REQUIRE(r.settle());
        CHECK(r.svc->trades().closed.isEmpty());
        CHECK(r.svc->next_clock() == close);  // still to come for this result
        r.svc->on_clock();
        REQUIRE(r.settle());
        CHECK(r.svc->trades().closed.size() == 1);
    }
}

TEST_CASE("a change marked while nobody looks isn't lost when a read already scheduled runs", "[trades][service][rebuild]") {
    RowsRig r;
    const Millis close = r.ny(2026, 10, 16, 16);
    r.now = close - 3600000;
    r.buy("AAPL261016C00260000", 1, 2.0, r.ny(2026, 10, 16, 10));
    r.buy("NEWCO", 1, 5.0, r.ny(2026, 10, 16, 10), 0.0, "A1", "alpaca");  // the master doesn't know it yet
    r.start();
    REQUIRE(r.svc->trades().open.size() == 1);
    // A fill is signalled, and the last lease goes before it is read.
    r.buy("TSLA", 1, 250, r.ny(2026, 10, 16, 15));
    r.svc->on_executions_changed();
    r.lease.release();
    SECTION("the clock") {
        r.now = close + 1000;
        r.svc->on_clock();
    }
    SECTION("the symbol master") {
        r.master.insert("NEWCO", {InstrumentKind::Stock, 1, {}});
        r.svc->on_instruments_changed();
    }
    REQUIRE(r.settle());  // the read runs with no lease held
    r.lease = r.svc->lease();
    spin(20);
    REQUIRE(r.settle());
    CHECK(shows(*r.svc, r));
}

TEST_CASE("an expired option is valued again at the next fill once its underlying's close is known", "[trades][service][rebuild]") {
    RowsRig r;
    r.now = r.ny(2026, 10, 16, 16, 5);
    r.buy("SPXW261016C05800000", 1, 4.0, r.ny(2026, 10, 16, 10));
    r.buy("AAPL261016C00260000", 1, 2.0, r.ny(2026, 10, 16, 10));
    r.start();
    r.svc->set_worker_rows(GENERATE(1 << 30, 0));
    auto next_fill = [&] {
        r.buy("TSLA", 1, 250, r.ny(2026, 10, 16, 15));
        r.read();
        CHECK(shows(*r.svc, r));
        return r.svc->last_cost().full;
    };
    auto trade = [&](const QString& root) {
        for (const auto& t : r.svc->trades().closed)
            if (t.root == root) return t;
        return trades::Trade{};
    };
    using Check = trades::Trade::Check;
    CHECK_FALSE(next_fill());
    CHECK(trade("SPXW").check == Check::CashValueUnknown);
    CHECK(trade("AAPL").check == Check::None);
    r.closes["SPX 2026-10-16"] = 5812.5;
    CHECK(next_fill());
    CHECK(trade("SPXW").check == Check::None);
    CHECK(trade("SPXW").exit == Catch::Approx(12.5));
    CHECK_FALSE(next_fill());  // AAPL's is still missing
    r.closes["AAPL 2026-10-16"] = 262;
    CHECK(next_fill());
    CHECK(trade("AAPL").check == Check::MayBeExercised);
    CHECK_FALSE(next_fill());
}

namespace {
QStringList g_lines;
}

TEST_CASE("a partial rebuild logs only the rows skipped since", "[trades][service][rebuild]") {
    RowsRig r;
    r.buy("EURUSD", 1, 1.1, r.ny(2026, 10, 15, 10));
    g_lines.clear();
    auto* old = qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& m) {
        if (m.startsWith("Trade history: skipped")) g_lines << m;
    });
    r.start();
    r.buy("USDJPY", 1, 150, r.ny(2026, 10, 15, 11));
    r.read();
    r.buy("AAPL", 1, 200, r.ny(2026, 10, 15, 12));
    r.read();
    qInstallMessageHandler(old);
    REQUIRE(g_lines.size() == 2);
    CHECK(g_lines[0].contains("EURUSD"));
    CHECK(g_lines[1].contains("USDJPY"));
    CHECK_FALSE(g_lines[1].contains("EURUSD"));
    CHECK(r.svc->skipped() == 2);
}

TEST_CASE("only the underlyings of the changed trades get a new generation; a full rebuild renews them all",
          "[trades][service][rebuild]") {
    RowsRig r;
    r.buy("AAPL", 1, 200, r.ny(2026, 10, 15, 10));
    r.buy("TSLA", 1, 250, r.ny(2026, 10, 15, 10));
    r.start();
    const auto first = r.svc->applied_generation();
    CHECK(r.svc->underlying_generation("AAPL") == first);
    CHECK(r.svc->underlying_generation("NVDA") == first);
    r.buy("AAPL261016C00260000", 1, 2, r.ny(2026, 10, 15, 11));
    r.read();
    CHECK(r.svc->applied_generation() > first);
    CHECK(r.svc->underlying_generation("aapl") == r.svc->applied_generation());
    CHECK(r.svc->underlying_generation("TSLA") == first);
    // A signal with no new row: nothing changed.
    const auto second = r.svc->applied_generation();
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return r.svc->applied_generation() > second; }, 2000));
    CHECK(r.svc->underlying_generation("AAPL") == second);
    r.svc->on_instruments_changed();
    CHECK(r.svc->underlying_generation("TSLA") == r.svc->applied_generation());
    // The next lease after one with nobody looking: rows read then are built whole.
    r.lease.release();
    r.buy("NVDA", 1, 100, r.ny(2026, 10, 15, 12));
    r.svc->on_executions_changed();
    r.lease = r.svc->lease();
    REQUIRE(r.settle());
    CHECK(r.svc->last_cost().full);
    CHECK(r.svc->underlying_generation("TSLA") == r.svc->applied_generation());
}
