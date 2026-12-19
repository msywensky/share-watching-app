// SPDX-License-Identifier: Apache-2.0
// The trade history's engine (docs/trade-history-plan.md, H2): the appendix vectors V1 to V14, hand-computed. Never the
// mockup's numbers. Times are New York.
#include "trades_rig.hpp"

using namespace swa_test;
using trades::FeeState;
using trades::Trade;
using Side = market::Side;

namespace {

const Trade* only(const QVector<Trade>& list, const QString& symbol) {
    const Trade* found = nullptr;
    for (const auto& t : list)
        if (t.symbol == symbol) {
            REQUIRE(found == nullptr);
            found = &t;
        }
    return found;
}

}  // namespace

TEST_CASE("a long call scaled in and out is one trade with its fees", "[trades][engine]") {
    TradesRig r;
    add_v1(r);
    const auto t = r.build();
    REQUIRE(t.closed.size() == 1);
    CHECK(t.open.isEmpty());
    const Trade& v1 = t.closed[0];
    CHECK(v1.is_long);
    CHECK(v1.qty == 10);
    CHECK(v1.entry == Catch::Approx(2.10));
    CHECK(v1.exit == Catch::Approx(2.70));
    CHECK(v1.gross == Catch::Approx(600.00));
    CHECK(v1.fees == Catch::Approx(13.00));
    CHECK(v1.net == Catch::Approx(587.00));
    CHECK(v1.hold() == 40 * 60000);
    CHECK(trades::hold_label(v1.hold()) == "40m");
    CHECK(v1.close_date == QDate(2026, 10, 15));
    CHECK_FALSE(v1.zero_dte);
    CHECK(trades::side_label(v1) == "BUY CALL");
    CHECK(trades::contract_label(v1) == "SPY 582C 16 Oct 26");
    CHECK(v1.fee_state == FeeState::Reported);
    CHECK(v1.fees_complete);
    CHECK(v1.underlying == "SPY");
    CHECK(v1.legs.size() == 4);
}

TEST_CASE("an open trade is left out of the statistics and shows its realised part", "[trades][engine]") {
    TradesRig r;
    r.now = r.ny(2026, 10, 15, 12, 0);  // before the expiry: still open
    add_v1(r, "DU1", 3);
    const auto t = r.build();
    CHECK(t.closed.isEmpty());
    REQUIRE(t.open.size() == 1);
    const Trade& o = t.open[0];
    CHECK_FALSE(o.closed);
    CHECK(o.open_qty == 6);
    CHECK(o.qty == 10);
    CHECK(o.realised == Catch::Approx(400.00));  // FIFO: 4 x (3.00 - 2.00) x 100
    const auto s = trades::summarise(t.closed, TradesRig::selection({2026, 1, 1}, {2026, 12, 31}));
    CHECK(s.trades == 0);
    CHECK(s.net == 0);
}

TEST_CASE("a short put's P&L and 0DTE flag", "[trades][engine]") {
    TradesRig r;
    add_v2(r);
    const auto t = r.build();
    REQUIRE(t.closed.size() == 1);
    const Trade& v2 = t.closed[0];
    CHECK_FALSE(v2.is_long);
    CHECK(v2.qty == 2);
    CHECK(v2.gross == Catch::Approx(220.00));
    CHECK(v2.fees == Catch::Approx(2.60));
    CHECK(v2.net == Catch::Approx(217.40));
    CHECK(v2.hold() == 12 * 60000);
    CHECK(v2.zero_dte);
    CHECK(trades::side_label(v2) == "SELL PUT");
    CHECK(trades::contract_label(v2) == "QQQ 495P 0DTE");
}

TEST_CASE("a fill through zero closes one trade and opens the next, and splits its commission", "[trades][engine]") {
    TradesRig r;
    const QString sym = "TSLA261016C00250000";
    r.buy(sym, 3, 4.00, r.ny(2026, 10, 15, 10, 0), 1.95);
    r.sell(sym, 5, 4.50, r.ny(2026, 10, 15, 10, 5), 3.25);
    r.buy(sym, 2, 4.20, r.ny(2026, 10, 15, 10, 9), 1.30);
    const auto t = r.build();
    REQUIRE(t.closed.size() == 2);
    const Trade& t1 = t.closed[0];
    const Trade& t2 = t.closed[1];
    CHECK(t1.is_long);
    CHECK(t1.qty == 3);
    CHECK(t1.gross == Catch::Approx(150.00));
    CHECK(t1.fees == Catch::Approx(3.90));
    CHECK(t1.net == Catch::Approx(146.10));
    CHECK_FALSE(t2.is_long);
    CHECK(t2.qty == 2);
    CHECK(t2.gross == Catch::Approx(60.00));
    CHECK(t2.fees == Catch::Approx(2.60));
    CHECK(t2.net == Catch::Approx(57.40));
    CHECK(t1.fees + t2.fees == Catch::Approx(1.95 + 3.25 + 1.30));
    // The split fill's two parts carry its commission by quantity.
    CHECK(t1.legs.back().fee + t2.legs.front().fee == Catch::Approx(3.25));
    CHECK(t2.open_time == t1.close_time);
}

TEST_CASE("a corrected execution counts once, at its corrected price", "[trades][engine]") {
    TradesRig r;
    auto& e1 = r.buy(kV1, 5, 2.00, r.ny(2026, 10, 15, 10, 0));
    e1.exec_id = "0001.01";
    r.rows[r.rows.size() - 1].exec_id = "0001.01";  // its commission row
    auto& e1b = r.buy(kV1, 5, 2.05, r.ny(2026, 10, 15, 10, 0));
    e1b.exec_id = "0001.02";
    e1b.corrects = "0001.01";
    r.rows[r.rows.size() - 1].exec_id = "0001.02";
    r.sell(kV1, 5, 2.50, r.ny(2026, 10, 15, 11, 0));
    const auto n = r.normalised();
    CHECK(n.corrected == 1);
    CHECK(n.fills.size() == 2);
    const auto t = r.build();
    REQUIRE(t.closed.size() == 1);
    CHECK(t.closed[0].gross == Catch::Approx(225.00));
    CHECK(t.closed[0].qty == 5);
}

TEST_CASE("a broker that doesn't report commissions gets estimated fees from its rate, and none without a rate", "[trades][engine]") {
    TradesRig r;
    r.login.insert("alpaca/PA1", market::PaperFlag::Paper);
    add_v2(r, "PA1", "alpaca", std::nullopt, std::nullopt);
    const auto sel = TradesRig::selection({2026, 1, 1}, {2026, 12, 31}, "PA1", "alpaca");

    SECTION("with a rate of 0.05 per contract") {
        r.rates.insert("alpaca", {0.05, std::nullopt});
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].fees == Catch::Approx(0.20));
        CHECK(t.closed[0].fees_estimated == Catch::Approx(0.20));
        CHECK(t.closed[0].fee_state == FeeState::Estimated);
        CHECK(t.closed[0].fees_complete);
        CHECK(t.closed[0].net == Catch::Approx(219.80));
        const auto s = trades::summarise(t.closed, sel);
        CHECK(s.any_fee);
        CHECK(s.fees_estimated == Catch::Approx(0.20));
    }
    SECTION("with no rate") {
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].fees == 0);
        CHECK(t.closed[0].fee_state == FeeState::NotReported);
        CHECK_FALSE(t.closed[0].fees_complete);
        CHECK(t.closed[0].net == Catch::Approx(220.00));
        CHECK_FALSE(trades::summarise(t.closed, sel).any_fee);
    }
    SECTION("a stock at 0.001 per share") {
        r.rows.clear();
        r.rates.insert("alpaca", {std::nullopt, 0.001});
        r.exec("alpaca", "PA1", "AAPL", Side::Buy, 100, 10.00, r.ny(2026, 10, 15, 10, 0));
        r.exec("alpaca", "PA1", "AAPL", Side::Sell, 100, 10.50, r.ny(2026, 10, 15, 11, 0));
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].gross == Catch::Approx(50.00));
        CHECK(t.closed[0].fees == Catch::Approx(0.20));
        CHECK(t.closed[0].net == Catch::Approx(49.80));
    }
    SECTION("a broker that reports them, before its report arrives, is pending") {
        r.rows.clear();
        add_v2(r, "DU1", "ib", std::nullopt, 1.30);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].fee_state == FeeState::Pending);
        CHECK_FALSE(t.closed[0].fees_complete);
        CHECK(t.closed[0].fees == Catch::Approx(1.30));
    }
}

TEST_CASE("the same fill under two execution ids counts once", "[trades][engine]") {
    TradesRig r;
    auto& a = r.exec("alpaca", "PA1", kV1, Side::Buy, 1, 1.00, r.ny(2026, 10, 15, 10, 0), std::nullopt, market::PaperFlag::Unknown, 0,
                     "ext:alpaca:ord-1");
    a.exec_id = "stream-1";
    a.cum_qty = 1;
    auto& b = r.exec("alpaca", "PA1", kV1, Side::Buy, 1, 1.00, r.ny(2026, 10, 15, 10, 1), std::nullopt, market::PaperFlag::Unknown, 0,
                     "ext:alpaca:ord-1");
    b.exec_id = "act-1";
    b.cum_qty = 1;
    const qint64 dup = b.id;
    const auto n = r.normalised();
    REQUIRE(n.fills.size() == 1);
    CHECK(n.fills[0].exec_id == "stream-1");
    REQUIRE(n.duplicates.size() == 1);
    CHECK(n.duplicates[0] == dup);
    // Two fills of one order with different cumulative quantities are both kept.
    auto& c = r.exec("alpaca", "PA1", kV1, Side::Buy, 1, 1.00, r.ny(2026, 10, 15, 10, 2), std::nullopt, market::PaperFlag::Unknown, 0,
                     "ext:alpaca:ord-1");
    c.cum_qty = 2;
    CHECK(r.normalised().fills.size() == 2);
}

TEST_CASE("an option still open after its expiry closes at zero, marked expired", "[trades][engine]") {
    TradesRig r;
    add_v6(r);
    SECTION("after the expiry's close") {
        r.now = r.ny(2026, 10, 19, 9, 0);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.open.isEmpty());
        const Trade& v6 = t.closed[0];
        CHECK(v6.expired);
        CHECK(v6.check == Trade::Check::None);
        CHECK(v6.close_date == QDate(2026, 10, 16));
        CHECK(v6.exit == 0);
        CHECK(v6.gross == Catch::Approx(-150.00));
        CHECK(v6.net == Catch::Approx(-151.95));
        CHECK(v6.hold() == 60 * 60000);
        CHECK(v6.zero_dte);
        CHECK(v6.legs.back().fill_id == 0);
    }
    SECTION("in the money by the history cache: also marked Check") {
        r.closes.insert("AAPL 2026-10-16", 265.00);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].expired);
        CHECK(t.closed[0].check == Trade::Check::MayBeExercised);
        CHECK(t.closed[0].net == Catch::Approx(-151.95));
    }
}

TEST_CASE("before the session's close an expiring option stays open", "[trades][engine]") {
    TradesRig r;
    add_v6(r);
    r.now = r.ny(2026, 10, 16, 15, 30);
    const auto t = r.build();
    CHECK(t.closed.isEmpty());
    REQUIRE(t.open.size() == 1);
    CHECK(t.open[0].open_qty == 3);
    CHECK_FALSE(t.open[0].expired);
}

TEST_CASE("on an early-close day an expiring option closes at 13:00", "[trades][engine]") {
    TradesRig r;
    REQUIRE(market::UsCalendar::early_close(QDate(2026, 11, 27)) == 13 * 60);
    r.buy("AAPL261127C00260000", 3, 0.50, r.ny(2026, 11, 27, 12, 0), 1.95);
    r.now = r.ny(2026, 11, 27, 13, 30);
    auto t = r.build();
    REQUIRE(t.closed.size() == 1);
    CHECK(t.closed[0].close_date == QDate(2026, 11, 27));
    CHECK(t.closed[0].hold() == 60 * 60000);
    CHECK(t.closed[0].net == Catch::Approx(-151.95));
    r.now = r.ny(2026, 11, 27, 12, 30);
    t = r.build();
    CHECK(t.closed.isEmpty());
    CHECK(t.open.size() == 1);
}

TEST_CASE("an in-the-money cash-settled index option expires at its intrinsic value, and at zero marked Check with no close", "[trades][engine]") {
    TradesRig r;
    r.buy("SPXW261016C05800000", 1, 4.00, r.ny(2026, 10, 16, 15, 0), 1.00);
    SECTION("index close 5,812.50: closed at 12.50") {
        r.closes.insert("SPX 2026-10-16", 5812.50);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        const Trade& x = t.closed[0];
        CHECK(x.exit == Catch::Approx(12.50));
        CHECK(x.gross == Catch::Approx(850.00));
        CHECK(x.net == Catch::Approx(849.00));
        CHECK(x.hold() == 60 * 60000);
        CHECK(x.zero_dte);
        CHECK(x.expired);
        CHECK_FALSE(x.am_settled);
        CHECK(x.check == Trade::Check::None);
    }
    SECTION("index close 5,790.00: out of the money, closed at 0") {
        r.closes.insert("SPX 2026-10-16", 5790.00);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].gross == Catch::Approx(-400.00));
        CHECK(t.closed[0].net == Catch::Approx(-401.00));
        CHECK(t.closed[0].check == Trade::Check::None);
    }
    SECTION("no index close cached") {
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].net == Catch::Approx(-401.00));
        CHECK(t.closed[0].expired);
        CHECK(t.closed[0].check == Trade::Check::CashValueUnknown);
    }
    SECTION("an AM-settled root is marked approximate") {
        r.rows.clear();
        r.buy("SPX261016C05800000", 1, 4.00, r.ny(2026, 10, 15, 15, 0), 1.00);
        r.closes.insert("SPX 2026-10-16", 5812.50);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].am_settled);
        CHECK(t.closed[0].exit == Catch::Approx(12.50));
        CHECK_FALSE(t.closed[0].zero_dte);
    }
    CHECK(trades::cash_settled("spxw")->index == "SPX");
    CHECK_FALSE(trades::cash_settled("AAPL"));
}

TEST_CASE("a fill on a weekend or holiday counts on the next trading day", "[trades][engine]") {
    TradesRig r;
    r.buy("AAPL", 100, 200.00, r.ny(2026, 10, 16, 15, 0));
    SECTION("Sunday's overnight session counts on Monday") {
        r.sell("AAPL", 100, 201.00, r.ny(2026, 10, 18, 21, 0));
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].close_date == QDate(2026, 10, 19));
        CHECK(t.closed[0].gross == Catch::Approx(100.00));
        CHECK(trades::hold_label(t.closed[0].hold()) == "2d 6h");
    }
    SECTION("Thanksgiving counts on the Friday after") {
        r.now = r.ny(2026, 12, 1, 12, 0);
        r.sell("AAPL", 100, 201.00, r.ny(2026, 11, 26, 20, 30));
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].close_date == QDate(2026, 11, 27));
    }
    SECTION("a Tuesday evening stays on Tuesday") {
        r.sell("AAPL", 100, 201.00, r.ny(2026, 10, 20, 21, 0));
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        CHECK(t.closed[0].close_date == QDate(2026, 10, 20));
    }
}

TEST_CASE("a fill that is neither an option nor a known US stock is skipped and counted", "[trades][engine]") {
    TradesRig r;
    add_v2(r);
    r.buy("ESZ6", 1, 6000.00, r.ny(2026, 10, 15, 11, 0));
    r.sell("ESZ6", 1, 6010.00, r.ny(2026, 10, 15, 12, 0));
    const auto n = r.normalised();
    REQUIRE(n.skipped.size() == 2);
    for (const auto& s : n.skipped) {
        CHECK(s.reason == trades::Skipped::Reason::OtherInstrument);
        CHECK(s.symbol == "ESZ6");
    }
    const auto t = r.build();
    REQUIRE(t.closed.size() == 1);
    CHECK(t.closed[0].symbol == kV2);
    const auto c = trades::completeness(t.open, {}, n.skipped.size());
    CHECK(c.skipped == 2);
}

TEST_CASE("a trade lands on its close date, also across a year end", "[trades][engine]") {
    TradesRig r;
    r.now = r.ny(2026, 1, 5, 12, 0);
    r.buy("MSFT", 10, 400.00, r.ny(2025, 12, 31, 15, 0));
    r.sell("MSFT", 10, 410.00, r.ny(2026, 1, 1, 10, 0));  // New Year's Day: counts on Friday 2 January
    const auto t = r.build();
    REQUIRE(t.closed.size() == 1);
    CHECK(t.closed[0].open_date == QDate(2025, 12, 31));
    CHECK(t.closed[0].close_date == QDate(2026, 1, 2));
    CHECK(trades::summarise(t.closed, TradesRig::selection({2025, 1, 1}, {2025, 12, 31})).trades == 0);
    const auto s = trades::summarise(t.closed, TradesRig::selection({2026, 1, 1}, {2026, 1, 5}));
    CHECK(s.trades == 1);
    CHECK(s.net == Catch::Approx(100.00));
}

TEST_CASE("statistics over a selection", "[trades][engine]") {
    TradesRig r;
    add_v10(r);
    const auto t = r.build();
    REQUIRE(t.closed.size() == 6);
    const auto sel = TradesRig::selection({2026, 1, 1}, {2026, 10, 19});
    const auto s = trades::summarise(t.closed, sel);
    CHECK(s.trades == 6);
    CHECK(s.net == Catch::Approx(852.45));
    CHECK(s.won == Catch::Approx(1104.40));
    CHECK(s.wins == 3);
    CHECK(s.lost == Catch::Approx(-251.95));
    CHECK(s.losses == 2);
    CHECK(s.scratches == 1);
    REQUIRE(s.win_rate);
    CHECK(*s.win_rate == Catch::Approx(0.60));
    REQUIRE(s.profit_factor);
    CHECK(*s.profit_factor == Catch::Approx(4.3834).margin(0.0001));
    CHECK(s.days == 3);
    CHECK(*s.avg_day == Catch::Approx(284.15));
    CHECK(*s.med_day == Catch::Approx(200.00));
    CHECK(*s.avg_win == Catch::Approx(368.1333).margin(0.0001));
    CHECK(*s.med_win == Catch::Approx(300.00));
    CHECK(*s.avg_loss == Catch::Approx(-125.975));
    CHECK(*s.med_loss == Catch::Approx(-125.975));
    CHECK(*s.avg_trade == Catch::Approx(142.075));
    CHECK(*s.med_trade == Catch::Approx(108.70));
    CHECK(s.max_drawdown == Catch::Approx(-151.95));
    CHECK(s.dd_peak == QDate(2026, 10, 15));
    CHECK(s.dd_trough == QDate(2026, 10, 16));
    REQUIRE(s.largest_win);
    CHECK(s.largest_win->net == Catch::Approx(587.00));
    CHECK(s.largest_win->contract == "SPY 582C 16 Oct 26");
    REQUIRE(s.largest_loss);
    CHECK(s.largest_loss->net == Catch::Approx(-151.95));
    CHECK(s.largest_loss->date == QDate(2026, 10, 16));
    CHECK(s.avg_hold);
    CHECK(s.med_hold);
    const auto curve = trades::cumulative(t.closed, sel);
    REQUIRE(curve.size() == 3);
    CHECK(curve[0].total == Catch::Approx(200.00));
    CHECK(curve[1].total == Catch::Approx(1004.40));
    CHECK(curve[2].total == Catch::Approx(852.45));
    const auto g = trades::month_grid(t.closed, sel, 2026, 10, r.env());
    CHECK(g.green == 2);
    CHECK(g.red == 1);
    CHECK(*g.win_ratio == Catch::Approx(2.0 / 3));
    CHECK(g.net == Catch::Approx(852.45));
    check_invariants(t, sel, r.env());
}

TEST_CASE("a month narrows the selection, and its curve starts at 0", "[trades][engine]") {
    TradesRig r;
    add_v10(r);
    r.buy("NVDA", 10, 100.00, r.ny(2026, 9, 30, 10, 0));
    r.sell("NVDA", 10, 105.00, r.ny(2026, 9, 30, 11, 0));
    const auto t = r.build();
    auto sel = TradesRig::selection({2026, 1, 1}, {2026, 10, 19});
    SECTION("October") {
        sel.month = 10;
        CHECK(sel.first() == QDate(2026, 10, 1));
        CHECK(sel.last() == QDate(2026, 10, 19));
        const auto s = trades::summarise(t.closed, sel);
        CHECK(s.net == Catch::Approx(852.45));
        CHECK(s.trades == 6);
        CHECK(s.max_drawdown == Catch::Approx(-151.95));
        const auto curve = trades::cumulative(t.closed, sel);
        REQUIRE(curve.size() == 3);
        CHECK(curve[0].total == Catch::Approx(200.00));
        CHECK(curve.back().total == Catch::Approx(852.45));
        check_invariants(t, sel, r.env());
    }
    SECTION("the whole year") {
        const auto s = trades::summarise(t.closed, sel);
        CHECK(s.net == Catch::Approx(902.45));
        CHECK(s.max_drawdown == Catch::Approx(-151.95));
        const auto curve = trades::cumulative(t.closed, sel);
        REQUIRE(curve.size() == 4);
        CHECK(curve[0].total == Catch::Approx(50.00));
        CHECK(curve[1].total == Catch::Approx(250.00));
        CHECK(curve[2].total == Catch::Approx(1054.40));
        CHECK(curve[3].total == Catch::Approx(902.45));
        CHECK(*trades::latest_month(t.closed, sel) == 10);
        check_invariants(t, sel, r.env());
    }
}

TEST_CASE("calls and puts, contracts and the 0DTE share count options only", "[trades][engine]") {
    TradesRig r;
    add_v10(r);
    const auto t = r.build();
    auto sel = TradesRig::selection({2026, 1, 1}, {2026, 10, 19});
    const auto cp = trades::calls_puts(t.closed, sel);
    CHECK(cp.calls.trades == 2);
    CHECK(cp.calls.net == Catch::Approx(435.05));
    CHECK(cp.calls.contracts == 13);
    CHECK(*cp.calls.win_rate == Catch::Approx(0.5));
    CHECK(cp.puts.trades == 1);
    CHECK(cp.puts.net == Catch::Approx(217.40));
    CHECK(cp.puts.contracts == 2);
    const auto s = trades::summarise(t.closed, sel);
    CHECK(s.option_trades == 3);
    CHECK(s.contracts == 15);
    CHECK(s.zero_dte == 2);
    CHECK(s.zero_dte_contracts == 5);
    sel.kind = trades::KindFilter::Stocks;
    const auto stocks = trades::summarise(t.closed, sel);
    CHECK(stocks.trades == 3);
    CHECK(stocks.option_trades == 0);
    CHECK(stocks.contracts == 0);
    CHECK(trades::calls_puts(t.closed, sel).calls.trades == 0);
    sel.kind = trades::KindFilter::Options;
    CHECK(trades::summarise(t.closed, sel).trades == 3);
    check_invariants(t, sel, r.env());
}

TEST_CASE("by ticker ranks underlyings by net and maps an OCC root to its underlying", "[trades][engine]") {
    TradesRig r;
    add_v10(r);
    // The master knows this SPXW contract's underlying is SPX; an adjusted root it doesn't know counts under its stock.
    r.master.insert("SPXW261015C05800000", {InstrumentKind::Option, 100, "SPX"});
    r.buy("SPXW261015C05800000", 1, 4.00, r.ny(2026, 10, 15, 10, 0));
    r.sell("SPXW261015C05800000", 1, 4.50, r.ny(2026, 10, 15, 10, 5));
    r.buy("AAPL1261016C00260000", 1, 1.00, r.ny(2026, 10, 15, 10, 0));
    r.sell("AAPL1261016C00260000", 1, 1.10, r.ny(2026, 10, 15, 10, 5));
    const auto t = r.build();
    const auto rows = trades::by_ticker(t.closed, TradesRig::selection({2026, 1, 1}, {2026, 10, 19}));
    QStringList names;
    for (const auto& row : rows) names << row.underlying;
    CHECK(names.join(",") == "SPY,QQQ,AAPL,SPX,TSLA");
    CHECK(rows[0].net == Catch::Approx(587.00));
    CHECK(rows[2].net == Catch::Approx(300 - 151.95 + 10));
    CHECK(rows[2].shares == 100);
    CHECK(rows[2].contracts == 4);
    CHECK(rows[4].net == Catch::Approx(-100.00));
    CHECK(*rows[0].win_rate == 1.0);
    const Trade* adj = only(t.closed, "AAPL1261016C00260000");
    REQUIRE(adj);
    CHECK(adj->multiplier_assumed);
    CHECK(trades::underlyings(t.closed, TradesRig::selection({2026, 1, 1}, {2026, 10, 19})).join(",") == "AAPL,QQQ,SPX,SPY,TSLA");
}

TEST_CASE("a selection covers one account only", "[trades][engine]") {
    TradesRig r;
    r.rows.clear();
    add_v2(r, "P1");
    for (auto& row : r.rows) row.paper = market::PaperFlag::Paper;
    const int n = r.rows.size();
    add_v2(r, "L1");
    for (int i = n; i < r.rows.size(); ++i) r.rows[i].paper = market::PaperFlag::Live;
    const auto t = r.build();
    REQUIRE(t.closed.size() == 2);
    const QDate a(2026, 1, 1), b(2026, 12, 31);
    CHECK(trades::summarise(t.closed, TradesRig::selection(a, b, "P1")).net == Catch::Approx(217.40));
    CHECK(trades::summarise(t.closed, TradesRig::selection(a, b, "L1")).net == Catch::Approx(217.40));
    trades::Selection none;
    none.from = a;
    none.to = b;
    CHECK(trades::summarise(t.closed, none).trades == 0);
    const auto accounts = trades::accounts(r.normalised().fills, r.env().is_demo);
    REQUIRE(accounts.size() == 2);
    CHECK(accounts[0].account == "L1");  // live first
    CHECK(accounts[0].paper == market::PaperFlag::Live);
    CHECK(accounts[1].paper == market::PaperFlag::Paper);
    CHECK(trades::default_account(accounts, "ib/P1")->account == "P1");
    CHECK(trades::default_account(accounts, "ib/gone")->account == "L1");
}

TEST_CASE("the demo broker's accounts are listed only when asked for", "[trades][engine]") {
    TradesRig r;
    r.exec("demo", "DEMO001", "AAPL", Side::Buy, 1, 1, r.ny(2026, 10, 15, 10, 0));
    r.buy("AAPL", 1, 1, r.ny(2026, 10, 15, 10, 0));
    const auto fills = r.normalised().fills;
    CHECK(trades::accounts(fills, r.env().is_demo).size() == 1);
    CHECK(trades::accounts(fills).size() == 2);
}

TEST_CASE("a month's grid has Monday-to-Friday columns and 4 or 5 rows", "[trades][engine]") {
    TradesRig r;
    const auto sel = TradesRig::selection({2026, 1, 1}, {2027, 12, 31});
    const trades::Trades none;
    SECTION("October 2026") {
        const auto g = trades::month_grid(none.closed, sel, 2026, 10, r.env());
        REQUIRE(g.rows.size() == 5);
        CHECK(g.rows[0].monday == QDate(2026, 9, 28));
        for (int i = 0; i < 3; ++i) CHECK_FALSE(g.rows[0].days[i].in_month);
        CHECK(g.rows[0].days[3].date == QDate(2026, 10, 1));
        CHECK(g.rows[0].days[3].in_month);
        QDate expected[] = {{2026, 9, 28}, {2026, 10, 5}, {2026, 10, 12}, {2026, 10, 19}, {2026, 10, 26}};
        for (int i = 0; i < 5; ++i) CHECK(g.rows[i].monday == expected[i]);
        CHECK(g.rows[4].days[4].date == QDate(2026, 10, 30));
        CHECK(g.rows[4].days[4].in_month);
    }
    SECTION("August 2026 starts on Monday the 3rd") {
        const auto g = trades::month_grid(none.closed, sel, 2026, 8, r.env());
        REQUIRE(g.rows.size() == 5);
        CHECK(g.rows[0].monday == QDate(2026, 8, 3));
        CHECK(g.rows[4].monday == QDate(2026, 8, 31));
        CHECK(g.rows[4].days[0].in_month);
        CHECK_FALSE(g.rows[4].days[1].in_month);
    }
    SECTION("February 2027 has exactly 4 rows") {
        const auto g = trades::month_grid(none.closed, sel, 2027, 2, r.env());
        REQUIRE(g.rows.size() == 4);
        CHECK(g.rows[0].monday == QDate(2027, 2, 1));
    }
}

TEST_CASE("the weekly totals and the day cells each sum to the month's net", "[trades][engine]") {
    TradesRig r;
    add_v10(r);
    r.buy("NVDA", 10, 100.00, r.ny(2026, 10, 26, 10, 0));
    r.sell("NVDA", 10, 98.00, r.ny(2026, 10, 30, 11, 0));
    r.now = r.ny(2026, 11, 2, 12, 0);
    const auto t = r.build();
    const auto sel = TradesRig::selection({2026, 1, 1}, {2026, 11, 2});
    const auto g = trades::month_grid(t.closed, sel, 2026, 10, r.env());
    CHECK(g.net == Catch::Approx(852.45 - 20.00));
    CHECK(g.rows[2].total == Catch::Approx(852.45));  // the week of 12 October
    CHECK(g.rows[4].total == Catch::Approx(-20.00));
    CHECK(g.rows[4].days[4].trades == 1);
    check_invariants(t, sel, r.env());
}

TEST_CASE("a holiday cell is named", "[trades][engine]") {
    TradesRig r;
    const auto g = trades::month_grid({}, TradesRig::selection({2026, 1, 1}, {2026, 12, 31}), 2026, 11, r.env());
    bool found = false;
    for (const auto& row : g.rows)
        for (const auto& c : row.days)
            if (c.date == QDate(2026, 11, 26)) {
                found = true;
                REQUIRE(c.holiday);
                CHECK(c.holiday->contains("Thanksgiving"));
            } else if (c.in_month) {
                CHECK_FALSE(c.holiday);
            }
    CHECK(found);
}

TEST_CASE("the year buttons are YTD and the two years before it, from today's date", "[trades][engine]") {
    const auto in_2026 = trades::timeframes(QDate(2026, 12, 14));
    REQUIRE(in_2026.size() == 3);
    CHECK(in_2026[0].label == "YTD");
    CHECK(in_2026[1].label == "2025");
    CHECK(in_2026[2].label == "2024");
    const auto tf = trades::timeframes(QDate(2027, 3, 5));
    REQUIRE(tf.size() == 3);
    CHECK(tf[0].label == "YTD");
    CHECK(tf[0].ytd);
    CHECK(tf[0].from == QDate(2027, 1, 1));
    CHECK(tf[0].to == QDate(2027, 3, 5));
    CHECK(tf[1].label == "2026");
    CHECK(tf[1].from == QDate(2026, 1, 1));
    CHECK(tf[1].to == QDate(2026, 12, 31));
    CHECK(tf[2].label == "2025");
    CHECK(trades::months(tf[0], QDate(2027, 3, 5)) == QVector<int>{1, 2, 3});
    CHECK(trades::months(tf[1], QDate(2027, 3, 5)).size() == 12);
}

TEST_CASE("completeness reports a contract the journal holds open and the broker's complete list doesn't", "[trades][engine]") {
    TradesRig r;
    r.buy("AAPL", 100, 200.00, r.ny(2026, 10, 15, 10, 0));
    r.buy("MSFT", 10, 400.00, r.ny(2026, 10, 15, 10, 0));
    const auto t = r.build();
    REQUIRE(t.open.size() == 2);
    market::PositionList list;
    list.complete = true;
    market::Position msft;
    msft.account = "DU1";
    msft.symbol = "MSFT";
    msft.kind = InstrumentKind::Stock;
    msft.qty = 10;
    list.positions.push_back(msft);
    market::Position nvda = msft;
    nvda.symbol = "NVDA";
    nvda.qty = -5;
    list.positions.push_back(nvda);
    const auto c = trades::completeness(t.open, {{"ib", list}}, 0);
    REQUIRE(c.differences.size() == 2);
    CHECK(c.differences[0].symbol == "AAPL");
    CHECK(c.differences[0].journal == 100);
    CHECK(c.differences[0].broker_qty == 0);
    CHECK(c.differences[1].symbol == "NVDA");
    CHECK(c.differences[1].broker_qty == -5);
    CHECK(c.not_compared.isEmpty());
    // An account the broker's login doesn't hold is not compared; nor is another account when one is chosen.
    CHECK(trades::completeness(t.open, {{"ib", list}}, 0, [](const QString&, const QString&) { return false; }).differences.isEmpty());
    CHECK(trades::completeness(t.open, {{"ib", list}}, 0, {}, "ib", "OTHER").differences.isEmpty());
}

TEST_CASE("an incomplete position list is not compared", "[trades][engine]") {
    TradesRig r;
    r.buy("AAPL", 100, 200.00, r.ny(2026, 10, 15, 10, 0));
    const auto t = r.build();
    market::PositionList list;  // not complete: not loaded yet
    const auto c = trades::completeness(t.open, {{"ib", list}}, 0);
    CHECK(c.differences.isEmpty());
    CHECK(c.not_compared == QStringList{"ib"});
    CHECK(trades::completeness(t.open, {}, 0).not_compared == QStringList{"ib"});
}

TEST_CASE("a position in another instrument is not a difference", "[trades][engine]") {
    TradesRig r;
    r.now = r.ny(2026, 10, 15, 12, 0);
    r.buy(kV1, 1, 2.00, r.ny(2026, 10, 15, 10, 0));
    const auto t = r.build();
    REQUIRE(t.open.size() == 1);
    market::PositionList list;
    list.complete = true;
    market::Position fut;
    fut.account = "DU1";
    fut.symbol = "ESZ6";
    fut.qty = 1;  // no kind: a future
    list.positions.push_back(fut);
    market::Position opt;
    opt.account = "DU1";
    opt.symbol = "SPY   261016C00582000";  // the padded form names the same contract
    opt.kind = InstrumentKind::Option;
    opt.qty = 1;
    list.positions.push_back(opt);
    CHECK(trades::completeness(t.open, {{"ib", list}}, 0).differences.isEmpty());
}

TEST_CASE("a trade's FIFO matches pair each opening fill with the fills that closed it, and sum to its gross", "[trades][engine]") {
    // 0016 (CV4): the chart lines follow these.
    auto sum = [](const Trade& t) {
        double g = 0;
        for (const auto& m : t.matches) g += m.gross;
        return g;
    };
    SECTION("a scaled trade (V1)") {
        TradesRig r;
        add_v1(r);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        const Trade& v1 = t.closed[0];
        REQUIRE(v1.legs.size() == 4);
        REQUIRE(v1.matches.size() == 3);
        auto check = [&](int i, int open_leg, int close_leg, double qty, double gross) {
            CHECK(v1.matches[i].open_leg == open_leg);
            CHECK(v1.matches[i].close_leg == close_leg);
            CHECK(v1.matches[i].qty == qty);
            CHECK(v1.matches[i].gross == Catch::Approx(gross));
        };
        check(0, 0, 2, 4, 400.00);  // F1 -> F3
        check(1, 0, 3, 1, 50.00);   // F1 -> F4
        check(2, 1, 3, 5, 150.00);  // F2 -> F4
        CHECK(v1.legs[0].fill_id == r.rows[0].id);
        CHECK(sum(v1) == Catch::Approx(v1.gross));
        CHECK(v1.gross == Catch::Approx(600.00));
    }
    SECTION("an open trade's matches are its closed part (V1 cut after F3)") {
        TradesRig r;
        add_v1(r, "DU1", 3);
        r.now = r.ny(2026, 10, 15, 12, 0);  // before the expiry's close
        const auto t = r.build();
        REQUIRE(t.open.size() == 1);
        const Trade& o = t.open[0];
        REQUIRE(o.matches.size() == 1);
        CHECK(o.matches[0].open_leg == 0);
        CHECK(o.matches[0].close_leg == 2);
        CHECK(o.matches[0].qty == 4);
        CHECK(sum(o) == Catch::Approx(o.realised));
    }
    SECTION("a fill through zero (V3)") {
        TradesRig r;
        const QString sym = "TSLA261016C00250000";
        r.buy(sym, 3, 4.00, r.ny(2026, 10, 15, 10, 0), 1.95);
        r.sell(sym, 5, 4.50, r.ny(2026, 10, 15, 10, 5), 3.25);
        r.buy(sym, 2, 4.20, r.ny(2026, 10, 15, 10, 9), 1.30);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 2);
        const Trade& t1 = t.closed[0];
        const Trade& t2 = t.closed[1];
        REQUIRE(t1.matches.size() == 1);
        CHECK(t1.matches[0].qty == 3);
        CHECK(t1.legs[t1.matches[0].close_leg].fill_id == t2.legs[t2.matches[0].open_leg].fill_id);  // the split fill
        CHECK(sum(t1) == Catch::Approx(t1.gross));
        REQUIRE(t2.matches.size() == 1);
        CHECK(t2.matches[0].qty == 2);
        CHECK(t2.matches[0].gross == Catch::Approx(60.00));
        CHECK(sum(t2) == Catch::Approx(t2.gross));
    }
    SECTION("an expiry close is a leg without a fill (V6)") {
        TradesRig r;
        add_v6(r);
        const auto t = r.build();
        REQUIRE(t.closed.size() == 1);
        const Trade& v6 = t.closed[0];
        REQUIRE(v6.matches.size() == 1);
        CHECK(v6.legs[v6.matches[0].close_leg].fill_id == 0);
        CHECK(v6.matches[0].gross == Catch::Approx(-150.00));
    }
}

TEST_CASE("an option whose root is a stock ending in a digit counts under that stock, and an adjusted class under its stock",
          "[trades][engine]") {
    TradesRig r;
    r.master.insert("DEMO1", {InstrumentKind::Stock, 1, {}});
    // DEMO1's option: the master knows the root as a stock, so it is its own underlying, and the order's multiplier stands.
    r.exec("ib", "DU1", "DEMO1261016C00152000", market::Side::Buy, 1, 1.00, r.ny(2026, 10, 15, 10), 0.65,
           market::PaperFlag::Paper, 100);
    r.exec("ib", "DU1", "DEMO1261016C00152000", market::Side::Sell, 1, 1.20, r.ny(2026, 10, 15, 11), 0.65,
           market::PaperFlag::Paper, 100);
    // AAPL1 isn't a stock: an adjusted class, under AAPL, its multiplier assumed.
    r.buy("AAPL1261016C00260000", 1, 1.00, r.ny(2026, 10, 15, 10));
    r.sell("AAPL1261016C00260000", 1, 1.10, r.ny(2026, 10, 15, 11));
    // Multipliers from the master, without the order's: a DEMO1 option's 100 stands (DEMO1 isn't an adjusted class), an
    // adjusted class's is flagged (its deliverable may differ). Neither says its underlying: the root decides, and an
    // adjusted class of a stock ending in a digit drops one digit (DEMO21 -> DEMO2).
    r.master.insert("DEMO1261016P00150000", {InstrumentKind::Option, 100, {}});
    r.master.insert("DEMO21261016C00400000", {InstrumentKind::Option, 100, {}});
    r.buy("DEMO1261016P00150000", 1, 2.00, r.ny(2026, 10, 15, 10));
    r.sell("DEMO1261016P00150000", 1, 2.50, r.ny(2026, 10, 15, 11));
    r.buy("DEMO21261016C00400000", 1, 1.00, r.ny(2026, 10, 15, 10));
    r.sell("DEMO21261016C00400000", 1, 1.30, r.ny(2026, 10, 15, 11));
    const auto t = r.build();
    const Trade* demo = only(t.closed, "DEMO1261016C00152000");
    REQUIRE(demo);
    CHECK(demo->underlying == "DEMO1");
    CHECK(demo->root == "DEMO1");
    CHECK_FALSE(demo->multiplier_assumed);
    CHECK(demo->gross == Catch::Approx(20.00));
    const Trade* adj = only(t.closed, "AAPL1261016C00260000");
    REQUIRE(adj);
    CHECK(adj->underlying == "AAPL");
    CHECK(adj->multiplier_assumed);
    const Trade* put = only(t.closed, "DEMO1261016P00150000");
    REQUIRE(put);
    CHECK(put->underlying == "DEMO1");
    CHECK_FALSE(put->multiplier_assumed);
    CHECK(put->gross == Catch::Approx(50.00));
    const Trade* d21 = only(t.closed, "DEMO21261016C00400000");
    REQUIRE(d21);
    CHECK(d21->underlying == "DEMO2");
    CHECK(d21->root == "DEMO21");
    CHECK(d21->multiplier_assumed);
}

TEST_CASE("an option closed by the estimate at expiry that the broker still lists isn't a difference", "[trades][engine]") {
    TradesRig r;
    add_v6(r);  // BUY 3, left to expire on 2026-10-16
    const auto t = r.build();  // today 2026-10-19
    REQUIRE(t.closed.size() == 1);
    REQUIRE(t.closed[0].expired);
    market::PositionList list;
    list.complete = true;
    market::Position p;
    p.account = "DU1";
    p.symbol = "AAPL  261016C00260000";  // the broker's OCC form, before its overnight expiry processing
    p.kind = InstrumentKind::Option;
    p.qty = 3;
    list.positions.push_back(p);
    CHECK(trades::completeness(t.open, {{"ib", list}}, 0, {}, {}, {}, t.closed).differences.isEmpty());
    // Without the closed trades it would differ; a different quantity still does.
    CHECK(trades::completeness(t.open, {{"ib", list}}, 0).differences.size() == 1);
    list.positions[0].qty = 5;
    CHECK(trades::completeness(t.open, {{"ib", list}}, 0, {}, {}, {}, t.closed).differences.size() == 1);
}

TEST_CASE("a trade's fee state follows the Fees column's order, and a cash-settled root counts under its index", "[trades][engine]") {
    // A trade whose opening fee was reported and whose closing fill has none and no rate (a broker whose reporting changed
    // between runs, as the demo's replace mode can): the Fees column says not reported, not reported-in-full.
    TradesRig r;
    r.buy("AAPL", 10, 100, r.ny(2026, 10, 15, 10, 0), 1.00);
    r.sell("AAPL", 10, 101, r.ny(2026, 10, 15, 11, 0), 1.00);
    auto n = r.normalised();
    REQUIRE(n.fills.size() == 2);
    n.fills[0].fee_state = trades::FeeState::Reported;
    n.fills[1].fee_state = trades::FeeState::NotReported;
    const auto t = trades::build_trades(n.fills, r.env());
    REQUIRE(t.closed.size() == 1);
    CHECK(t.closed[0].fee_state == trades::FeeState::NotReported);
    CHECK_FALSE(t.closed[0].fees_complete);
    // SPXW, unknown to the master, counts under SPX.
    TradesRig s;
    s.buy("SPXW261016C05800000", 1, 4.00, s.ny(2026, 10, 15, 10, 0), 1.00);
    s.sell("SPXW261016C05800000", 1, 5.00, s.ny(2026, 10, 15, 11, 0), 1.00);
    const auto ts = s.build();
    REQUIRE(ts.closed.size() == 1);
    CHECK(ts.closed[0].underlying == "SPX");
    CHECK(ts.closed[0].root == "SPXW");
}

TEST_CASE("a paper account's history start leaves out its earlier fills and skipped rows, never a live or unknown account's",
          "[trades][engine]") {
    TradesRig r;
    // Paper DU1: a round trip before the start, one after, and a skipped instrument on each side of it.
    r.buy("AAPL", 100, 200.00, r.ny(2026, 10, 14, 10, 0));
    r.sell("AAPL", 100, 202.00, r.ny(2026, 10, 14, 11, 0));
    r.buy("ESZ6", 1, 6000.00, r.ny(2026, 10, 14, 12, 0));
    r.buy("AAPL", 50, 210.00, r.ny(2026, 10, 16, 10, 0));
    r.sell("AAPL", 50, 209.00, r.ny(2026, 10, 16, 11, 0));
    r.buy("ESZ6", 1, 6020.00, r.ny(2026, 10, 16, 12, 0));
    // Live U2 and an account whose paper flag nothing gives (an outside order, no login): both before the start.
    r.exec("ib", "U2", "TSLA", Side::Buy, 10, 250, r.ny(2026, 10, 14, 10), 1.0, market::PaperFlag::Live);
    r.exec("ib", "U2", "TSLA", Side::Sell, 10, 255, r.ny(2026, 10, 14, 11), 1.0, market::PaperFlag::Live);
    r.exec("ib", "X9", "MSFT", Side::Buy, 5, 400, r.ny(2026, 10, 14, 10), 1.0, market::PaperFlag::Unknown);
    r.exec("ib", "X9", "MSFT", Side::Sell, 5, 401, r.ny(2026, 10, 14, 11), 1.0, market::PaperFlag::Unknown);
    const Millis start = r.ny(2026, 10, 15, 9, 0);
    trades::Env env = r.env();
    env.history_start = [start](const QString&, const QString&) -> std::optional<Millis> { return start; };  // every account

    auto n = trades::normalise(r.rows, env);
    REQUIRE(n.fills.size() == 8);
    REQUIRE(n.skipped.size() == 2);
    // The accounts listed before the start applies keep DU1, though all of its earlier trades go.
    const auto listed = trades::accounts(n.fills);
    trades::apply_history_start(n, env);
    CHECK(n.before_start == 2);
    REQUIRE(n.fills.size() == 6);
    for (const auto& f : n.fills)
        if (f.account == "DU1") CHECK(f.time >= start);
    REQUIRE(n.skipped.size() == 1);
    CHECK(n.skipped[0].time >= start);
    CHECK(n.skipped[0].paper == market::PaperFlag::Paper);
    CHECK(listed.size() == 3);

    const auto t = trades::build_trades(n.fills, env);
    REQUIRE(t.closed.size() == 3);
    int du1 = 0;
    for (const auto& c : t.closed) {
        if (c.account != "DU1") continue;
        ++du1;
        CHECK(c.qty == 50);
        CHECK(c.open_date == QDate(2026, 10, 16));
    }
    CHECK(du1 == 1);
    CHECK(t.open.isEmpty());

    // No start: nothing is left out.
    auto all = trades::normalise(r.rows, r.env());
    trades::apply_history_start(all, r.env());
    CHECK(all.before_start == 0);
    CHECK(all.fills.size() == 8);
}

TEST_CASE("a history start reads back from its setting text, and anything else is no start", "[trades][engine]") {
    CHECK(trades::history_start_key("ib", "DU1") == "trade_history_start.ib.DU1");
    CHECK(trades::parse_history_start("1766068200000") == Millis(1766068200000));
    CHECK(trades::parse_history_start(" 42 ") == Millis(42));
    CHECK_FALSE(trades::parse_history_start(""));
    CHECK_FALSE(trades::parse_history_start("0"));
    CHECK_FALSE(trades::parse_history_start("-5"));
    CHECK_FALSE(trades::parse_history_start("1.5"));
    CHECK_FALSE(trades::parse_history_start("soon"));
}
