// SPDX-License-Identifier: Apache-2.0
// SWA tests: stop and stop-limit orders through the order path (docs/bracket-orders-plan.md, B1): validation, the journal
// payload, the demo broker's trigger, amend and restart. The IB and Alpaca wire forms are in test_ib_orders.cpp and
// test_alpaca_trading.cpp, and every router's place, amend and cancel of a stop in the conformance suite. Synthetic only.
#include "test_support.hpp"
#include "trading_rig.hpp"

using namespace swa_test;
using swa::market::OrderType;

namespace {

swa::orders::Draft stop_draft(TradeRig& rig, Side side, double qty, double stop, double limit = kNaN) {
    auto d = rig.place(TradeRig::stock(), side, qty, limit);
    d.request.type = std::isfinite(limit) ? OrderType::StopLimit : OrderType::Stop;
    d.request.stop_price = stop;
    return d;
}

}  // namespace

TEST_CASE("order type codes and the journal payload carry stop types", "[trading][stop]") {
    for (auto t : {OrderType::Limit, OrderType::Market, OrderType::Stop, OrderType::StopLimit})
        CHECK(market::order_type_from_code(market::order_type_code(t)) == t);
    CHECK(market::order_type_code(OrderType::StopLimit) == "STP LMT");
    CHECK_FALSE(market::order_type_from_code("TRAIL").has_value());

    TradeRig rig;
    auto r = rig.request(TradeRig::stock(), Side::Sell, 10, 9.90);
    r.type = OrderType::StopLimit;
    r.stop_price = 9.95;
    const auto j = swa::orders::request_to_json(r);
    CHECK(j.value("type").toString() == "STP LMT");
    const auto back = swa::orders::request_from_json(j);
    CHECK(back.type == OrderType::StopLimit);
    CHECK(back.stop_price == Catch::Approx(9.95));
    CHECK(back.limit_price == Catch::Approx(9.90));

    // A limit order's payload has no stop key, so its hash is what it was before stop types existed.
    const auto lim = rig.request(TradeRig::stock(), Side::Buy, 10, 9.90);
    CHECK_FALSE(swa::orders::request_to_json(lim).contains("stop"));
    CHECK(std::isnan(swa::orders::request_from_json(swa::orders::request_to_json(lim)).stop_price));
}

TEST_CASE("validate checks a stop's price, its side of the market and a stop-limit's limit", "[trading][stop][validate]") {
    TradeRig rig;  // bid 10.00, ask 10.05

    SECTION("a buy stop above the ask and a sell stop below the bid pass") {
        auto i = rig.issues(stop_draft(rig, Side::Buy, 10, 10.20));
        CHECK(has(i, "stop.tick", Issue::Pass));
        CHECK(has(i, "stop.side", Issue::Pass));
        CHECK_FALSE(has(i, "price", Issue::Refusal));  // no limit price is asked of a stop
        i = rig.issues(stop_draft(rig, Side::Sell, 10, 9.80));
        CHECK(has(i, "stop.side", Issue::Pass));
    }
    SECTION("a stop on the wrong side of the market would trigger at once") {
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.05)), "stop.side", Issue::Refusal));
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 9.90)), "stop.side", Issue::Refusal));
        CHECK(has(rig.issues(stop_draft(rig, Side::Sell, 10, 10.00)), "stop.side", Issue::Refusal));
    }
    SECTION("the stop price must be above zero and on the tick ladder") {
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, kNaN)), "stop", Issue::Refusal));
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.203)), "stop.tick", Issue::Refusal));
    }
    SECTION("a buy stop-limit's limit can't be below its stop; a sell's can't be above it") {
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.20, 10.25)), "stoplimit.side", Issue::Refusal) == false);
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.20, 10.20)), "stoplimit.side", Issue::Refusal) == false);
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.20, 10.15)), "stoplimit.side", Issue::Refusal));
        CHECK(has(rig.issues(stop_draft(rig, Side::Sell, 10, 9.80, 9.75)), "stoplimit.side", Issue::Refusal) == false);
        CHECK(has(rig.issues(stop_draft(rig, Side::Sell, 10, 9.80, 9.85)), "stoplimit.side", Issue::Refusal));
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.20, 10.253)), "price.tick", Issue::Refusal));
    }
    SECTION("no quote: a notice on paper, a refusal live") {
        rig.have_quote = false;
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.20)), "stop.quote", Issue::Notice));
        rig.go_live();
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.20)), "stop.quote", Issue::Refusal));
    }
    SECTION("a stop isn't held to the regular session, as a market order is") {
        rig.session = false;
        CHECK_FALSE(has(rig.issues(stop_draft(rig, Side::Buy, 10, 10.20)), "market.session", Issue::Refusal));
    }
    SECTION("a stop's value is estimated at its stop, a stop-limit's at its limit") {
        // The default limit is $10,000 per order: 400 shares at a 30.00 stop is above it, at a 20.00 stop within it.
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 400, 30.00)), "limit.notional", Issue::Refusal));
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 400, 20.00)), "limit.ok", Issue::Pass));
        CHECK(has(rig.issues(stop_draft(rig, Side::Buy, 400, 20.00, 30.00)), "limit.notional", Issue::Refusal));
    }
}

TEST_CASE("a demo stop works until the market touches it, then fills; a stop-limit then trades as a limit", "[trading][stop]") {
    TradeRig rig;
    const auto s = rig.send(stop_draft(rig, Side::Buy, 10, 10.20));
    REQUIRE(s.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(s.order_ref).state == OrderState::Working; }));
    rig.broker->tick();
    spin(30);
    CHECK(rig.order(s.order_ref).state == OrderState::Working);  // ask 10.05: not touched

    const auto sl = rig.send(stop_draft(rig, Side::Buy, 10, 10.25, 10.28));
    REQUIRE(sl.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(sl.order_ref).state == OrderState::Working; }));

    rig.bid = 10.25;
    rig.ask = 10.30;  // touches both stops; 10.30 is above the stop-limit's 10.28 limit
    rig.broker->tick();
    REQUIRE(rig.spin_until([&] { return rig.order(s.order_ref).state == OrderState::Filled; }));
    CHECK(rig.order(s.order_ref).avg_fill() == Catch::Approx(10.30));
    spin(30);
    CHECK(rig.order(sl.order_ref).state == OrderState::Working);  // triggered, but the ask is above its limit

    rig.ask = 10.27;
    rig.broker->tick();
    REQUIRE(rig.spin_until([&] { return rig.order(sl.order_ref).state == OrderState::Filled; }));
    CHECK(rig.order(sl.order_ref).avg_fill() == Catch::Approx(10.27));
}

TEST_CASE("a stop's price is amended and survives a restart", "[trading][stop][amend]") {
    TradeRig rig;
    allow_short_stock(*rig.svc);
    const auto s = rig.send(stop_draft(rig, Side::Sell, 10, 9.80, 9.75));
    REQUIRE(s.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(s.order_ref).state == OrderState::Working; }));

    auto d = rig.svc->amend_draft(s.order_ref, 10, 9.70, 9.75);
    REQUIRE(d);
    CHECK(d->request.stop_price == Catch::Approx(9.75));
    CHECK(d->request.limit_price == Catch::Approx(9.70));
    CHECK(rig.svc->amend_draft(s.order_ref, 10, 9.75)->request.stop_price == Catch::Approx(9.80));  // no stop given: kept
    const auto a = rig.send(*d);
    REQUIRE(a.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(s.order_ref).request.stop_price == Catch::Approx(9.75); }));

    rig.restart();
    const auto& o = rig.order(s.order_ref);
    CHECK(o.request.type == OrderType::StopLimit);
    CHECK(o.request.stop_price == Catch::Approx(9.75));
    CHECK(o.request.limit_price == Catch::Approx(9.70));
}

TEST_CASE("an amend that changes only the stop isn't 'nothing to change'", "[trading][stop][amend]") {
    TradeRig rig;
    const auto s = rig.send(stop_draft(rig, Side::Buy, 10, 10.20));
    REQUIRE(s.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(s.order_ref).state == OrderState::Working; }));
    CHECK(has(rig.issues(*rig.svc->amend_draft(s.order_ref, 10, kNaN, 10.20)), "amend.nochange", Issue::Refusal));
    CHECK_FALSE(has(rig.issues(*rig.svc->amend_draft(s.order_ref, 10, kNaN, 10.30)), "amend.nochange", Issue::Refusal));
}

TEST_CASE("a triggered stop-limit's limit can be amended though the market is past its stop", "[trading][stop][amend]") {
    TradeRig rig;
    const auto s = rig.send(stop_draft(rig, Side::Buy, 10, 10.25, 10.28));
    REQUIRE(s.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(s.order_ref).state == OrderState::Working; }));
    rig.bid = 10.30;
    rig.ask = 10.35;  // past the stop and above the limit: triggered, not filled
    rig.broker->tick();
    spin(30);
    CHECK(rig.order(s.order_ref).state == OrderState::Working);
    auto i = rig.issues(*rig.svc->amend_draft(s.order_ref, 10, 10.30));  // the limit only
    CHECK_FALSE(has(i, "stop.side", Issue::Refusal));
    // A new stop is checked: one below the ask would trigger at once.
    i = rig.issues(*rig.svc->amend_draft(s.order_ref, 10, 10.30, 10.26));
    CHECK(has(i, "stop.side", Issue::Refusal));
}

TEST_CASE("a live stop is checked against a fresh real-time quote, as a live market order is", "[trading][stop][validate]") {
    TradeRig rig;  // bid 10.00, ask 10.05
    rig.go_live();
    SECTION("a fresh stream quote: checked and passed") {
        CHECK(has(rig.issues(stop_draft(rig, Side::Sell, 10, 9.80)), "stop.side", Issue::Pass));
    }
    SECTION("a delayed quote can't show the market is already past the stop") {
        rig.delayed = true;
        const auto i = rig.issues(stop_draft(rig, Side::Sell, 10, 9.80));
        CHECK(has(i, "stop.quote", Issue::Refusal));
        CHECK_FALSE(has(i, "stop.side", Issue::Pass));
    }
    SECTION("a quote older than the live market order's limit is refused, though display-fresh") {
        rig.quote_age = 10'000;  // above the default 5 s
        CHECK(has(rig.issues(stop_draft(rig, Side::Sell, 10, 9.80)), "stop.quote", Issue::Refusal));
    }
    SECTION("paper still uses the estimate") {
        rig.set_paper_flag(market::PaperFlag::Paper);
        rig.delayed = true;
        CHECK(has(rig.issues(stop_draft(rig, Side::Sell, 10, 9.80)), "stop.side", Issue::Pass));
    }
}

TEST_CASE("a live stop is not sent when its quote went stale between the submit and the write", "[trading][stop][gate]") {
    TradeRig rig;
    allow_short_stock(*rig.svc);
    rig.go_live();
    demo::DemoBroker::Faults f;
    f.delay_dispatch_ms = 60;  // the router waits before it writes
    rig.broker->set_faults(f);
    QString failed;
    QObject::connect(rig.svc.get(), &swa::orders::OrderService::dispatch_failed, [&](const QString&, const QString& m) { failed = m; });
    auto c = rig.svc->confirm(stop_draft(rig, Side::Sell, 10, 9.80), {});
    REQUIRE(c);
    const int before = rig.broker->dispatched();
    rig.svc->submit(*c);
    rig.clock += 10'000;  // the quote the op was checked on is now older than the live limit
    REQUIRE(rig.spin_until([&] { return !failed.isEmpty(); }));
    CHECK(failed.contains("quote went stale"));
    CHECK(rig.broker->dispatched() == before);
}

TEST_CASE("an app order whose type is changed outside the app shows the broker's order and can only be cancelled", "[trading][stop][outside]") {
    TradeRig rig;  // bid 10.00, ask 10.05
    allow_short_stock(*rig.svc);
    const auto s = rig.send(rig.place(TradeRig::stock(), Side::Sell, 10, 10.40));
    REQUIRE(s.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(s.order_ref).state == OrderState::Working; }));
    CHECK_FALSE(rig.order(s.order_ref).changed_outside);

    // The owner turns the limit sell into a stop at 9.80 in TWS: the broker's details now say STP.
    const QString id = rig.order(s.order_ref).broker_order_id;
    rig.broker->change_outside(id, OrderType::Stop, kNaN, 9.80);
    spin(30);
    {
        const auto& o = rig.order(s.order_ref);
        CHECK(o.changed_outside);
        CHECK(o.request.type == OrderType::Stop);
        CHECK(o.request.stop_price == Catch::Approx(9.80));
        CHECK(std::isnan(o.request.limit_price));
        CHECK(o.app_owned);  // still the app's order: its fills and netting are the app's
    }
    // An amend from the app would send LMT back: refused, whatever it asks.
    auto amend = rig.svc->amend_draft(s.order_ref, 10, kNaN, 9.70);
    REQUIRE(amend);
    CHECK(has(rig.issues(*amend), "order.changed_outside", Issue::Refusal));
    // A later report of the same type is ordinary: the stop the broker reports is shown.
    rig.broker->change_outside(id, OrderType::Stop, kNaN, 9.75);
    spin(30);
    CHECK(rig.order(s.order_ref).request.stop_price == Catch::Approx(9.75));

    SECTION("the mark survives a restart") {
        // Read straight from the journal, before the broker's reconciliation reports the order again.
        rig.svc.reset();
        rig.journal->flush();
        rig.journal.reset();
        rig.make_service();
        const auto* restored = rig.svc->order(s.order_ref);
        REQUIRE(restored);
        CHECK(restored->changed_outside);
        CHECK(restored->request.type == OrderType::Stop);
        CHECK(restored->request.stop_price == Catch::Approx(9.75));
        rig.spin_until([&] { return rig.svc->paper_of(rig.broker_id, rig.account) != market::PaperFlag::Unknown; });
        const auto& o = rig.order(s.order_ref);
        CHECK(o.changed_outside);
        CHECK(o.request.type == OrderType::Stop);
        CHECK(o.request.stop_price == Catch::Approx(9.75));
        CHECK(has(rig.issues(*rig.svc->amend_draft(s.order_ref, 10, kNaN, 9.70)), "order.changed_outside", Issue::Refusal));
    }
    SECTION("it can still be cancelled") {
        CHECK(rig.svc->cancel(s.order_ref).sent);
    }
}

TEST_CASE("an order the broker reports with its own type again is not marked changed", "[trading][stop][outside]") {
    TradeRig rig;
    allow_short_stock(*rig.svc);
    const auto s = rig.send(stop_draft(rig, Side::Sell, 10, 9.80));
    REQUIRE(s.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(s.order_ref).state == OrderState::Working; }));
    auto u = update_for(rig, s.order_ref, OrderState::Working);
    u.details = market::OrderDetails{"DEMO1", Side::Sell, 10, OrderType::Stop, kNaN, market::Tif::Day, 9.80};
    publish(rig, u);
    CHECK_FALSE(rig.order(s.order_ref).changed_outside);
    rig.restart();
    CHECK_FALSE(rig.order(s.order_ref).changed_outside);
}
