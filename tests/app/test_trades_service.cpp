// SPDX-License-Identifier: Apache-2.0
// The trade history service (docs/trade-history-plan.md, H3): lazy, incremental reads of the journal, live updates, the
// clock, fee rates, the synthetic source, and the hidden measurement recorded in decision 0015. Synthetic only.
#include "trades_rig.hpp"

#include <QElapsedTimer>
#include <QUuid>

#include "alpaca/alpaca.hpp"
#include "demo/demo.hpp"
#include "ib/ib.hpp"
#include "trades/trade_history.hpp"
#include "trading/journal.hpp"

using namespace swa_test;
using swa::orders::OrderJournal;
using trades::TradeHistoryService;

namespace {

// A journal on a temporary user store, a service reading it, and an engine Env from TradesRig.
struct ServiceRig : TradesRig {
    OrderJournal journal{*stores.user};
    std::unique_ptr<TradeHistoryService> svc;
    int exec_no{0};

    ServiceRig() { make(); }
    void make() {
        svc = std::make_unique<TradeHistoryService>(std::make_unique<trades::JournalFillSource>(journal), env());
    }
    // An execution of an outside IB order, as OrderService journals it.
    void fill(const QString& symbol, market::Side side, double qty, double price, Millis t, std::optional<double> commission = 0.0,
              const QString& ref = {}, const QString& exec_id = {}) {
        market::Execution x;
        x.exec_id = exec_id.isEmpty() ? QString("e%1").arg(++exec_no) : exec_id;
        x.symbol = symbol;
        x.side = side;
        x.qty = qty;
        x.price = price;
        x.time = t;
        x.account = "DU1";
        x.commission = commission;
        journal.append_execution(ref.isEmpty() ? QString("ext:ib:%1").arg(x.exec_id) : ref, x);
    }
    bool settle() {
        return wait_until([this] { return svc->loaded() && !svc->reading(); }, 2000);
    }
};

}  // namespace

TEST_CASE("a new execution is read on the next turn while the page is shown", "[trades][service]") {
    ServiceRig r;
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    CHECK(r.svc->row_count() == 0);
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 10, 15, 10));
    r.svc->on_executions_changed();
    CHECK(r.svc->row_count() == 0);  // not read inside the signal
    spin(0);
    REQUIRE(wait_until([&] { return r.svc->row_count() == 2; }, 2000));
    CHECK(r.svc->trades().open.size() == 1);
}

TEST_CASE("while no lease is held nothing is read; the first lease reads once", "[trades][service]") {
    ServiceRig r;
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 10, 15, 10));
    r.svc->on_executions_changed();
    spin(50);
    CHECK(r.svc->reads() == 0);
    CHECK_FALSE(r.svc->loaded());
    CHECK_FALSE(r.svc->active());
    auto page = r.svc->lease();
    CHECK(page.held());
    CHECK(r.svc->active());
    REQUIRE(r.settle());
    CHECK(r.svc->reads() == 1);
    CHECK(r.svc->row_count() == 2);
    // Released: a new execution only marks it; the next lease reads the new rows.
    page.release();
    CHECK_FALSE(page.held());
    CHECK_FALSE(r.svc->active());
    r.fill("AAPL", market::Side::Sell, 100, 201, r.ny(2026, 10, 15, 11));
    r.svc->on_executions_changed();
    spin(50);
    CHECK(r.svc->reads() == 1);
    page = r.svc->lease();
    REQUIRE(wait_until([&] { return r.svc->reads() == 2; }, 2000));
    CHECK(r.svc->trades().closed.size() == 1);
}

TEST_CASE("the service stays active while a chart holds a lease after the page is hidden", "[trades][service]") {
    ServiceRig r;
    std::optional<TradeHistoryService::Lease> page{r.svc->lease()};
    auto chart = r.svc->lease();
    CHECK(r.svc->leases() == 2);
    REQUIRE(r.settle());
    page.reset();  // the page is hidden
    CHECK(r.svc->leases() == 1);
    CHECK(r.svc->active());
    const int before = r.svc->reads();
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 10, 15, 10));
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return r.svc->reads() == before + 1; }, 2000));
    CHECK(r.svc->row_count() == 2);
    // A moved lease is still one lease; the last one released stops the reads.
    auto moved = std::move(chart);
    CHECK_FALSE(chart.held());
    CHECK(r.svc->leases() == 1);
    moved.release();
    CHECK(r.svc->leases() == 0);
    CHECK_FALSE(r.svc->active());
    r.fill("AAPL", market::Side::Sell, 100, 201, r.ny(2026, 10, 15, 11));
    r.svc->on_executions_changed();
    spin(50);
    CHECK(r.svc->reads() == before + 1);
    // A lease may outlive the service.
    auto last = r.svc->lease();
    r.svc.reset();
    CHECK_FALSE(last.held());
}

TEST_CASE("a burst of executions gives one read", "[trades][service]") {
    ServiceRig r;
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    const int before = r.svc->reads();
    for (int i = 0; i < 10; ++i) {
        r.fill("AAPL", i % 2 ? market::Side::Sell : market::Side::Buy, 10, 200 + i, r.ny(2026, 10, 15, 10, i));
        r.svc->on_executions_changed();
    }
    spin(50);
    CHECK(r.svc->reads() == before + 1);
    CHECK(r.svc->trades().closed.size() == 5);
}

TEST_CASE("the first read goes in chunks and covers every row once", "[trades][service]") {
    ServiceRig r;
    for (int i = 0; i < 23; ++i) r.fill("AAPL", i % 2 ? market::Side::Sell : market::Side::Buy, 10, 200, r.ny(2026, 10, 15, 10, i));
    r.svc->set_chunk(5);
    QVector<bool> states;
    QObject::connect(r.svc.get(), &TradeHistoryService::reading_changed, [&](bool on) { states.push_back(on); });
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    CHECK(r.svc->row_count() == 46);
    CHECK(r.svc->reads() == 10);  // 46 rows in chunks of 5: nine full, one short
    CHECK(states == QVector<bool>{true, false});
}

TEST_CASE("a commission arriving later updates the trade's fees", "[trades][service]") {
    ServiceRig r;
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 10, 15, 10), 1.00, "ext:ib:o1", "b1");
    r.fill("AAPL", market::Side::Sell, 100, 201, r.ny(2026, 10, 15, 11), std::nullopt, "ext:ib:o2", "s1");
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return r.svc->trades().closed.size() == 1; }, 2000));
    CHECK(r.svc->trades().closed[0].fee_state == trades::FeeState::Pending);
    CHECK(r.svc->trades().closed[0].fees == Catch::Approx(1.00));
    r.fill("AAPL", market::Side::Sell, 100, 201, r.ny(2026, 10, 15, 11), 1.25, "ext:ib:o2", "s1");  // IB's late report
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return r.svc->trades().closed[0].fee_state == trades::FeeState::Reported; }, 2000));
    CHECK(r.svc->trades().closed[0].fees == Catch::Approx(2.25));
    CHECK(r.svc->trades().closed[0].net == Catch::Approx(100 - 2.25));
}

TEST_CASE("Refresh reads everything again", "[trades][service]") {
    ServiceRig r;
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 10, 15, 10));
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    const auto gen = r.svc->generation();
    const int reads = r.svc->reads();
    r.svc->refresh();
    REQUIRE(wait_until([&] { return r.svc->reads() > reads && r.svc->loaded(); }, 2000));
    CHECK(r.svc->row_count() == 2);
    CHECK(r.svc->generation() > gen);
}

TEST_CASE("the day rollover moves YTD and closes expired options", "[trades][service]") {
    ServiceRig r;
    r.now = r.ny(2026, 12, 31, 15, 0);
    r.make();
    r.fill("SPY261231C00600000", market::Side::Buy, 2, 1.00, r.ny(2026, 12, 31, 14, 0), 1.30);
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    CHECK(r.svc->trades().open.size() == 1);
    CHECK(r.svc->timeframes()[0].year == 2026);
    // The clock runs to the regular close first, then to midnight.
    CHECK(r.svc->next_clock() == r.ny(2026, 12, 31, 16, 0));
    r.now = r.ny(2026, 12, 31, 16, 1);
    r.svc->on_clock();
    REQUIRE(r.svc->trades().closed.size() == 1);
    CHECK(r.svc->trades().closed[0].expired);
    CHECK(r.svc->next_clock() == r.ny(2027, 1, 1, 0, 0));
    r.now = r.ny(2027, 1, 1, 0, 1);
    r.svc->on_clock();
    const auto tf = r.svc->timeframes();
    CHECK(tf[0].label == "YTD");
    CHECK(tf[0].year == 2027);
    CHECK(tf[1].label == "2026");
    // The trade closed on 31 December counts in 2026, not in the new YTD.
    auto sel = TradesRig::selection(tf[1].from, tf[1].to);
    CHECK(r.svc->results(sel).summary.trades == 1);
    sel = TradesRig::selection(tf[0].from, tf[0].to);
    CHECK(r.svc->results(sel).summary.trades == 0);
}

TEST_CASE("the synthetic source writes nothing to the user store", "[trades][service]") {
    TradesRig r;
    r.now = r.ny(2026, 12, 14, 12, 0);
    // The demo market's symbols, as the demo master holds them.
    r.master.insert("DEMO1", {InstrumentKind::Stock, 1, {}});
    r.master.insert("DEMO2", {InstrumentKind::Stock, 1, {}});
    r.master.insert("DEMOETF", {InstrumentKind::Etf, 1, {}});
    auto count_events = [&] {
        std::lock_guard lock(r.stores.user->mutex());
        auto s = r.stores.user->db().prepare("SELECT (SELECT count(*) FROM order_event) + (SELECT count(*) FROM order_op)");
        return s.step() ? s.i64(0) : -1;
    };
    REQUIRE(count_events() == 0);
    auto source = std::make_unique<trades::SyntheticFillSource>(r.env());
    const int rows = source->size();
    CHECK(rows > 1000);
    // Deterministic: the same clock gives the same fills.
    CHECK(trades::SyntheticFillSource(r.env()).size() == rows);
    TradeHistoryService svc(std::move(source), r.env());
    svc.set_include_demo(true);
    const auto lease = svc.lease();
    REQUIRE(wait_until([&] { return svc.loaded(); }, 5000));
    CHECK(svc.synthetic());
    CHECK(svc.row_count() == rows);
    CHECK(svc.trades().closed.size() > 300);
    CHECK(svc.skipped() == 0);
    const auto sel = TradesRig::selection(QDate(2024, 1, 1), QDate(2026, 12, 31), "DEMO001", "demo");
    const auto sum = svc.results(sel).summary;
    CHECK(sum.trades == svc.trades().closed.size());
    CHECK(sum.wins > 0);
    CHECK(sum.losses > 0);
    CHECK(sum.option_trades > 0);
    CHECK(sum.option_trades < sum.trades);  // stocks too
    REQUIRE(svc.accounts().size() == 1);
    CHECK(svc.accounts()[0].account == "DEMO001");
    CHECK(svc.accounts()[0].paper == market::PaperFlag::Paper);
    CHECK(count_events() == 0);
    // Not listed outside --demo.
    svc.set_include_demo(false);
    CHECK(wait_until([&] { return !svc.rebuilding(); }, 5000));
    CHECK(svc.accounts().isEmpty());
}

TEST_CASE("the synthetic source makes the latest session's fills on the demo symbols, at the demo's prices", "[trades][service]") {
    // 0016: the chart smoke test (--demo --demo-trade-history --symbol DEMO1) shows markers.
    TradesRig r;
    r.master.insert("DEMO1", {InstrumentKind::Stock, 1, {}});
    r.master.insert("DEMO2", {InstrumentKind::Stock, 1, {}});
    r.master.insert("DEMOETF", {InstrumentKind::Etf, 1, {}});
    const trades::SyntheticFillSource::PriceAt price = [](const QString& s, Millis) -> std::optional<double> {
        if (s == "DEMO1") return 100.0;
        if (s == "DEMO2") return 400.0;
        return std::nullopt;
    };
    SECTION("during the session: today's") {
        r.now = r.ny(2026, 12, 14, 12, 0);  // Monday
        trades::SyntheticFillSource src(r.env(), 20261213, price);
        CHECK(src.showcase_day() == QDate(2026, 12, 14));
        TradeHistoryService svc(std::make_unique<trades::SyntheticFillSource>(r.env(), 20261213, price), r.env());
        svc.set_include_demo(true);
        const auto lease = svc.lease();
        REQUIRE(wait_until([&] { return svc.loaded() && !svc.rebuilding(); }, 5000));
        QStringList closed, open;
        for (const auto& t : svc.trades().closed) {
            if (t.close_date != QDate(2026, 12, 14)) continue;
            closed << t.symbol;
            CHECK(t.close_time < r.now);
            CHECK(t.underlying.startsWith("DEMO"));
            if (t.symbol == "DEMO1") CHECK(t.entry == 100.0);
            if (t.option) {
                CHECK(t.underlying == "DEMO1");
                CHECK_FALSE(t.multiplier_assumed);
            }
            if (t.option && t.right == 'C') CHECK(t.matches.size() == 2);  // one buy, sold in two fills
        }
        for (const auto& t : svc.trades().open) open << t.symbol;
        closed.sort();
        CHECK(closed == QStringList{"DEMO1", "DEMO1261214C00100000", "DEMO1261218P00095000"});
        CHECK(open.contains("DEMO2"));
        CHECK(open.contains("DEMO2261218C00400000"));
        for (const auto& t : svc.trades().open)
            if (t.symbol.startsWith("DEMO2")) CHECK(t.underlying == "DEMO2");
        // Their option fills carry the underlying's price, as the order service records a live fill's (0016 C1, C2): the
        // demo's own price at the fill.
        int marked = 0;
        for (const auto& f : svc.fills())
            if (f.option && f.date == QDate(2026, 12, 14)) {
                REQUIRE(f.underlying_px);
                CHECK(*f.underlying_px == (f.underlying == "DEMO1" ? 100.0 : 400.0));
                CHECK(f.underlying_basis == "last");
                CHECK(f.underlying_at == f.time);
                ++marked;
            }
        CHECK(marked == 6);  // the call's three fills, the put's two and DEMO2's call
        // The synthetic fills aren't the demo broker's: its positions are never compared with them.
        hub::DataHub hub;
        TradeHistoryService with_hub(std::make_unique<trades::SyntheticFillSource>(r.env(), 20261213, price), r.env(), &hub);
        with_hub.set_include_demo(true);
        r.login.insert("demo/DEMO001", market::PaperFlag::Paper);  // on the demo broker's login
        market::PositionList none;
        none.complete = true;  // the demo broker: nothing open
        hub.publish(market::PositionsTopic{"demo"}, none);
        const auto l2 = with_hub.lease();
        REQUIRE(wait_until([&] { return with_hub.loaded() && !with_hub.rebuilding(); }, 5000));
        CHECK_FALSE(with_hub.completeness("demo", "DEMO001").differs());
    }
    SECTION("before the open: the last session's") {
        r.now = r.ny(2026, 12, 14, 9, 0);
        CHECK(trades::SyntheticFillSource(r.env(), 20261213, price).showcase_day() == QDate(2026, 12, 11));
    }
    SECTION("on a Saturday: Friday's") {
        r.now = r.ny(2026, 12, 19, 12, 0);
        CHECK(trades::SyntheticFillSource(r.env(), 20261213, price).showcase_day() == QDate(2026, 12, 18));
    }
}

TEST_CASE("changing a fee rate re-prices that broker's trades", "[trades][service]") {
    ServiceRig r;
    r.login.insert("alpaca/PA1", market::PaperFlag::Paper);
    market::Execution x;
    x.account = "PA1";
    x.symbol = "AAPL";
    x.qty = 100;
    x.exec_id = "a1";
    x.price = 10.00;
    x.time = r.ny(2026, 10, 15, 10);
    r.journal.append_execution("ext:alpaca:o1", x);
    x.exec_id = "a2";
    x.side = market::Side::Sell;
    x.price = 10.50;
    x.time = r.ny(2026, 10, 15, 11);
    r.journal.append_execution("ext:alpaca:o2", x);
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 10, 15, 10), 1.00);  // IB: reported, unchanged by any rate
    r.fill("AAPL", market::Side::Sell, 100, 201, r.ny(2026, 10, 15, 11), 1.00);
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    auto alpaca = [&]() -> const trades::Trade& {
        for (const auto& t : r.svc->trades().closed)
            if (t.broker == "alpaca") return t;
        FAIL("no alpaca trade");
        return r.svc->trades().closed[0];
    };
    CHECK(alpaca().fee_state == trades::FeeState::NotReported);
    CHECK(alpaca().net == Catch::Approx(50.00));
    r.rates.insert("alpaca", {std::nullopt, 0.001});
    r.svc->set_env(r.env());  // main.cpp's env reads the settings each rebuild; here the rig's map changed
    r.svc->reload_settings();
    CHECK(alpaca().fee_state == trades::FeeState::Estimated);
    CHECK(alpaca().net == Catch::Approx(49.80));
    for (const auto& t : r.svc->trades().closed)
        if (t.broker == "ib") CHECK(t.fees == Catch::Approx(2.00));
}

TEST_CASE("a large history rebuilds on a worker and shows the previous result until it is done", "[trades][service]") {
    ServiceRig r;
    r.svc->set_worker_rows(1);  // every rebuild on the worker
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 10, 15, 10));
    r.fill("AAPL", market::Side::Sell, 100, 201, r.ny(2026, 10, 15, 11));
    int changes = 0;
    QObject::connect(r.svc.get(), &TradeHistoryService::changed, [&] { ++changes; });
    const auto lease = r.svc->lease();
    REQUIRE(wait_until([&] { return r.svc->loaded() && !r.svc->rebuilding(); }, 2000));
    CHECK(changes == 1);
    REQUIRE(r.svc->trades().closed.size() == 1);
    r.fill("TSLA", market::Side::Buy, 10, 250, r.ny(2026, 10, 15, 12));
    r.fill("TSLA", market::Side::Sell, 10, 251, r.ny(2026, 10, 15, 13));
    r.svc->on_executions_changed();
    REQUIRE(wait_until([&] { return r.svc->trades().closed.size() == 2 && !r.svc->rebuilding(); }, 4000));
    CHECK(changes == 2);
    // Three rebuilds in one turn: one worker runs at a time, the result stays as it was until the newest lands, and the
    // first worker's result is dropped; the two asked for meanwhile become one.
    const auto gen = r.svc->generation();
    r.svc->reload_settings();
    r.svc->reload_settings();
    r.svc->reload_settings();
    CHECK(r.svc->rebuilding());
    CHECK(r.svc->generation() == gen + 3);
    CHECK(changes == 2);
    CHECK(r.svc->trades().closed.size() == 2);
    REQUIRE(wait_until([&] { return !r.svc->rebuilding() && changes == 3; }, 4000));
    spin(30);
    CHECK(changes == 3);
    CHECK_FALSE(r.svc->rebuilding());
}

TEST_CASE("a symbol the master learns later becomes a trade", "[trades][service]") {
    ServiceRig r;
    r.fill("ORCL", market::Side::Buy, 10, 100, r.ny(2026, 10, 15, 10));
    r.fill("ORCL", market::Side::Sell, 10, 101, r.ny(2026, 10, 15, 11));
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    CHECK(r.svc->trades().closed.isEmpty());
    CHECK(r.svc->skipped() == 2);  // not yet a US stock the master knows (D15)
    r.master.insert("ORCL", {InstrumentKind::Stock, 1, {}});
    r.svc->on_instruments_changed();
    CHECK(r.svc->trades().closed.size() == 1);
    CHECK(r.svc->skipped() == 0);
}

TEST_CASE("a fill on a Sunday evening counts in YTD at once, on the Monday it lands on", "[trades][service]") {
    ServiceRig r;
    r.now = r.ny(2026, 5, 31, 21, 30);  // Sunday 31 May, IB's overnight session
    r.make();
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 5, 29, 15, 0));
    r.fill("AAPL", market::Side::Sell, 100, 201, r.ny(2026, 5, 31, 21, 0));
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    REQUIRE(r.svc->trades().closed.size() == 1);
    CHECK(r.svc->trades().closed[0].close_date == QDate(2026, 6, 1));
    CHECK(r.svc->today() == QDate(2026, 5, 31));
    CHECK(r.svc->through() == QDate(2026, 6, 1));
    const auto tf = r.svc->timeframes();
    CHECK(tf[0].to == QDate(2026, 6, 1));
    CHECK(trades::months(tf[0], r.svc->through()).size() == 6);  // June is in the month box
    auto sel = TradesRig::selection(tf[0].from, tf[0].to);
    CHECK(r.svc->results(sel).summary.trades == 1);
    // A results copy stays valid across a rebuild.
    const auto kept = r.svc->results(sel);
    r.svc->reload_settings();
    CHECK(kept.summary.trades == 1);
}

TEST_CASE("each broker's entry says whether it reports commissions and whether its data is synthetic", "[trades][service]") {
    // The trade history prices fills of brokers not connected this run from these (D6).
    CHECK(swa::ib::registry_entry().reports_commission);
    CHECK_FALSE(swa::alpaca::registry_entry().reports_commission);
    CHECK(swa::demo::registry_entry().reports_commission);
    CHECK(swa::demo::registry_entry().synthetic);
    CHECK_FALSE(swa::ib::registry_entry().synthetic);
    CHECK_FALSE(swa::alpaca::registry_entry().synthetic);
}

TEST_CASE("the trade history's read and rebuild over 50,000 fill rows (measurement)", "[.][perf][trades]") {
    // The H3 measurement (decision 0015): the longest chunk the read holds the store lock for, and the rebuild time.
    ServiceRig r;
    r.now = r.ny(2026, 12, 14, 12, 0);
    r.make();
    const QString roots[] = {"SPY", "QQQ", "AAPL", "TSLA", "NVDA"};
    int rows = 0;
    for (int i = 0; rows < 50000; ++i) {
        const QDate day = QDate(2024, 1, 2).addDays(i / 20);
        if (day.dayOfWeek() > 5) continue;
        const QString sym = market::symbology::occ_compact({roots[i % 5], day, i % 3 ? QChar('C') : QChar('P'), 100.0 + i % 40});
        const int minute = 9 * 60 + 35 + (i % 20) * 15;
        r.fill(sym, market::Side::Buy, 5, 2.00, r.ny_time(day, minute), 3.25);
        r.fill(sym, market::Side::Sell, 5, 2.10 + (i % 7) * 0.05 - 0.15, r.ny_time(day, minute + 10), 3.25);
        rows += 4;  // two executions and their commissions
    }
    r.journal.flush();
    QElapsedTimer total;
    total.start();
    const auto lease = r.svc->lease();
    REQUIRE(wait_until([&] { return r.svc->loaded(); }, 120000));
    const qint64 first_show = total.elapsed();
    const qint64 first_build = r.svc->last_rebuild_ms();
    // The GUI thread's part of a rebuild (the worker's runs meanwhile), then the worker's.
    QElapsedTimer t;
    t.start();
    r.svc->reload_settings();
    const qint64 gui_part = t.elapsed();
    REQUIRE(r.svc->rebuilding());
    REQUIRE(wait_until([&] { return !r.svc->rebuilding(); }, 120000));
    // Synchronous, for comparison.
    r.svc->set_worker_rows(1 << 30);
    t.restart();
    r.svc->reload_settings();
    const qint64 sync = t.elapsed();
    // What the page asks for after a rebuild: all of 2026, and one month's calendar.
    const auto tf = trades::timeframes(QDate(2026, 12, 14));
    const auto sel = TradesRig::selection(QDate(2024, 1, 1), QDate(2026, 12, 31));
    t.restart();
    const auto& res = r.svc->results(sel);
    const qint64 results_ms = t.elapsed();
    t.restart();
    const auto grid = r.svc->month_grid(sel, 2026, 6);
    const qint64 grid_ms = t.elapsed();
    std::printf("trade history over %d rows: %d reads, longest chunk %lld ms; rebuild %lld ms on the worker (%lld ms first), "
                "%lld ms on the GUI thread beside it, %lld ms synchronous; results %lld ms, month grid %lld ms; first show %lld ms; "
                "%d closed trades\n",
                r.svc->row_count(), r.svc->reads(), (long long)r.svc->longest_read_ms(), (long long)r.svc->last_rebuild_ms(),
                (long long)first_build, (long long)gui_part, (long long)sync, (long long)results_ms, (long long)grid_ms,
                (long long)first_show, int(r.svc->trades().closed.size()));
    CHECK(r.svc->row_count() >= 50000);
    CHECK(res.summary.trades == r.svc->trades().closed.size());
    CHECK(grid.rows.size() >= 4);
    (void)tf;
    // Where a rebuild's time goes.
    QVector<swa::orders::FillRow> copy;
    for (qint64 mark = 0;;) {
        const auto part = r.journal.read_fills(mark, 5000);
        copy += part;
        if (part.size() < 5000) break;
        mark = part.back().id;
    }
    t.restart();
    const auto n = trades::normalise(copy, r.env());
    const qint64 norm_ms = t.elapsed();
    t.restart();
    const auto built = trades::build_trades(n.fills, r.env());
    const qint64 build_ms = t.elapsed();
    t.restart();
    const auto acc = trades::accounts(n.fills, r.env().is_demo);
    const qint64 acc_ms = t.elapsed();
    std::printf("normalise %lld ms, build_trades %lld ms, accounts %lld ms\n", (long long)norm_ms, (long long)build_ms, (long long)acc_ms);
    CHECK(built.closed.size() == r.svc->trades().closed.size());
    CHECK(acc.size() == 1);
}

TEST_CASE("a paper account's history start rebuilds without reading again, and never applies to a live account",
          "[trades][service]") {
    ServiceRig r;
    r.login.insert("ib/DU1", market::PaperFlag::Paper);
    r.fill("AAPL", market::Side::Buy, 100, 200, r.ny(2026, 10, 14, 10));
    r.fill("AAPL", market::Side::Sell, 100, 202, r.ny(2026, 10, 14, 11));
    r.fill("AAPL", market::Side::Buy, 50, 210, r.ny(2026, 10, 16, 10));
    r.fill("AAPL", market::Side::Sell, 50, 209, r.ny(2026, 10, 16, 11));
    const auto lease = r.svc->lease();
    REQUIRE(r.settle());
    REQUIRE(r.svc->trades().closed.size() == 2);
    CHECK_FALSE(r.svc->history_start("ib", "DU1"));
    const int reads = r.svc->reads();
    const QString key = trades::history_start_key("ib", "DU1");

    // What the page's Clear history writes, then reload_settings: the rows already read are rebuilt, not read again.
    const Millis start = r.ny(2026, 10, 15, 9);
    r.stores.user->set_setting(key, QString::number(start));
    CHECK(r.svc->history_start("ib", "DU1") == start);
    r.svc->reload_settings();
    spin(10);
    REQUIRE(r.svc->trades().closed.size() == 1);
    CHECK(r.svc->trades().closed[0].qty == 50);
    CHECK(r.svc->before_start() == 2);
    CHECK(r.svc->fills().size() == 2);
    REQUIRE(r.svc->accounts().size() == 1);  // still listed
    CHECK(r.svc->accounts()[0].account == "DU1");
    CHECK(r.svc->reads() == reads);
    CHECK(r.svc->row_count() == 8);  // the journal's rows are all still read: nothing was deleted

    // The same account under a live login: the start never applies to a fill that isn't paper.
    r.login.insert("ib/DU1", market::PaperFlag::Live);
    r.svc->reload_settings();
    spin(10);
    CHECK(r.svc->trades().closed.size() == 2);
    CHECK(r.svc->before_start() == 0);

    // Restore writes an empty value: no start.
    r.login.insert("ib/DU1", market::PaperFlag::Paper);
    r.stores.user->set_setting(key, QString());
    CHECK_FALSE(r.svc->history_start("ib", "DU1"));
    r.svc->reload_settings();
    spin(10);
    CHECK(r.svc->trades().closed.size() == 2);
}
