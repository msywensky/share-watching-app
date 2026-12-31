// SPDX-License-Identifier: Apache-2.0
// Phase 8: OrderService (validation, state machine, confirmation, dispatch and crash gates) and the order journal,
// against the demo broker. Synthetic only.
#include "test_support.hpp"

#include "trading_rig.hpp"

using namespace swa;
using namespace swa_test;
using market::OrderState;
using market::Side;
using swa::orders::Issue;


TEST_CASE("an order is recorded in the journal before it is sent, then works and fills", "[trading]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 10.05));
    REQUIRE(r.sent);
    CHECK(rig.journal->op_count(r.order_ref) == 1);
    CHECK(rig.broker->dispatched() == 1);
    CHECK(rig.order(r.order_ref).state == OrderState::Working);
    CHECK_FALSE(rig.order(r.order_ref).broker_order_id.isEmpty());
    rig.broker->tick();
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Filled; });
    CHECK(rig.order(r.order_ref).filled() == 10);
    CHECK(rig.order(r.order_ref).commission().has_value());
    const auto cur = rig.journal->current(r.order_ref);
    REQUIRE(cur);
    CHECK(cur->state == "filled");
    CHECK(cur->filled == 10);
    CHECK(rig.svc->position("demo", "DEMO001", "DEMO1") == 10.0);
}

TEST_CASE("validate refuses what the account, the broker or the contract does not allow", "[trading][validate]") {
    TradeRig rig;
    const auto stock = TradeRig::stock();
    SECTION("trading off for the account") {
        rig.svc->set_account_enabled("demo", "DEMO001", false);
        const auto list = rig.issues(rig.place(stock, Side::Buy, 10, 10.05));
        CHECK(has(list, "account.off", Issue::Refusal));
        CHECK_FALSE(rig.svc->confirm(rig.place(stock, Side::Buy, 10, 10.05), {}));
    }
    SECTION("an account the broker can't classify") {
        rig.set_paper_flag(market::PaperFlag::Unknown);
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 10, 10.05)), "account.unknown", Issue::Refusal));
    }
    SECTION("a live account before the sign-off, and after it") {
        rig.set_paper_flag(market::PaperFlag::Live);
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 10, 10.05)), "account.live", Issue::Refusal));
        rig.svc->set_live_signed_off(true);
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 10, 10.05)), "account.on", Issue::Pass));
    }
    SECTION("the router says trading is unavailable on its connection") {
        rig.broker->set_blocked("TWS is set to Read-Only API");
        const auto list = rig.issues(rig.place(stock, Side::Buy, 10, 10.05));
        REQUIRE(has(list, "broker.blocked", Issue::Refusal));
        CHECK(list.front().text.contains("Read-Only"));
    }
    SECTION("size and value limits") {
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 501, 10.05)), "limit.quantity", Issue::Refusal));
        rig.bid = 30.00;
        rig.ask = 30.05;
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 400, 30.05)), "limit.notional", Issue::Refusal));
        CHECK(has(rig.issues(rig.place(TradeRig::option(), Side::Buy, 11, 1.00)), "limit.quantity", Issue::Refusal));
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 100, 10.05)), "limit.ok", Issue::Pass));
    }
    SECTION("prices on the tick ladder, whole quantities") {
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 10, 10.055)), "price.tick", Issue::Refusal));
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 1.5, 10.05)), "quantity.whole", Issue::Refusal));
        CHECK(has(rig.issues(rig.place(TradeRig::option(), Side::Buy, 0.5, 1.00)), "quantity.whole", Issue::Refusal));
        CHECK(has(rig.issues(rig.place(TradeRig::option(), Side::Buy, 1, 3.02)), "price.tick", Issue::Refusal));  // 0.05 above 3
        CHECK(has(rig.issues(rig.place(TradeRig::option(), Side::Buy, 1, 3.05)), "price.tick", Issue::Pass));
    }
    SECTION("an adjusted option class") {
        CHECK(has(rig.issues(rig.place(TradeRig::option("DEMO21260116C00010000"), Side::Buy, 1, 1.00)), "contract.adjusted", Issue::Refusal));
    }
    CHECK(rig.broker->dispatched() == 0);
}

TEST_CASE("a live market order needs a fresh real-time quote; a paper one may use an estimate", "[trading][validate]") {
    TradeRig rig;
    const auto d = rig.place(TradeRig::stock(), Side::Buy, 10);
    CHECK_FALSE(has(rig.issues(d), "market.quote", Issue::Refusal));  // paper: estimate
    rig.stream = false;
    rig.quote_age = 60000;
    CHECK_FALSE(swa::orders::blocks(rig.issues(d), {}));
    rig.stream = true;
    rig.quote_age = 0;
    rig.go_live();
    rig.svc->set_account_enabled("demo", "DEMO001", true);
    CHECK(has(rig.issues(d), "market.quote", Issue::Pass));
    SECTION("no quote") {
        rig.have_quote = false;
        CHECK(has(rig.issues(d), "market.quote", Issue::Refusal));
    }
    SECTION("stale") {
        rig.quote_age = 16000;
        CHECK(has(rig.issues(d), "market.quote", Issue::Refusal));
    }
    SECTION("delayed") {
        rig.delayed = true;
        CHECK(has(rig.issues(d), "market.quote", Issue::Refusal));
    }
    SECTION("a snapshot, not the stream") {
        rig.stream = false;
        CHECK(has(rig.issues(d), "market.quote", Issue::Refusal));
    }
    SECTION("crossed") {
        rig.bid = 10.10;
        CHECK(has(rig.issues(d), "market.quote", Issue::Refusal));
    }
    SECTION("outside the regular session") {
        rig.session = false;
        CHECK(has(rig.issues(d), "market.session", Issue::Refusal));
    }
}

TEST_CASE("covered closes count working, pending and Unknown closes and skip the size limits", "[trading][validate]") {
    TradeRig rig;
    rig.bid = 30.00;
    rig.ask = 30.05;
    rig.broker->set_position("DEMO1", 1000, 25);
    rig.wait_position("DEMO1", 1000);
    const auto stock = TradeRig::stock();
    SECTION("a close above the limits needs no acknowledgement, on paper and live") {
        auto list = rig.issues(rig.place(stock, Side::Sell, 1000, 30.00));
        CHECK(has(list, "close.covered", Issue::Pass));
        CHECK_FALSE(swa::orders::blocks(list, {}));
        rig.go_live();
        list = rig.issues(rig.place(stock, Side::Sell, 1000, 30.00));
        CHECK(has(list, "close.covered", Issue::Pass));
        CHECK_FALSE(swa::orders::blocks(list, {}));
    }
    SECTION("more than the position is refused") {
        CHECK(has(rig.issues(rig.place(stock, Side::Sell, 1200, 30.00)), "close.over", Issue::Refusal));
    }
    SECTION("two closes can't together exceed the position") {
        const auto first = rig.send(rig.place(stock, Side::Sell, 600, 31.00));  // above the bid: works, doesn't fill
        REQUIRE(first.sent);
        CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 400);
        CHECK(has(rig.issues(rig.place(stock, Side::Sell, 500, 31.00)), "close.over", Issue::Refusal));
        CHECK(has(rig.issues(rig.place(stock, Side::Sell, 400, 31.05)), "close.covered", Issue::Pass));
    }
    SECTION("a working close entered outside the app counts too") {
        // A sell working in TWS against the same position: the shares it may sell are not the app's to close (RUNTIME_MODEL.md
        // §4.1; journey findings DOC-10).
        market::OrderUpdate outside;
        outside.handle = {"demo", {}, "903"};
        outside.state = OrderState::Working;
        outside.account = "DEMO001";
        outside.perm_ref = "p903";
        outside.app_owned = false;
        outside.details = market::OrderDetails{"DEMO1", Side::Sell, 250, market::OrderType::Limit, 32.0, market::Tif::Day};
        rig.hub.publish(market::OrdersTopic{"demo"}, outside);
        REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:p903") != nullptr; }));
        CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 750);
        CHECK(has(rig.issues(rig.place(stock, Side::Sell, 800, 31.00)), "close.over", Issue::Refusal));
        CHECK(has(rig.issues(rig.place(stock, Side::Sell, 750, 31.00)), "close.covered", Issue::Pass));
    }
    SECTION("an Unknown close still counts") {
        demo::DemoBroker::Faults f;
        f.drop_acks = true;
        rig.broker->set_faults(f);
        const auto first = rig.send(rig.place(stock, Side::Sell, 700, 31.00));
        REQUIRE(first.sent);
        rig.spin_until([&] { return rig.order(first.order_ref).state == OrderState::Unknown; });
        REQUIRE(rig.order(first.order_ref).state == OrderState::Unknown);
        CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 300);
        // And an Unknown order blocks a duplicate of itself.
        CHECK(has(rig.issues(rig.place(stock, Side::Sell, 100, 31.00)), "unknown.duplicate", Issue::Refusal));
    }
    SECTION("positions not loaded for this connection: nothing counts as a close") {
        rig.broker->publish_positions_incomplete();
        rig.wait_positions_incomplete();
        const auto list = rig.issues(rig.place(stock, Side::Sell, 1000, 30.00));
        CHECK(has(list, "positions.loading", Issue::Notice));
        CHECK(has(list, "limit.quantity", Issue::Refusal));
    }
    SECTION("closing a short option") {
        rig.broker->set_position("DEMO1260116C00010000", -5, 1.2, 100, true);
        rig.wait_position("DEMO1260116C00010000", -5);
        rig.bid = 1.00;
        rig.ask = 1.10;
        CHECK(has(rig.issues(rig.place(TradeRig::option(), Side::Buy, 5, 1.10)), "close.covered", Issue::Pass));
        CHECK(has(rig.issues(rig.place(TradeRig::option(), Side::Buy, 6, 1.10)), "close.over", Issue::Refusal));
    }
}

TEST_CASE("notices never block; the same order within 5 s asks first", "[trading][validate]") {
    TradeRig rig;
    auto list = rig.issues(rig.place(TradeRig::stock(), Side::Buy, 10, 10.60));  // 5.5% through the ask
    CHECK(has(list, "price.through", Issue::Notice));
    CHECK_FALSE(swa::orders::blocks(list, {}));
    rig.bid = 1.00;
    rig.ask = 1.30;
    list = rig.issues(rig.place(TradeRig::option(), Side::Buy, 1, 1.00));
    REQUIRE(has(list, "spread", Issue::Notice));
    for (const auto& i : list)
        if (i.code == "spread") CHECK(i.highlight);
    CHECK_FALSE(swa::orders::blocks(list, {}));

    rig.bid = 10.00;
    rig.ask = 10.05;
    const auto d = rig.place(TradeRig::stock(), Side::Buy, 10, 9.50);
    REQUIRE(rig.send(d).sent);
    list = rig.issues(d);
    CHECK(has(list, "duplicate", Issue::Warning));
    CHECK_FALSE(rig.svc->confirm(d, {}));
    CHECK(rig.svc->confirm(d, {"duplicate"}));
    rig.clock += 6000;
    CHECK_FALSE(has(rig.issues(d), "duplicate", Issue::Warning));
}

TEST_CASE("nothing is sent when anything changed between the confirmation and the dispatch", "[trading][gate]") {
    TradeRig rig;
    const auto d = rig.place(TradeRig::stock(), Side::Buy, 100, 10.05);
    auto c = rig.svc->confirm(d, {});
    REQUIRE(c);
    SECTION("the connection changed (reconnect)") {
        rig.broker->reconnect();
        rig.wait_reconnected();
        const auto r = rig.svc->submit(*c);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("connection changed"));
    }
    SECTION("the confirmation expired") {
        rig.clock += 31000;
        const auto r = rig.svc->submit(*c);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("expired"));
    }
    SECTION("the account's paper/live status changed") {
        rig.set_paper_flag(market::PaperFlag::Unknown);
        CHECK_FALSE(rig.svc->submit(*c).sent);
    }
    SECTION("a limit was lowered while it waited") {
        rig.svc->set_limits({10, 500, 500});
        CHECK_FALSE(rig.svc->submit(*c).sent);
    }
    SECTION("the order was changed after it was confirmed") {
        c->draft.request.quantity = 200;
        const auto r = rig.svc->submit(*c);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("changed since you confirmed"));
    }
    SECTION("a live market order lost its real-time quote") {
        rig.go_live();
        auto m = rig.svc->confirm(rig.place(TradeRig::stock(), Side::Buy, 10), {});
        REQUIRE(m);
        rig.stream = false;
        CHECK_FALSE(rig.svc->submit(*m).sent);
    }
    SECTION("the journal could not record the intent") {
        rig.journal->fail_next_commit();
        const auto r = rig.svc->submit(*c);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("journal"));
    }
    CHECK(rig.broker->dispatched() == 0);
    CHECK(rig.journal->op_count() == 0);
}

TEST_CASE("an amend keeps the order id; the new total must exceed what has filled", "[trading][amend]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString id = rig.order(r.order_ref).broker_order_id;
    auto a = rig.svc->amend_draft(r.order_ref, 10, 9.50);
    REQUIRE(a);
    REQUIRE(rig.send(*a).sent);
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; });
    CHECK(rig.order(r.order_ref).request.limit_price == 9.50);
    CHECK(rig.order(r.order_ref).broker_order_id == id);
    CHECK(rig.journal->op_count(r.order_ref) == 2);

    rig.broker->fill(id, 6, 9.50);
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::PartiallyFilled; });
    CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_ref, 5, 9.50)), "amend.quantity", Issue::Refusal));
    CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_ref, 6, 9.50)), "amend.quantity", Issue::Refusal));

    // A partial fill while the amend is in flight: kept, and the amend still lands.
    demo::DemoBroker::Faults f;
    f.delay_ms = 150;
    rig.broker->set_faults(f);
    REQUIRE(rig.send(*rig.svc->amend_draft(r.order_ref, 12, 9.50)).sent);
    CHECK(rig.order(r.order_ref).state == OrderState::PendingReplace);
    rig.broker->fill(id, 2, 9.50);
    rig.spin_until([&] { return rig.order(r.order_ref).state != OrderState::PendingReplace && rig.order(r.order_ref).filled() == 8; });
    CHECK(rig.order(r.order_ref).state == OrderState::PartiallyFilled);
    CHECK(rig.order(r.order_ref).filled() == 8);
    CHECK(rig.order(r.order_ref).request.quantity == 12);
}

TEST_CASE("on a broker that replaces, an amend makes a new order and the old one is Replaced", "[trading][amend]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;
    TradeRig rig(o);
    CHECK_FALSE(rig.broker->capabilities().preview);
    CHECK_FALSE(rig.broker->capabilities().modify_keeps_id);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const auto a = rig.send(*rig.svc->amend_draft(r.order_ref, 10, 9.50));
    REQUIRE(a.sent);
    CHECK(a.order_ref != r.order_ref);
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Replaced; });
    CHECK(rig.order(r.order_ref).state == OrderState::Replaced);
    CHECK(rig.order(r.order_ref).replaced_by == a.order_ref);
    CHECK(rig.order(a.order_ref).state == OrderState::Working);
    CHECK(rig.order(a.order_ref).replaces == r.order_ref);
    CHECK(rig.order(a.order_ref).request.limit_price == 9.50);
    CHECK_FALSE(rig.order(a.order_ref).commission().has_value());
}

TEST_CASE("cancel all working cancels only the app's orders in the chosen account", "[trading][gate]") {
    TradeRig rig;
    const auto a = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    const auto b = rig.send(rig.place(TradeRig::stock(), Side::Buy, 5, 8.00));
    REQUIRE((a.sent && b.sent));
    market::OrderUpdate outside;  // an order entered in TWS-like software outside the app
    outside.handle = {"demo", {}, "900"};
    outside.state = OrderState::Working;
    outside.account = "DEMO001";
    outside.perm_ref = "p900";
    outside.app_owned = false;
    outside.details = market::OrderDetails{"DEMO1", Side::Sell, 3, market::OrderType::Limit, 12.0, market::Tif::Day};
    rig.hub.publish(market::OrdersTopic{"demo"}, outside);
    REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:p900") != nullptr; }));
    const int before = rig.broker->dispatched();
    const auto sent = rig.svc->cancel_all_working("demo", "DEMO001");
    CHECK(sent.size() == 2);
    CHECK(rig.broker->dispatched() == before + 2);
    rig.spin_until([&] { return rig.order(a.order_ref).state == OrderState::Cancelled && rig.order(b.order_ref).state == OrderState::Cancelled; });
    CHECK(rig.order(a.order_ref).state == OrderState::Cancelled);
    CHECK(rig.order(b.order_ref).state == OrderState::Cancelled);
    CHECK(rig.order("ext:demo:p900").state == OrderState::Working);
    CHECK_FALSE(rig.order("ext:demo:p900").app_owned);
    CHECK(has(rig.svc->validate({market::OrderOp::Cancel, {}, "ext:demo:p900"}), "order.outside", Issue::Refusal));
}

TEST_CASE("no acknowledgement makes an order Unknown until the broker's reconciliation resolves it", "[trading][unknown]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.drop_acks = true;
    rig.broker->set_faults(f);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    CHECK(rig.order(r.order_ref).state == OrderState::Submitting);
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Unknown; });
    CHECK(rig.order(r.order_ref).state == OrderState::Unknown);
    CHECK(rig.svc->unknown_count() == 1);
    CHECK(rig.broker->dispatched() == 1);  // never resent
    rig.svc->reconcile();
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; });
    CHECK(rig.order(r.order_ref).state == OrderState::Working);
    CHECK(rig.svc->unknown_count() == 0);
}

TEST_CASE("duplicate, late and corrected executions merge without losing or doubling a fill", "[trading][journal]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.duplicate_events = true;
    rig.broker->set_faults(f);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 10.05));
    REQUIRE(r.sent);
    const QString id = rig.order(r.order_ref).broker_order_id;
    rig.broker->fill(id, 4, 10.00);
    rig.broker->fill(id, 6, 10.05);
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Filled; });
    CHECK(rig.order(r.order_ref).filled() == 10);
    CHECK(rig.order(r.order_ref).executions.size() == 2);
    // A late status from before the fill doesn't move it back.
    market::OrderUpdate late;
    late.handle = {"demo", r.order_ref, id};
    late.state = OrderState::Working;
    rig.hub.publish(market::OrdersTopic{"demo"}, late);
    spin(30);
    CHECK(rig.order(r.order_ref).state == OrderState::Filled);
    // The broker corrects the first execution from 4 to 3: it replaces, never adds.
    const QString first = rig.order(r.order_ref).executions.begin()->first;
    rig.broker->correct_execution(first, 3);
    rig.spin_until([&] { return rig.order(r.order_ref).executions.size() == 2 && !rig.order(r.order_ref).executions.count(first); });
    CHECK(rig.order(r.order_ref).filled() == 9);  // the correction lowers it: the status's 10 no longer counts once executions exist
    const auto cur = rig.journal->current(r.order_ref);
    REQUIRE(cur);
    CHECK(cur->filled == 9);
}

TEST_CASE("a router that refuses before the transmit leaves nothing working", "[trading][gate]") {
    TradeRig rig;
    QStringList failed;
    QObject::connect(rig.svc.get(), &swa::orders::OrderService::dispatch_failed, rig.svc.get(),
                     [&](const QString& ref, const QString&) { failed << ref; });
    demo::DemoBroker::Faults f;
    f.refuse_dispatch = true;
    SECTION("a place the router refuses at once is not reported as sent") {
        rig.broker->set_faults(f);
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        CHECK_FALSE(r.sent);  // refused inside dispatch(): the caller (the ticket) is told, not only the Orders panel
        CHECK(r.message.contains("Not transmitted"));
        REQUIRE_FALSE(r.order_ref.isEmpty());
        CHECK(rig.order(r.order_ref).state == OrderState::Rejected);
        CHECK(rig.order(r.order_ref).message.contains("Not transmitted"));
        CHECK(rig.journal->op_count(r.order_ref) == 1);  // recorded before it was handed over
        CHECK(failed == QStringList{r.order_ref});
        CHECK(rig.broker->dispatched() == 0);
    }
    SECTION("a cancel the router refuses at once is not reported as sent, and the order is as it was") {
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        REQUIRE(rig.order(r.order_ref).state == OrderState::Working);
        rig.broker->set_faults(f);
        const auto c = rig.svc->cancel(r.order_ref);
        CHECK_FALSE(c.sent);
        CHECK(c.message.contains("Not transmitted"));
        CHECK(rig.order(r.order_ref).state == OrderState::Working);
        CHECK(failed == QStringList{r.order_ref});
    }
}

TEST_CASE("a cancel waits until the broker has identified the order", "[trading][cancel]") {
    TradeRig rig;
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;  // handed to the router, never written: the broker has no id for it
    rig.broker->set_faults(hold);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::Submitting);
    CHECK(rig.order(r.order_ref).broker_order_id.isEmpty());
    CHECK_FALSE(rig.order(r.order_ref).cancellable());
    swa::orders::Draft d;
    d.kind = market::OrderOp::Cancel;
    d.target_ref = r.order_ref;
    CHECK(has(rig.issues(d), "order.notyet", Issue::Refusal));
    const auto c = rig.svc->cancel(r.order_ref);
    CHECK_FALSE(c.sent);
    CHECK(c.message.contains("hasn't identified"));
    CHECK(rig.journal->op_count(r.order_ref) == 1);  // nothing recorded for a cancel that couldn't be sent
    CHECK(rig.svc->cancel_all_working("demo", "DEMO001").isEmpty());
    CHECK(rig.order(r.order_ref).state == OrderState::Submitting);
}

TEST_CASE("an order filled by its executions alone reloads as filled", "[trading][journal]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));  // below the ask: it works
    REQUIRE(r.sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::Working);
    const QString id = rig.order(r.order_ref).broker_order_id;
    auto fill = [&](const QString& exec_id, double qty) {
        auto x = exec_for(exec_id, id, {}, qty);
        x.order_ref = r.order_ref;
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);  // no Filled status follows (the connection dropped)
        spin(30);
    };
    fill("e1", 4);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PartiallyFilled);
    auto cur = rig.journal->current(r.order_ref);
    REQUIRE(cur);
    CHECK(cur->state == "partially_filled");
    fill("e2", 6);
    REQUIRE(rig.order(r.order_ref).state == OrderState::Filled);
    cur = rig.journal->current(r.order_ref);
    REQUIRE(cur);
    CHECK(cur->state == "filled");  // the replay reaches the state the app holds
    CHECK(cur->filled == 10);
    rig.restart();
    CHECK(rig.order(r.order_ref).state == OrderState::Filled);  // not Unknown until the broker answers
    CHECK(rig.order(r.order_ref).filled() == 10);
}

TEST_CASE("changing a trading limit refuses an op confirmed under the old limits", "[trading][gate]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(2000);
    demo::DemoBroker::Faults slow;
    slow.delay_dispatch_ms = 300;  // the router waits before it writes (a contract lookup)
    rig.broker->set_faults(slow);
    const auto r = rig.submit(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::Submitting);
    auto l = rig.svc->limits();
    SECTION("a limit changed while the op waited: refused at the router's last look") {
        l.max_shares = 5;
        rig.svc->set_limits(l);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Rejected; }, 1500));
        CHECK(rig.order(r.order_ref).message.contains("changed while it waited"));
        CHECK(rig.broker->dispatched() == 0);
    }
    SECTION("the same limits saved again change nothing: the op is written") {
        rig.svc->set_limits(l);  // Settings → Trading saved with no limit changed
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; }, 1500));
        CHECK(rig.broker->dispatched() == 1);
    }
}

TEST_CASE("crash gate: no duplicate transmit, no lost fill, nothing silently disappears", "[trading][crash]") {
    SECTION("killed after the intent commit") {
        TradeRig rig;
        rig.svc->set_crash_hook([](swa::orders::OrderService::CrashPoint p) { return p == swa::orders::OrderService::CrashPoint::AfterIntent; });
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        CHECK(rig.broker->dispatched() == 0);
        rig.restart();
        REQUIRE(rig.svc->order(r.order_ref));
        CHECK(rig.order(r.order_ref).state == OrderState::Unknown);
        CHECK(rig.order(r.order_ref).maybe_sent);
        rig.svc->reconcile();
        rig.spin_until([&] { return !rig.order(r.order_ref).checked.isEmpty(); });
        CHECK(rig.order(r.order_ref).state == OrderState::Unknown);  // missing evidence is never Cancelled
        CHECK_FALSE(rig.order(r.order_ref).checked.isEmpty());
        CHECK(rig.broker->dispatched() == 0);  // never resent
        rig.svc->mark_resolved(r.order_ref);
        CHECK(rig.svc->unknown_count() == 0);
        rig.restart();
        CHECK(rig.svc->unknown_count() == 0);  // the resolution is in the journal
    }
    SECTION("killed after the socket write, before it was recorded as sent") {
        TradeRig rig;
        rig.svc->set_crash_hook([](swa::orders::OrderService::CrashPoint p) { return p == swa::orders::OrderService::CrashPoint::AfterTransmit; });
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        CHECK(rig.broker->dispatched() == 1);
        rig.svc.reset();
        rig.journal.reset();
        rig.make_service();
        // At start, before the broker answers: Unknown, "maybe sent".
        CHECK(rig.order(r.order_ref).state == OrderState::Unknown);
        CHECK(rig.order(r.order_ref).maybe_sent);
        // The connection's reconciliation finds it working (no manual step needed).
        rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; });
        CHECK(rig.order(r.order_ref).state == OrderState::Working);
        CHECK(rig.broker->dispatched() == 1);
    }
    SECTION("killed after a fill, before the fill was recorded") {
        TradeRig rig;
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        const QString id = rig.order(r.order_ref).broker_order_id;
        rig.svc.reset();  // the app is gone when the fill comes
        rig.broker->fill(id, 10, 9.00);
        spin(30);
        rig.journal.reset();
        rig.make_service();
        CHECK(rig.order(r.order_ref).state == OrderState::Unknown);
        rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Filled; });
        CHECK(rig.order(r.order_ref).state == OrderState::Filled);
        CHECK(rig.order(r.order_ref).filled() == 10);
        const auto cur = rig.journal->current(r.order_ref);
        REQUIRE(cur);
        CHECK(cur->filled == 10);
        CHECK(rig.broker->dispatched() == 1);
    }
}

TEST_CASE("Settings → Trading lists the login's accounts and keeps earlier ones, greyed", "[trading]") {
    TradeRig rig;
    auto list = rig.svc->accounts();
    REQUIRE(list.size() == 1);
    CHECK(list[0].on_login);
    CHECK(list[0].enabled);
    CHECK(list[0].paper == market::PaperFlag::Paper);
    rig.broker->stop();
    rig.spin_until([&] { return !rig.svc->accounts().isEmpty() && !rig.svc->accounts()[0].on_login; });
    list = rig.svc->accounts();
    REQUIRE(list.size() == 1);
    CHECK_FALSE(list[0].on_login);
    CHECK(list[0].enabled);  // its setting is kept
    // The accounts seen before are remembered across restarts.
    rig.restart();
    list = rig.svc->accounts();
    REQUIRE(list.size() == 1);
    CHECK(list[0].key() == "demo/DEMO001");
}

// ================================================================ review fixes: errors, amend acknowledgement, journal

TEST_CASE("only an update carrying the amend's details acknowledges an amend", "[trading][amend]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(3000);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;  // the amend goes nowhere: what the order does next is up to the updates we publish
    rig.broker->set_faults(hold);
    REQUIRE(rig.send(*rig.svc->amend_draft(r.order_ref, 12, 9.50)).sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PendingReplace);

    SECTION("a status with no details says nothing about the change") {
        publish(rig, update_for(rig, r.order_ref, OrderState::Working));
        CHECK(rig.order(r.order_ref).state == OrderState::PendingReplace);
        CHECK(rig.order(r.order_ref).request.quantity == 10);
    }
    SECTION("an openOrder with the old details doesn't either; one with the new details does") {
        auto u = update_for(rig, r.order_ref, OrderState::Working, "open_order");
        u.details = details_of(10, 9.00);
        publish(rig, u);
        CHECK(rig.order(r.order_ref).state == OrderState::PendingReplace);
        CHECK(rig.order(r.order_ref).request.quantity == 10);
        u.details = details_of(12, 9.50);
        publish(rig, u);
        CHECK(rig.order(r.order_ref).state == OrderState::Working);
        CHECK(rig.order(r.order_ref).request.quantity == 12);
        CHECK(rig.order(r.order_ref).request.limit_price == 9.50);
    }
    SECTION("a status that doesn't resolve the amend leaves the wait for the acknowledgement running") {
        rig.svc->set_ack_timeout_ms(1500);  // long enough for a slow machine to check PendingReplace before it ends
        // Re-arm with the short wait: a fresh amend, after the first one is refused.
        publish(rig, [&] {
            auto e = update_for(rig, r.order_ref, OrderState::Rejected, "error");
            e.message = "refused (110)";
            return e;
        }());
        REQUIRE(rig.order(r.order_ref).state == OrderState::Working);
        REQUIRE(rig.send(*rig.svc->amend_draft(r.order_ref, 13, 9.60)).sent);
        publish(rig, update_for(rig, r.order_ref, OrderState::Working));  // from before the amend
        CHECK(rig.order(r.order_ref).state == OrderState::PendingReplace);
        rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Unknown; }, 5000);
        CHECK(rig.order(r.order_ref).state == OrderState::Unknown);  // the timer was not stopped by the status
    }
}

TEST_CASE("an amend the broker refuses leaves the order working, in the journal and after a restart", "[trading][amend][errors]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(3000);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    rig.broker->set_faults(hold);
    REQUIRE(rig.send(*rig.svc->amend_draft(r.order_ref, 12, 9.50)).sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PendingReplace);
    // A status from before the amend, then the broker's refusal (an error that would end a new order).
    publish(rig, update_for(rig, r.order_ref, OrderState::Working));
    auto err = update_for(rig, r.order_ref, OrderState::Rejected, "error");
    err.message = "Order rejected (201)";
    publish(rig, err);
    CHECK(rig.order(r.order_ref).state == OrderState::Working);
    CHECK_FALSE(rig.order(r.order_ref).final_from_error);
    CHECK(rig.order(r.order_ref).request.quantity == 10);
    CHECK(rig.order(r.order_ref).request.limit_price == 9.00);
    const auto cur = rig.journal->current(r.order_ref);
    REQUIRE(cur);
    CHECK(cur->state == "working");  // the restored state is in the journal, not the error's Rejected

    rig.broker->set_faults({});
    rig.restart();
    REQUIRE(rig.svc->order(r.order_ref));
    CHECK(rig.order(r.order_ref).state != OrderState::Rejected);
    rig.svc->reconcile();
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; });
    CHECK(rig.order(r.order_ref).state == OrderState::Working);
    // The journal only knows the amend was sent; the broker's order is what it says it is.
    CHECK(rig.order(r.order_ref).request.quantity == 10);
    CHECK(rig.order(r.order_ref).request.limit_price == 9.00);
}

TEST_CASE("a refused cancel puts the order back, and a warning on a working order reconciles", "[trading][errors]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(3000);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    rig.broker->set_faults(hold);
    REQUIRE(rig.svc->cancel(r.order_ref).sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PendingCancel);
    auto refused = update_for(rig, r.order_ref, OrderState::Unknown, "error");
    refused.warning_only = true;
    refused.change_refused = true;
    refused.message = "Cancel attempted when order is not in a cancellable state (161)";
    publish(rig, refused);
    CHECK(rig.order(r.order_ref).state == OrderState::Working);
    CHECK(rig.order(r.order_ref).warning.contains("161"));
    // An error that ends a new order, while a cancel is pending, is the cancel's refusal too.
    REQUIRE(rig.svc->cancel(r.order_ref).sent);
    auto err = update_for(rig, r.order_ref, OrderState::Rejected, "error");
    publish(rig, err);
    CHECK(rig.order(r.order_ref).state == OrderState::Working);
}

TEST_CASE("an error's Rejected gives way to the broker's own evidence, also after a restart", "[trading][errors]") {
    TradeRig rig;
    // No acknowledgement yet (an error on an acknowledged order is not a rejection at all: see test_trading_fixes.cpp).
    demo::DemoBroker::Faults unacked;
    unacked.drop_acks = true;
    rig.broker->set_faults(unacked);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    auto err = update_for(rig, r.order_ref, OrderState::Rejected, "error");
    err.message = "something about the order (404)";
    SECTION("an open order that is working") {
        publish(rig, err);
        REQUIRE(rig.order(r.order_ref).state == OrderState::Rejected);
        CHECK(rig.order(r.order_ref).final_from_error);
        auto w = update_for(rig, r.order_ref, OrderState::Working, "open_order");
        w.details = details_of(10, 9.00);
        publish(rig, w);
        CHECK(rig.order(r.order_ref).state == OrderState::Working);
        CHECK_FALSE(rig.order(r.order_ref).final_from_error);
    }
    SECTION("an execution") {
        publish(rig, err);
        REQUIRE(rig.order(r.order_ref).state == OrderState::Rejected);
        rig.hub.publish(market::ExecutionsTopic{"demo"}, exec_for("x1", rig.order(r.order_ref).broker_order_id, "p1", 4));
        rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::PartiallyFilled; });
        CHECK(rig.order(r.order_ref).state == OrderState::PartiallyFilled);
        CHECK(rig.order(r.order_ref).filled() == 4);
    }
    SECTION("a restart: the reconciliation finds it working") {
        publish(rig, err);
        REQUIRE(rig.order(r.order_ref).state == OrderState::Rejected);
        rig.restart();
        rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; });
        CHECK(rig.order(r.order_ref).state == OrderState::Working);
    }
    SECTION("a Rejected the app itself decided stays final") {
        demo::DemoBroker::Faults f;
        f.refuse_dispatch = true;
        rig.broker->set_faults(f);
        const auto n = rig.send(rig.place(TradeRig::stock(), Side::Buy, 5, 8.00));
        REQUIRE(rig.order(n.order_ref).state == OrderState::Rejected);
        CHECK_FALSE(rig.order(n.order_ref).final_from_error);
        publish(rig, update_for(rig, n.order_ref, OrderState::Working));
        CHECK(rig.order(n.order_ref).state == OrderState::Rejected);
    }
}

TEST_CASE("an Inactive order is Unknown, not final: working evidence moves it on", "[trading][errors]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    auto inactive = update_for(rig, r.order_ref, OrderState::Unknown);  // what the IB router maps "Inactive" to
    inactive.broker_status = "Inactive";
    publish(rig, inactive);
    CHECK(rig.order(r.order_ref).state == OrderState::Unknown);
    CHECK(rig.svc->unknown_count() == 1);
    publish(rig, update_for(rig, r.order_ref, OrderState::Working));
    CHECK(rig.order(r.order_ref).state == OrderState::Working);
    CHECK(rig.svc->unknown_count() == 0);
}

TEST_CASE("a late status after a final one doesn't reload as Unknown", "[trading][journal]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 10.05));
    REQUIRE(r.sent);
    const QString id = rig.order(r.order_ref).broker_order_id;
    rig.broker->fill(id, 10, 10.05);
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Filled; });
    REQUIRE(rig.order(r.order_ref).state == OrderState::Filled);
    publish(rig, update_for(rig, r.order_ref, OrderState::Working));  // from before the fill, journaled and not applied
    CHECK(rig.order(r.order_ref).state == OrderState::Filled);
    rig.restart();
    REQUIRE(rig.svc->order(r.order_ref));
    CHECK(rig.order(r.order_ref).state == OrderState::Filled);
    CHECK(rig.order(r.order_ref).filled() == 10);
}

TEST_CASE("another client's execution with the same numeric order id is not credited to the app's order", "[trading][match]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString id = rig.order(r.order_ref).broker_order_id;
    const QString perm = rig.order(r.order_ref).perm_ref;
    REQUIRE_FALSE(perm.isEmpty());
    // Another client's order 1 (IB's ids are per client; the broker module writes them "c<client>:<id>").
    rig.hub.publish(market::ExecutionsTopic{"demo"}, exec_for("o1", "c5:" + id, "pOTHER", 3));
    REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:pOTHER") != nullptr; }));
    CHECK(rig.order(r.order_ref).filled() == 0);
    CHECK(rig.svc->order("ext:demo:pOTHER"));
    // The same bare id, but a different permanent reference: not ours either, whoever placed the order.
    rig.hub.publish(market::ExecutionsTopic{"demo"}, exec_for("o2", id, "pOTHER2", 2));
    spin(30);
    CHECK(rig.order(r.order_ref).filled() == 0);
    // The order's own execution.
    rig.hub.publish(market::ExecutionsTopic{"demo"}, exec_for("o3", id, perm, 4));
    rig.spin_until([&] { return rig.order(r.order_ref).filled() == 4; });
    CHECK(rig.order(r.order_ref).filled() == 4);
}

TEST_CASE("a closing fill stays in the netting until a position list as of a later time arrives", "[trading][validate][positions]") {
    TradeRig rig;
    const auto stock = TradeRig::stock();
    rig.bid = 30.00;
    rig.ask = 30.05;
    rig.broker->set_position("DEMO1", 10, 25);
    rig.wait_position("DEMO1", 10);
    const auto first = rig.send(rig.place(stock, Side::Sell, 6, 31.00));  // works, doesn't fill
    REQUIRE(first.sent);
    const QString id = rig.order(first.order_ref).broker_order_id;
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 4);

    // The broker reports the fill; its positions still say 10 (they lag the executions).
    const Millis fill_at = QDateTime::currentMSecsSinceEpoch() + 50;
    auto done = update_for(rig, first.order_ref, OrderState::Filled);
    done.filled = 6;
    market::Execution x = exec_for("c1", id, rig.order(first.order_ref).perm_ref, 6, fill_at);
    x.side = Side::Sell;
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    publish(rig, done);
    REQUIRE(rig.order(first.order_ref).state == OrderState::Filled);
    CHECK(rig.svc->position("demo", "DEMO001", "DEMO1") == 10.0);
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 4);  // before the fix: 10, and a second close of 10 was "covered"
    CHECK(has(rig.issues(rig.place(stock, Side::Sell, 10, 31.00)), "close.over", Issue::Refusal));
    CHECK(has(rig.issues(rig.place(stock, Side::Sell, 4, 31.00)), "close.covered", Issue::Pass));

    // A complete list as of a later time has it.
    market::PositionList list;
    list.complete = true;
    list.generation = rig.broker->connection_generation();
    list.time = fill_at + 5000;
    market::Position p;
    p.account = "DEMO001";
    p.symbol = "DEMO1";
    p.qty = 4;
    list.positions.push_back(p);
    rig.hub.publish(market::PositionsTopic{"demo"}, list);
    rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == std::optional<double>(4); });
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 4);  // 4 held, nothing netted twice
    CHECK(has(rig.issues(rig.place(stock, Side::Sell, 4, 31.00)), "close.covered", Issue::Pass));
}

TEST_CASE("a position list from another connection generation is not used", "[trading][positions]") {
    TradeRig rig;
    rig.broker->set_position("DEMO1", 10, 25);
    rig.wait_position("DEMO1", 10);
    REQUIRE(rig.svc->positions_complete("demo"));
    market::PositionList list;
    list.complete = true;
    list.generation = rig.broker->connection_generation() + 1;
    list.time = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(market::PositionsTopic{"demo"}, list);
    rig.wait_positions_incomplete();
    CHECK_FALSE(rig.svc->positions_complete("demo"));
    CHECK_FALSE(rig.svc->position("demo", "DEMO001", "DEMO1"));
    list.generation = rig.broker->connection_generation();
    rig.hub.publish(market::PositionsTopic{"demo"}, list);
    rig.wait_position("DEMO1", 0.0);
    CHECK(rig.svc->position("demo", "DEMO001", "DEMO1") == 0.0);
}

TEST_CASE("the wait for an acknowledgement starts when the order is handed over", "[trading][unknown]") {
    TradeRig rig;
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;  // a router that is still resolving the contract, with no timeout of its own
    rig.broker->set_faults(hold);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    CHECK(rig.order(r.order_ref).state == OrderState::Submitting);
    rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Unknown; });
    CHECK(rig.order(r.order_ref).state == OrderState::Unknown);
    CHECK(rig.broker->dispatched() == 0);  // never sent, never resent
}

TEST_CASE("a preview needs everything an order does before anything goes on the wire", "[trading][preview]") {
    TradeRig rig;
    auto preview = [&] {
        std::optional<market::OrderPreview> p;
        rig.svc->preview(rig.request(TradeRig::stock(), Side::Buy, 10, 9.00), [&](market::OrderPreview x) { p = x; });
        REQUIRE(p);
        return *p;
    };
    CHECK(preview().ok);
    SECTION("trading off for the account") {
        rig.svc->set_account_enabled("demo", "DEMO001", false);
        const auto p = preview();
        CHECK_FALSE(p.ok);
        CHECK(p.message.contains("Trading is off"));
    }
    SECTION("an account the broker can't classify") {
        rig.set_paper_flag(market::PaperFlag::Unknown);
        CHECK_FALSE(preview().ok);
    }
    SECTION("a live account before the sign-off") {
        rig.set_paper_flag(market::PaperFlag::Live);
        const auto p = preview();
        CHECK_FALSE(p.ok);
        CHECK(p.message.contains("sign-off"));
    }
    SECTION("a blocked router") {
        rig.broker->set_blocked("TWS is set to Read-Only API");
        const auto p = preview();
        CHECK_FALSE(p.ok);
        CHECK(p.message.contains("Read-Only"));
    }
}

TEST_CASE("a preview is shown and never stored", "[trading][preview]") {
    TradeRig rig;
    bool ok = false;
    rig.svc->preview(rig.request(TradeRig::stock(), Side::Buy, 10, 9.00), [&](market::OrderPreview p) { ok = p.ok; });
    REQUIRE(ok);
    rig.journal->flush();
    std::lock_guard lock(rig.user->mutex());
    for (const char* table : {"order_op", "order_event"}) {
        INFO(table);
        auto s = rig.user->db().prepare(QString("SELECT count(*) FROM %1").arg(table));
        REQUIRE(s.step());
        CHECK(s.i64(0) == 0);
    }
}

TEST_CASE("an outside order's row follows every update's details", "[trading][outside]") {
    TradeRig rig;
    market::OrderUpdate u;
    u.handle = {"demo", {}, "901"};
    u.state = OrderState::Working;
    u.account = "DEMO001";
    u.perm_ref = "p901";
    u.app_owned = false;
    u.details = market::OrderDetails{"DEMO1", Side::Sell, 3, market::OrderType::Limit, 12.0, market::Tif::Day};
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:p901") != nullptr; }));
    CHECK(rig.order("ext:demo:p901").request.quantity == 3);
    // Changed in TWS: another symbol, side, size and price on the same order.
    u.details = market::OrderDetails{"DEMO2", Side::Buy, 5, market::OrderType::Limit, 11.5, market::Tif::Day};
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    rig.spin_until([&] { return rig.order("ext:demo:p901").request.quantity == 5; });
    const auto& o = rig.order("ext:demo:p901");
    CHECK(o.request.instrument.code == "DEMO2");
    CHECK(o.request.side == Side::Buy);
    CHECK(o.request.quantity == 5);
    CHECK(o.request.limit_price == 11.5);
}

TEST_CASE("cancelling needs neither the trading switch nor the live sign-off, only a router that isn't blocked", "[trading][gate]") {
    TradeRig rig;
    const auto a = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    const auto b = rig.send(rig.place(TradeRig::stock(), Side::Buy, 5, 8.00));
    const auto c = rig.send(rig.place(TradeRig::stock(), Side::Buy, 4, 7.00));
    REQUIRE((a.sent && b.sent && c.sent));
    SECTION("trading switched off for the account") {
        rig.svc->set_account_enabled("demo", "DEMO001", false);
        CHECK_FALSE(swa::orders::blocks(rig.svc->validate({market::OrderOp::Cancel, {}, a.order_ref}), {}));
        CHECK(rig.svc->cancel(a.order_ref).sent);
        rig.spin_until([&] { return rig.order(a.order_ref).state == OrderState::Cancelled; });
        CHECK(rig.order(a.order_ref).state == OrderState::Cancelled);
        // ... and a new order is still refused.
        CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00)), "account.off", Issue::Refusal));
    }
    SECTION("a live account without the sign-off") {
        rig.go_live();
        rig.svc->set_live_signed_off(false);
        CHECK(rig.svc->cancel(a.order_ref).sent);
        rig.spin_until([&] { return rig.order(a.order_ref).state == OrderState::Cancelled; });
        CHECK(rig.order(a.order_ref).state == OrderState::Cancelled);
    }
    SECTION("a blocked router refuses it") {
        rig.broker->set_blocked("TWS is set to Read-Only API");
        const auto res = rig.svc->cancel(a.order_ref);
        CHECK_FALSE(res.sent);
        CHECK(has(res.issues, "broker.blocked", Issue::Refusal));
    }
    SECTION("cancel all includes an order whose amend is pending") {
        demo::DemoBroker::Faults hold;
        hold.hold_dispatch = true;
        rig.broker->set_faults(hold);
        rig.svc->set_ack_timeout_ms(3000);
        REQUIRE(rig.send(*rig.svc->amend_draft(b.order_ref, 6, 8.00)).sent);
        REQUIRE(rig.order(b.order_ref).state == OrderState::PendingReplace);
        rig.broker->set_faults({});
        const auto sent = rig.svc->cancel_all_working("demo", "DEMO001");
        CHECK(sent.size() == 3);
        CHECK(sent.contains(b.order_ref));
    }
}

TEST_CASE("the duplicate warning's text doesn't change as time passes", "[trading][validate]") {
    TradeRig rig;
    const auto d = rig.place(TradeRig::stock(), Side::Buy, 10, 9.50);
    REQUIRE(rig.send(d).sent);
    auto text = [&] {
        for (const auto& i : rig.issues(d))
            if (i.code == "duplicate") return i.text;
        return QString("none");
    };
    const QString first = text();
    REQUIRE(first != "none");
    rig.clock += 3000;
    CHECK(text() == first);
}

// ================================================================ Phase 8 item 9 gaps

TEST_CASE("an amend is not sent when anything changed between its confirmation and its dispatch", "[trading][gate][amend]") {
    TradeRig rig;
    const auto placed = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));  // works: the ask is 10.05
    REQUIRE(placed.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(placed.order_ref).state == OrderState::Working; }));
    const int dispatched = rig.broker->dispatched();
    REQUIRE(rig.journal->op_count(placed.order_ref) == 1);
    const auto draft = rig.svc->amend_draft(placed.order_ref, 20, 9.50);
    REQUIRE(draft);
    auto c = rig.svc->confirm(*draft, {});
    REQUIRE(c);
    swa::orders::SubmitResult r;
    SECTION("the connection changed (reconnect) while it was queued") {
        rig.broker->reconnect();
        rig.wait_reconnected();
        r = rig.svc->submit(*c);
        CHECK(r.message.contains("connection changed"));
    }
    SECTION("the confirmation expired while it was queued") {
        rig.clock += 31000;
        r = rig.svc->submit(*c);
        CHECK(r.message.contains("expired"));
    }
    SECTION("a limit was lowered while it was queued") {
        rig.svc->set_limits({10, 15, 500});  // the amend asks for 20 shares in total
        r = rig.svc->submit(*c);
        CHECK(has(r.issues, "limit.quantity", Issue::Refusal));
    }
    SECTION("the account's paper/live status changed while it was queued") {
        rig.set_paper_flag(market::PaperFlag::Unknown);
        r = rig.svc->submit(*c);
        CHECK(has(r.issues, "account.unknown", Issue::Refusal));
    }
    SECTION("trading was switched off for the account while it was queued") {
        rig.svc->set_account_enabled("demo", "DEMO001", false);
        r = rig.svc->submit(*c);
        CHECK(has(r.issues, "account.off", Issue::Refusal));
    }
    SECTION("the amend was edited after it was confirmed") {
        c->draft.request.limit_price = 9.55;
        r = rig.svc->submit(*c);
        CHECK(r.message.contains("changed since you confirmed"));
    }
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("Nothing was transmitted"));
    // Nothing went out, nothing was journaled, and the order is exactly as it was.
    CHECK(rig.broker->dispatched() == dispatched);
    CHECK(rig.journal->op_count(placed.order_ref) == 1);
    CHECK(rig.order(placed.order_ref).state == OrderState::Working);
    CHECK_FALSE(rig.order(placed.order_ref).pending_amend.has_value());
    CHECK(rig.order(placed.order_ref).request.quantity == 10);
    CHECK(rig.order(placed.order_ref).request.limit_price == 9.00);
}

TEST_CASE("an amend queued behind a partial fill still obeys the checks of its dispatch", "[trading][gate][amend]") {
    TradeRig rig;
    const auto placed = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(placed.sent);
    const QString id = rig.order(placed.order_ref).broker_order_id;
    const auto draft = rig.svc->amend_draft(placed.order_ref, 12, 9.50);
    REQUIRE(draft);
    auto c = rig.svc->confirm(*draft, {});
    REQUIRE(c);
    // A fill lands while the confirmation waits: the new total (12) must still exceed what has filled.
    rig.broker->fill(id, 9, 9.00);
    REQUIRE(rig.spin_until([&] { return rig.order(placed.order_ref).filled() == 9; }));
    const int dispatched = rig.broker->dispatched();
    CHECK(rig.svc->submit(*c).sent);  // 12 > 9: still valid, goes out
    CHECK(rig.broker->dispatched() == dispatched + 1);
    // And an amend whose total the fill has overtaken is refused at dispatch.
    rig.broker->fill(id, 2, 9.00);
    rig.spin_until([&] { return rig.order(placed.order_ref).filled() == 11; });
    const auto stale = rig.svc->amend_draft(placed.order_ref, 12, 9.75);
    REQUIRE(stale);
    auto c2 = rig.svc->confirm(*stale, {});
    REQUIRE(c2);
    rig.broker->fill(id, 1, 9.00);  // 12 filled: the order is done
    rig.spin_until([&] { return rig.order(placed.order_ref).state == OrderState::Filled; });
    const int before = rig.broker->dispatched();
    CHECK_FALSE(rig.svc->submit(*c2).sent);
    CHECK(rig.broker->dispatched() == before);
}

TEST_CASE("a market order is not sent when the regular-session check changed between confirmation and dispatch", "[trading][gate]") {
    const bool live = GENERATE(false, true);
    const bool calendar_unknown = GENERATE(false, true);  // else the regular session simply ended
    CAPTURE(live, calendar_unknown);
    TradeRig rig;
    if (live) rig.go_live();
    const auto d = rig.place(TradeRig::stock(), Side::Buy, 10);
    auto c = rig.svc->confirm(d, {});
    REQUIRE(c);
    if (calendar_unknown) rig.session_known = false;
    else rig.session = false;
    const auto r = rig.svc->submit(*c);
    CHECK_FALSE(r.sent);
    CHECK(has(r.issues, "market.session", Issue::Refusal));
    CHECK(r.message.contains("Nothing was transmitted"));
    CHECK(rig.broker->dispatched() == 0);
    CHECK(rig.journal->op_count() == 0);
    CHECK(rig.svc->orders().empty());
    // The same confirmation goes out once the session is open again: it was the check that stopped it, nothing else.
    rig.session = true;
    rig.session_known = true;
    CHECK(rig.svc->submit(*c).sent);
}

TEST_CASE("a delayed quote read through the order service's own quote path refuses a live market order", "[trading][validate][quotes]") {
    TradeRig rig;
    rig.use_hub_quotes();
    swa_test::TempStores ts;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(rig.hub, cal);
    const auto stock = TradeRig::stock();
    const auto option = TradeRig::option();
    // An option's price is QuoteService's snapshot, built from its OptionTickTopic while it is held (as a ticket holds it).
    const auto option_price = quotes.hold(option);
    auto stock_quote = [&](bool delayed_flag, bool streamed = true) {
        hub::QuoteSnapshot snap;
        snap.instrument = stock.id;
        snap.bid = rig.bid;
        snap.ask = rig.ask;
        snap.last = (rig.bid + rig.ask) / 2;
        snap.quote_time = snap.time = rig.clock;
        snap.quote_origin = snap.last_origin = streamed ? hub::FieldOrigin::Stream : hub::FieldOrigin::Snapshot;
        snap.quote_delayed = delayed_flag;
        snap.provider = "test";
        rig.hub.publish(hub::SnapshotTopic{stock.id}, snap);
    };
    auto option_quote = [&](bool delayed_flag) {
        hub::OptionTick t;
        t.instrument = option.id;
        t.bid = {1.00, rig.clock, hub::FieldOrigin::Stream};
        t.ask = {1.05, rig.clock, hub::FieldOrigin::Stream};
        t.delayed = delayed_flag;
        t.provider = "test";
        rig.hub.publish(hub::OptionTickTopic{option.id}, t);
        // QuoteService takes the tick on the event loop: wait until its snapshot shows it.
        REQUIRE(rig.spin_until([&] {
            const auto s = quotes.snapshot(option.id);
            return s && s->quote_delayed == delayed_flag && std::isfinite(s->bid);
        }));
    };
    auto feed = [&](InstrumentId id, const QString& state) { rig.hub.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, state, {}}); };
    const auto stock_order = rig.place(stock, Side::Buy, 10);
    const auto option_order = rig.place(option, Side::Buy, 1);

    SECTION("with nothing published there is no quote") {
        CHECK_FALSE(rig.svc->quote(stock));
        const auto q = rig.svc->quote(option);  // held, but no tick yet: the snapshot has no bid or ask
        CHECK_FALSE((q && std::isfinite(q->bid)));
    }
    SECTION("live: a fresh stream quote passes (the control)") {
        stock_quote(false);
        option_quote(false);
        feed(stock.id, "live");
        rig.go_live();
        REQUIRE(rig.svc->quote(stock));
        CHECK_FALSE(rig.svc->quote(stock)->delayed);
        CHECK(has(rig.issues(stock_order), "market.quote", Issue::Pass));
        CHECK(has(rig.issues(option_order), "market.quote", Issue::Pass));
    }
    SECTION("a snapshot's quote_delayed") {
        stock_quote(true);
        REQUIRE(rig.svc->quote(stock));
        CHECK(rig.svc->quote(stock)->delayed);
        rig.go_live();
        const auto list = rig.issues(stock_order);
        REQUIRE(has(list, "market.quote", Issue::Refusal));
        CHECK(swa::orders::blocks(list, {}));
        for (const auto& i : list)
            if (i.code == "market.quote") CHECK(i.text.contains("delayed"));
        CHECK_FALSE(rig.svc->confirm(stock_order, {}));
    }
    SECTION("an option tick's delayed flag") {
        option_quote(true);
        REQUIRE(rig.svc->quote(option));
        CHECK(rig.svc->quote(option)->delayed);
        rig.go_live();
        CHECK(has(rig.issues(option_order), "market.quote", Issue::Refusal));
        CHECK_FALSE(rig.svc->confirm(option_order, {}));
    }
    SECTION("the instrument's feed status says delayed, whatever the quote claims") {
        stock_quote(false);
        option_quote(false);
        feed(stock.id, "delayed");
        feed(option.id, "delayed");
        REQUIRE(rig.svc->quote(stock));
        CHECK(rig.svc->quote(stock)->delayed);
        rig.go_live();
        CHECK(has(rig.issues(stock_order), "market.quote", Issue::Refusal));
        CHECK(has(rig.issues(option_order), "market.quote", Issue::Refusal));
    }
    SECTION("a snapshot quote that is not delayed is still not good enough for a live market order") {
        stock_quote(false, false);
        rig.go_live();
        CHECK(has(rig.issues(stock_order), "market.quote", Issue::Refusal));
    }
    SECTION("paper: a delayed quote only prices the estimate and shows a notice") {
        stock_quote(true);
        option_quote(true);
        feed(stock.id, "delayed");
        const auto s = rig.issues(stock_order), o = rig.issues(option_order);
        CHECK_FALSE(has(s, "market.quote", Issue::Refusal));
        CHECK_FALSE(has(o, "market.quote", Issue::Refusal));
        CHECK_FALSE(swa::orders::blocks(s, {}));
        CHECK_FALSE(swa::orders::blocks(o, {}));
        CHECK(has(s, "quote.delayed", Issue::Notice));
        CHECK(has(o, "quote.delayed", Issue::Notice));
        CHECK(rig.svc->confirm(stock_order, {}));
    }
    SECTION("paper: with no quote at all the order can't be valued against the limits") {
        const auto s = rig.issues(stock_order);
        CHECK(has(s, "limit.notional.unknown", Issue::Refusal));
    }
}

TEST_CASE("the delayed flag a provider publishes reaches the snapshot the order service reads", "[trading][validate][quotes]") {
    TradeRig rig;
    rig.use_hub_quotes();
    swa_test::TempStores ts;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(rig.hub, cal);
    const auto stock = TradeRig::stock();
    quotes.watch(stock);
    hub::QuoteEvent q;  // what IbLiveProvider publishes for delayed bid/ask ticks
    q.instrument = stock.id;
    q.bid = rig.bid;
    q.ask = rig.ask;
    q.time = rig.clock;
    q.origin = hub::FieldOrigin::Stream;
    q.delayed = true;
    q.provider = "ib";
    rig.hub.publish(hub::QuoteTopic{stock.id}, q);
    REQUIRE(rig.spin_until([&] { return quotes.snapshot(stock.id).has_value() && quotes.snapshot(stock.id)->quote_delayed; }));
    // QuoteService publishes SnapshotTopic on its own cadence: wait for the order service's view of it.
    REQUIRE(rig.spin_until([&] { return rig.svc->quote(stock).has_value(); }, 2000));
    CHECK(rig.svc->quote(stock)->delayed);
    rig.go_live();
    CHECK(has(rig.issues(rig.place(stock, Side::Buy, 10)), "market.quote", Issue::Refusal));
    // Real-time data again: the flag follows, and the quote is good enough.
    q.delayed = false;
    q.time = rig.clock;
    rig.hub.publish(hub::QuoteTopic{stock.id}, q);
    REQUIRE(rig.spin_until([&] { return rig.svc->quote(stock) && !rig.svc->quote(stock)->delayed; }, 2000));
    CHECK(has(rig.issues(rig.place(stock, Side::Buy, 10)), "market.quote", Issue::Pass));
}

TEST_CASE("a restored order takes the instrument the current store knows, by code", "[trading][journal]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    // The store was rebuilt, so the same symbol has another id now.
    rig.master_lookup = [](const Instrument& stored) -> std::optional<Instrument> {
        Instrument in = stored;
        in.id = 77;
        return in;
    };
    rig.restart();
    const auto* o = rig.svc->order(r.order_ref);
    REQUIRE(o);
    CHECK(o->request.instrument.id == 77);
    CHECK(o->request.instrument.code == "DEMO1");
}

TEST_CASE("a restored order the current store doesn't know keeps no instrument id and can't be amended", "[trading][journal]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    rig.master_lookup = [](const Instrument&) -> std::optional<Instrument> { return std::nullopt; };
    rig.restart();
    const auto* o = rig.svc->order(r.order_ref);
    REQUIRE(o);
    CHECK(o->request.instrument.id == 0);
    CHECK(o->request.instrument.code == "DEMO1");  // still shown by its symbol
    const auto d = rig.svc->amend_draft(r.order_ref, 12, 9.10);
    REQUIRE(d);
    CHECK(has(rig.svc->validate(*d), "order.instrument", Issue::Refusal));
}

TEST_CASE("the journal reports an order's state as the app holds it, also after a late status", "[trading][journal]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 10.05));
    REQUIRE(r.sent);
    const QString id = rig.order(r.order_ref).broker_order_id;
    rig.broker->fill(id, 4, 10.00);
    rig.broker->fill(id, 6, 10.05);
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Filled; }));
    // A late status after the fill: the app keeps Filled, and the journal must say the same.
    market::OrderUpdate late;
    late.handle = {"demo", r.order_ref, id};
    late.state = OrderState::Working;
    rig.hub.publish(market::OrdersTopic{"demo"}, late);
    spin(30);
    REQUIRE(rig.order(r.order_ref).state == OrderState::Filled);
    const auto cur = rig.journal->current(r.order_ref);
    REQUIRE(cur);
    CHECK(cur->state == market::order_state_key(OrderState::Filled));
    CHECK(cur->filled == 10);
    // The journal's replay agrees with the app after a restart too.
    rig.restart();
    CHECK(rig.order(r.order_ref).state == OrderState::Filled);
}

// ================================================================ journey findings, batch 2: echoes
namespace {

int event_rows(TradeRig& rig, const QString& ref) {
    rig.journal->flush();
    std::lock_guard lock(rig.user->mutex());
    auto s = rig.user->db().prepare("SELECT count(*) FROM order_event WHERE order_ref = ?1");
    s.bind(1, ref);
    return s.step() ? int(s.i64(0)) : 0;
}

}  // namespace

TEST_CASE("an unchanged report doesn't refuse an op waiting at the router; a changed order does", "[trading][gate]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(2000);
    const auto a = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(rig.order(a.order_ref).state == OrderState::Working);
    demo::DemoBroker::Faults slow;
    slow.delay_dispatch_ms = 300;  // the next op waits at the router (a contract lookup)
    rig.broker->set_faults(slow);
    const auto b = rig.submit(rig.place(TradeRig::stock(), Side::Buy, 5, 8.00));
    REQUIRE(b.sent);
    REQUIRE(rig.order(b.order_ref).state == OrderState::Submitting);
    SECTION("a reconcile republishes the working order unchanged: the op is written") {
        rig.svc->reconcile("demo");  // what opening the Orders panel does
        REQUIRE(rig.spin_until([&] { return rig.order(b.order_ref).state == OrderState::Working; }, 1500));
        CHECK(rig.broker->dispatched() == 2);
    }
    SECTION("the working order part-fills meanwhile: the op is refused") {
        auto x = exec_for("e1", rig.order(a.order_ref).broker_order_id, {}, 4);
        x.order_ref = a.order_ref;
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        REQUIRE(rig.spin_until([&] { return rig.order(b.order_ref).state == OrderState::Rejected; }, 1500));
        CHECK(rig.order(b.order_ref).message.contains("changed while it waited"));
        CHECK(rig.broker->dispatched() == 1);
    }
}

TEST_CASE("a reconcile adds nothing to the journal for orders and executions that haven't changed", "[trading][journal]") {
    TradeRig rig;
    const auto a = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(rig.order(a.order_ref).state == OrderState::Working);
    const QString id = rig.order(a.order_ref).broker_order_id;
    rig.broker->fill(id, 4, 9.00);
    REQUIRE(rig.spin_until([&] { return rig.order(a.order_ref).state == OrderState::PartiallyFilled && rig.order(a.order_ref).filled() == 4; }));
    spin(30);
    int executions_changed = 0;
    QObject::connect(rig.svc.get(), &swa::orders::OrderService::executions_changed, rig.svc.get(), [&] { ++executions_changed; });
    const int rows = event_rows(rig, a.order_ref);
    rig.svc->reconcile("demo");
    spin(50);
    CHECK(event_rows(rig, a.order_ref) == rows);  // the same status and the same execution again: nothing appended
    CHECK(executions_changed == 0);              // nor does the portfolio rebuild its transactions
    CHECK(rig.order(a.order_ref).state == OrderState::PartiallyFilled);
    // Something new is still journaled and signalled: two executions in one turn, one signal.
    auto x1 = exec_for("x1", id, {}, 1);
    auto x2 = exec_for("x2", id, {}, 1);
    x1.order_ref = x2.order_ref = a.order_ref;
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x1);
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x2);
    spin(30);
    CHECK(rig.order(a.order_ref).filled() == 6);
    CHECK(event_rows(rig, a.order_ref) > rows);
    CHECK(executions_changed == 1);
}

// ================================================================ journey findings, batch 3: replaces and outside orders
TEST_CASE("an unanswered replace doesn't leave the replaced order pending: the app asks the broker", "[trading][amend]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;  // an amend is a new order, as on Alpaca
    TradeRig rig(o);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(rig.order(r.order_ref).state == OrderState::Working);
    demo::DemoBroker::Faults quiet;
    quiet.drop_acks = true;  // the broker replaces the order but reports nothing
    rig.broker->set_faults(quiet);
    const auto a = rig.send(*rig.svc->amend_draft(r.order_ref, 10, 9.10));
    REQUIRE(a.sent);
    REQUIRE(a.order_ref != r.order_ref);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PendingReplace);
    // Both waits end (200 ms in the rig). The replaced order is not left pending: the reconcile its timeout starts finds it
    // replaced, and the replacement working.
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Replaced; }, 2000));
    CHECK(rig.spin_until([&] { return rig.order(a.order_ref).state == OrderState::Working; }, 1000));
}

TEST_CASE("a report of the app's own order that isn't in memory reads the order from the journal", "[trading][journal]") {
    TradeRig rig;
    // An order the app placed and saw filled last year (by the wall clock, which a restart's cut-off runs on): journaled as
    // the running app would have, and not read back at the next start.
    const Millis then = QDateTime(QDate(QDate::currentDate().year() - 1, 12, 1), QTime(12, 0)).toMSecsSinceEpoch();
    const QString ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    market::OrderOp op;
    op.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    op.kind = market::OrderOp::Place;
    op.account = rig.account;
    op.request.broker = rig.broker_id;
    op.request.account = rig.account;
    op.request.instrument = TradeRig::stock();
    op.request.side = Side::Buy;
    op.request.quantity = 10;
    op.request.type = market::OrderType::Limit;
    op.request.limit_price = 9.00;
    op.request.order_ref = ref;
    REQUIRE(rig.journal->record_op(op, then));
    rig.journal->mark_dispatched(op.op_id, then, "D77");
    auto x = exec_for("old-1", "D77", "pD77", 10, then);
    x.order_ref = ref;
    rig.journal->append_execution(ref, x);
    market::OrderUpdate filled;
    filled.handle = {"demo", ref, "D77"};
    filled.state = OrderState::Filled;
    filled.filled = 10;
    filled.account = rig.account;
    filled.perm_ref = "pD77";
    filled.source = "order_status";
    filled.app_owned = true;
    filled.time = then;
    rig.journal->append_update(ref, filled);
    rig.restart();
    REQUIRE(rig.svc->order(ref) == nullptr);
    // The broker reports it among its completed orders.
    auto report = filled;
    report.source = "completed_order";
    report.time = QDateTime::currentMSecsSinceEpoch();
    report.details = details_of(10, 9.00);
    publish(rig, report);
    const auto* o = rig.svc->order(ref);
    REQUIRE(o);
    CHECK(o->app_owned);  // the app's own order, not one "from outside the app"
    CHECK(o->state == OrderState::Filled);
    CHECK(o->filled() == 10);  // its executions came back from the journal
    CHECK(o->request.instrument.code == "DEMO1");
    rig.svc->show_earlier();  // and reading the earlier orders doesn't add it again
    CHECK(std::count_if(rig.svc->orders().begin(), rig.svc->orders().end(), [&](const auto& y) { return y.order_ref == ref; }) == 1);
    // An execution of it read the same way: matched, nothing added.
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    spin(30);
    CHECK(rig.svc->order(ref)->filled() == 10);
}

TEST_CASE("an Unknown order from outside the app isn't counted as the app's, and can't be marked resolved", "[trading][outside]") {
    TradeRig rig;
    market::OrderUpdate u;  // TWS isn't working an order entered there (Inactive): Unknown in the neutral state
    u.handle = {"demo", {}, "901"};
    u.state = OrderState::Unknown;
    u.broker_status = "Inactive";
    u.account = "DEMO001";
    u.perm_ref = "p901";
    u.app_owned = false;
    u.details = market::OrderDetails{"DEMO1", Side::Buy, 3, market::OrderType::Limit, 8.0, market::Tif::Day};
    publish(rig, u);
    const auto* o = rig.svc->order("ext:demo:p901");
    REQUIRE(o);
    CHECK(o->state == OrderState::Unknown);
    CHECK(rig.svc->unknown_count() == 0);  // no "the app can't prove" banner for an order it never sent
    rig.svc->mark_resolved("ext:demo:p901");
    CHECK_FALSE(o->resolved);
    // The app's own Unknown order still counts.
    demo::DemoBroker::Faults quiet;
    quiet.drop_acks = true;
    rig.broker->set_faults(quiet);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 5, 8.50));
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Unknown; }, 2000));
    CHECK(rig.svc->unknown_count() == 1);
}

// ================================================================ Alpaca plan A4: open or close, and uncovered shorts
namespace {

// Demo options on the root DEMO1 (the demo resolves any OCC code; 100 shares a contract).
Instrument call_10() { return TradeRig::option("DEMO1260116C00010000"); }
Instrument call_12() { return TradeRig::option("DEMO1260116C00012000"); }
Instrument put_500() { return TradeRig::option("DEMO1260116P00500000"); }

void hold_option(TradeRig& rig, const Instrument& in, double qty) {
    rig.broker->set_position(in.code, qty, 1.00, 100, true);
    rig.wait_position(in.code, qty);
}

}  // namespace

TEST_CASE("an order opens or closes as the covered-close rule says, decided at confirmation and kept", "[trading][options][effect]") {
    TradeRig rig;
    using market::PositionEffect;
    auto effect_of = [&](const swa::orders::Draft& d) { return rig.svc->position_effect(d); };
    SECTION("flat, or adding to the same side, opens; against a position it closes; beyond it is refused") {
        CHECK(effect_of(rig.place(call_10(), Side::Buy, 1, 9.00)) == PositionEffect::Open);
        hold_option(rig, call_10(), 2);
        CHECK(effect_of(rig.place(call_10(), Side::Buy, 1, 9.00)) == PositionEffect::Open);
        CHECK(effect_of(rig.place(call_10(), Side::Sell, 2, 11.00)) == PositionEffect::Close);
        const auto over = rig.place(call_10(), Side::Sell, 3, 11.00);
        CHECK(effect_of(over) == PositionEffect::Open);
        CHECK(has(rig.issues(over), "close.over", Issue::Refusal));  // never through zero (decision 7)
    }
    SECTION("the confirmation pins it; the order and its journal keep it") {
        hold_option(rig, call_10(), 2);
        QVector<Issue> list;
        const auto c = rig.svc->confirm(rig.place(call_10(), Side::Sell, 1, 11.00), {}, &list);
        REQUIRE(c);
        CHECK(c->draft.request.effect == PositionEffect::Close);
        const auto r = rig.svc->submit(*c);
        REQUIRE(r.sent);
        CHECK(rig.order(r.order_ref).request.effect == PositionEffect::Close);
        rig.restart();
        CHECK(rig.order(r.order_ref).request.effect == PositionEffect::Close);
    }
    SECTION("a change between confirmation and send that turns an open into a close refuses the send") {
        const auto c = rig.svc->confirm(rig.place(call_10(), Side::Buy, 1, 9.00), {});
        REQUIRE(c);
        CHECK(c->draft.request.effect == PositionEffect::Open);
        hold_option(rig, call_10(), -1);  // now a buy of 1 would close the short
        const auto r = rig.svc->submit(*c);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("opens or closes"));
        CHECK(rig.broker->dispatched() == 0);
    }
    SECTION("an amend keeps its order's open or close") {
        const auto placed = rig.send(rig.place(call_10(), Side::Buy, 1, 9.00));
        REQUIRE(placed.sent);
        hold_option(rig, call_10(), -5);  // would make a new buy a close; the order stays an open
        const auto d = rig.svc->amend_draft(placed.order_ref, 1, 9.10);
        REQUIRE(d);
        CHECK(effect_of(*d) == PositionEffect::Open);
    }
}

TEST_CASE("an uncovered short is a warning to acknowledge, netted against what already uses the cover", "[trading][options][cover]") {
    TradeRig rig;
    SECTION("a call covered by shares sends without a warning; one without them warns") {
        rig.broker->set_position("DEMO1", 200, 25);
        rig.wait_position("DEMO1", 200);
        CHECK_FALSE(has(rig.issues(rig.place(call_10(), Side::Sell, 2, 11.00)), "cover.call", Issue::Warning));
        const auto three = rig.place(call_10(), Side::Sell, 3, 11.00);
        CHECK(has(rig.issues(three), "cover.call", Issue::Warning));
        CHECK_FALSE(rig.send(three).sent);                   // not acknowledged: nothing sent
        CHECK(rig.send(three, {"cover.call"}).sent);         // acknowledged: sent
    }
    SECTION("shares already covering a short call, or in a working sale, aren't cover") {
        rig.broker->set_position("DEMO1", 200, 25);
        rig.wait_position("DEMO1", 200);
        hold_option(rig, call_12(), -1);
        CHECK(has(rig.issues(rig.place(call_10(), Side::Sell, 2, 11.00)), "cover.call", Issue::Warning));
        CHECK_FALSE(has(rig.issues(rig.place(call_10(), Side::Sell, 1, 11.00)), "cover.call", Issue::Warning));
        REQUIRE(rig.send(rig.place(TradeRig::stock(), Side::Sell, 50, 31.00)).sent);  // above the bid: works
        CHECK(has(rig.issues(rig.place(call_10(), Side::Sell, 1, 11.00)), "cover.call", Issue::Warning));
    }
    SECTION("a stock sale that would leave a short call uncovered warns") {
        rig.broker->set_position("DEMO1", 100, 25);
        rig.wait_position("DEMO1", 100);
        hold_option(rig, call_12(), -1);
        CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Sell, 50, 31.00)), "cover.stock", Issue::Warning));
        rig.broker->set_position("DEMO1", 150, 25);
        rig.wait_position("DEMO1", 150);
        CHECK_FALSE(has(rig.issues(rig.place(TradeRig::stock(), Side::Sell, 50, 31.00)), "cover.stock", Issue::Warning));
    }
    SECTION("a put is secured by cash, less what secures the short puts held and those being sold") {
        // The demo account's cash is 100,000: a 500 put needs 50,000 a contract.
        CHECK_FALSE(has(rig.issues(rig.place(put_500(), Side::Sell, 2, 11.00)), "cover.put", Issue::Warning));
        CHECK(has(rig.issues(rig.place(put_500(), Side::Sell, 3, 11.00)), "cover.put", Issue::Warning));
        hold_option(rig, put_500(), -1);
        CHECK(has(rig.issues(rig.place(put_500(), Side::Sell, 2, 11.00)), "cover.put", Issue::Warning));
        CHECK_FALSE(has(rig.issues(rig.place(put_500(), Side::Sell, 1, 11.00)), "cover.put", Issue::Warning));
    }
    SECTION("selling a long option to close needs no cover") {
        hold_option(rig, call_10(), 2);
        const auto list = rig.issues(rig.place(call_10(), Side::Sell, 2, 11.00));
        CHECK_FALSE(has(list, "cover.call", Issue::Warning));
        CHECK_FALSE(has(list, "cover.unknown", Issue::Warning));
    }
    SECTION("without the positions or the cash, the warning says the cover couldn't be checked") {
        rig.broker->publish_positions_incomplete();
        rig.wait_positions_incomplete();
        const auto list = rig.issues(rig.place(call_10(), Side::Sell, 1, 11.00));
        CHECK(has(list, "cover.unknown", Issue::Warning));
        CHECK(rig.svc->position_effect(rig.place(call_10(), Side::Sell, 1, 11.00)) == market::PositionEffect::Open);
    }
    SECTION("a short put with no cash read warns that it couldn't be checked") {
        market::AccountSummary none;
        none.broker = "demo";
        none.account = "DEMO001";
        rig.hub.publish(market::AccountSummaryTopic{"demo", "DEMO001"}, none);
        CHECK(has(rig.issues(rig.place(put_500(), Side::Sell, 1, 11.00)), "cover.unknown", Issue::Warning));
    }
}

TEST_CASE("review fixes: outside option orders, an amended close, and the intent never guessed", "[trading][options][cover]") {
    SECTION("a working option sale placed outside the app uses the cover too") {
        TradeRig rig;
        rig.broker->set_position("DEMO1", 200, 25);
        rig.wait_position("DEMO1", 200);
        market::OrderUpdate u;
        u.handle = {"demo", {}, "950"};
        u.state = OrderState::Working;
        u.account = "DEMO001";
        u.perm_ref = "p950";
        u.app_owned = false;
        u.details = market::OrderDetails{"DEMO1260116C00012000", Side::Sell, 2, market::OrderType::Limit, 11.0, market::Tif::Day};
        rig.hub.publish(market::OrdersTopic{"demo"}, u);
        REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:p950") != nullptr; }));
        CHECK(has(rig.issues(rig.place(call_10(), Side::Sell, 1, 11.00)), "cover.call", Issue::Warning));
    }
    SECTION("an amend of a close whose position has gone is refused, whatever is acknowledged") {
        TradeRig rig;
        hold_option(rig, call_10(), 2);
        const auto placed = rig.send(rig.place(call_10(), Side::Sell, 2, 11.00));
        REQUIRE(placed.sent);
        REQUIRE(rig.order(placed.order_ref).request.effect == market::PositionEffect::Close);
        rig.broker->set_position(call_10().code, 0, 1.00, 100, true);  // sold elsewhere
        rig.wait_position(call_10().code, 0);
        const auto d = rig.svc->amend_draft(placed.order_ref, 2, 11.10);
        REQUIRE(d);
        CHECK(has(rig.issues(*d), "close.only", Issue::Refusal));
        CHECK_FALSE(rig.send(*d, {"cover.call"}).sent);
    }
    SECTION("a broker that takes an intent gets no new option order while the positions aren't loaded") {
        demo::DemoBroker::Options o;
        o.position_intent = true;
        TradeRig rig(o);
        rig.broker->publish_positions_incomplete();
        rig.wait_positions_incomplete();
        CHECK(has(rig.issues(rig.place(call_10(), Side::Buy, 1, 9.00)), "intent.positions", Issue::Refusal));
        CHECK_FALSE(has(rig.issues(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00)), "intent.positions", Issue::Refusal));
    }
    SECTION("without that, the open or close isn't re-checked at the send for a stock order") {
        TradeRig rig;
        const auto c = rig.svc->confirm(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00), {});
        REQUIRE(c);
        rig.broker->set_position("DEMO1", -20, 25);
        rig.wait_position("DEMO1", -20);
        CHECK(rig.svc->submit(*c).sent);
    }
}

TEST_CASE("the router is given the app's open orders, but not those still being sent", "[trading][reconcile]") {
    TradeRig rig;
    CHECK(rig.broker->watch_calls() >= 1);  // when it was added: the journal's orders
    const auto working = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(working.sent);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    rig.broker->set_faults(hold);
    const auto sending = rig.send(rig.place(TradeRig::stock(), Side::Buy, 5, 9.00));
    REQUIRE(sending.sent);
    REQUIRE(rig.order(sending.order_ref).state == OrderState::Submitting);
    const int before = rig.broker->watch_calls();
    rig.svc->reconcile("demo");
    CHECK(rig.broker->watch_calls() == before + 1);
    QStringList refs;
    for (const auto& w : rig.broker->watched()) refs << w.order_ref;
    CHECK(refs.contains(working.order_ref));
    CHECK_FALSE(refs.contains(sending.order_ref));
}

// ================================================================ 0016 C1: the underlying's price with each live option fill
namespace {

constexpr InstrumentId kUnderlying = 1;  // DEMO1, TradeRig::stock()'s id
const QString kCall = "DEMO1260116C00010000";

// The call as the chain gives it: its contract names its underlying.
Instrument chain_call() {
    Instrument in = TradeRig::option(kCall);
    in.underlying = kUnderlying;
    return in;
}

// The underlying's snapshot: bid 581.10, ask 581.14 (mid 581.12), last 581.20, all streamed and quoted at `at`.
hub::QuoteSnapshot underlying_quote(Millis at) {
    hub::QuoteSnapshot s;
    s.instrument = kUnderlying;
    s.bid = 581.10;
    s.ask = 581.14;
    s.last = 581.20;
    s.quote_time = s.time = at;
    s.quote_origin = s.last_origin = hub::FieldOrigin::Stream;
    s.live = true;
    s.provider = "test";
    return s;
}

// A live fill (received = time) of one contract of an app order, at 3.10.
market::Execution call_fill(TradeRig& rig, const QString& ref, const QString& exec_id, Millis t) {
    auto x = exec_for(exec_id, rig.order(ref).broker_order_id, {}, 1, t);
    x.order_ref = ref;
    x.symbol = kCall;
    x.price = 3.10;
    return x;
}

// A live fill of one contract by an order placed outside the app (its ref is "ext:demo:perm-<exec_id>").
market::Execution outside_fill(const QString& exec_id, Millis t) {
    market::Execution x;
    x.account = "DEMO001";
    x.exec_id = exec_id;
    x.perm_ref = "perm-" + exec_id;
    x.symbol = kCall;
    x.side = Side::Buy;
    x.qty = 1;
    x.price = 3.10;
    x.time = x.received = t;
    return x;
}

// The raw_json of an execution row.
QJsonObject execution_raw(TradeRig& rig, const QString& exec_id) {
    rig.journal->flush();
    std::lock_guard lock(rig.user->mutex());
    auto s = rig.user->db().prepare("SELECT raw_json FROM order_event WHERE exec_id = ?1 AND source = 'execution'");
    s.bind(1, exec_id);
    return s.step() ? QJsonDocument::fromJson(s.text(0).toUtf8()).object() : QJsonObject{};
}

// The fill read's row of an execution.
std::optional<swa::orders::FillRow> fill_row(TradeRig& rig, const QString& exec_id) {
    for (const auto& r : rig.journal->read_fills(0, 1000))
        if (r.exec_id == exec_id && r.source == "execution") return r;
    return std::nullopt;
}

// A working buy of calls, from the chain (a second one is the same order again: acknowledged).
QString working_call(TradeRig& rig, double qty = 1) {
    const auto r = rig.send(rig.place(chain_call(), Side::Buy, qty, 9.00), {"duplicate"});
    REQUIRE(r.sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::Working);
    return r.order_ref;
}

// Sets Env::underlying_of on the service (the rest of the rig's environment kept).
void set_underlying_of(TradeRig& rig, std::function<InstrumentId(const QString&)> fn) {
    auto env = rig.make_env();
    env.underlying_of = std::move(fn);
    rig.svc->set_env(env);
}

}  // namespace

TEST_CASE("the underlying's mark is a fresh mid, else a fresh last price, else nothing", "[trading][journal]") {
    using swa::orders::underlying_mark;
    const Millis t = 1'800'000'000'000;
    auto s = underlying_quote(t - 1200);
    SECTION("a fresh two-sided quote gives the mid, at the quote's time (CV5)") {
        const auto m = underlying_mark(s, false, t);
        REQUIRE(m);
        CHECK(m->px == Catch::Approx(581.12));
        CHECK(m->basis == "mid");
        CHECK(m->at == t - 1200);
    }
    SECTION("a quote just after the fill counts, up to 5 s either side") {
        s.quote_time = t + 5000;
        auto m = underlying_mark(s, false, t);
        REQUIRE(m);
        CHECK(m->basis == "mid");
        s.quote_time = t - 5000;
        m = underlying_mark(s, false, t);
        REQUIRE(m);
        CHECK(m->basis == "mid");
        s.quote_time = s.time = t - 5001;
        CHECK_FALSE(underlying_mark(s, false, t));
    }
    SECTION("no two-sided quote, a crossed one or an old one gives the last price") {
        s.time = t - 800;
        SECTION("one-sided") { s.ask = kNaN; }
        SECTION("crossed") { s.bid = 581.20; }
        SECTION("an old quote") { s.quote_time = t - 8000; }
        const auto m = underlying_mark(s, false, t);
        REQUIRE(m);
        CHECK(m->px == Catch::Approx(581.20));
        CHECK(m->basis == "last");
        CHECK(m->at == t - 800);
    }
    SECTION("nothing fresh enough, a delayed quote, a stale snapshot or bad prices give nothing (CV5)") {
        SECTION("a quote 8 s old") { s.quote_time = s.time = t - 8000; }
        SECTION("a delayed quote, even with a last price just stamped") {
            s.quote_delayed = true;  // IB's snapshot path flags only the quote and stamps a delayed last with the local clock
            s.time = t - 100;
        }
        SECTION("no prices") { s.bid = s.ask = s.last = kNaN; }
        SECTION("zero or negative prices") {
            s.bid = 0;
            s.last = -1;
        }
        SECTION("stale") { s.stale = true; }
        CHECK_FALSE(underlying_mark(s, false, t));
    }
    SECTION("a delayed feed or a replay gives nothing") {
        CHECK_FALSE(underlying_mark(s, true, t));
        CHECK_FALSE(underlying_mark(s, false, 0));
    }
}

TEST_CASE("a live option fill records its underlying's mid when the quote is fresh", "[trading][journal]") {
    TradeRig rig;
    // The chain's contract names its underlying: the master is never asked.
    int asked = 0;
    set_underlying_of(rig, [&asked](const QString&) -> InstrumentId {
        ++asked;
        return 0;
    });
    const QString ref = working_call(rig);
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(hub::SnapshotTopic{kUnderlying}, underlying_quote(t - 1200));
    rig.hub.publish(market::ExecutionsTopic{"demo"}, call_fill(rig, ref, "u1", t));
    REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == 1; }));
    const QJsonObject u = execution_raw(rig, "u1")["underlying"].toObject();
    CHECK(u["px"].toDouble() == Catch::Approx(581.12));
    CHECK(u["basis"].toString() == "mid");
    CHECK(u["at"].toInteger() == t - 1200);
    CHECK(asked == 0);
    // The trade history's fill read gives it back (H1).
    const auto row = fill_row(rig, "u1");
    REQUIRE(row);
    REQUIRE(row->underlying_px);
    CHECK(*row->underlying_px == Catch::Approx(581.12));
    CHECK(row->underlying_basis == "mid");
    CHECK(row->underlying_at == t - 1200);
}

TEST_CASE("a whole-number underlying price is written as a JSON integer and read back", "[trading][journal]") {
    TradeRig rig;
    const QString ref = working_call(rig);
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    auto s = underlying_quote(t - 300);
    s.bid = 580;
    s.ask = 582;  // mid 581: Qt writes it as 581, which SQLite types as an integer
    rig.hub.publish(hub::SnapshotTopic{kUnderlying}, s);
    rig.hub.publish(market::ExecutionsTopic{"demo"}, call_fill(rig, ref, "u1", t));
    REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == 1; }));
    {
        rig.journal->flush();
        std::lock_guard lock(rig.user->mutex());
        auto q = rig.user->db().prepare(
            "SELECT json_type(raw_json, '$.underlying.px'), json_type(raw_json, '$.underlying.at') FROM order_event WHERE exec_id = 'u1' "
            "AND source = 'execution'");
        REQUIRE(q.step());
        CHECK(q.text(0) == "integer");
        CHECK(q.text(1) == "integer");
    }
    const auto row = fill_row(rig, "u1");
    REQUIRE(row);
    REQUIRE(row->underlying_px);
    CHECK(*row->underlying_px == 581.0);
    CHECK(row->underlying_basis == "mid");
}

TEST_CASE("with no two-sided quote the last price is recorded, with its basis", "[trading][journal]") {
    TradeRig rig;
    const QString ref = working_call(rig);
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    auto s = underlying_quote(t - 600);
    s.bid = kNaN;
    rig.hub.publish(hub::SnapshotTopic{kUnderlying}, s);
    rig.hub.publish(market::ExecutionsTopic{"demo"}, call_fill(rig, ref, "u1", t));
    REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == 1; }));
    const QJsonObject u = execution_raw(rig, "u1")["underlying"].toObject();
    CHECK(u["px"].toDouble() == Catch::Approx(581.20));
    CHECK(u["basis"].toString() == "last");
    CHECK(u["at"].toInteger() == t - 600);
}

TEST_CASE("a replayed fill, a correction, a repeat, a stale or delayed quote or no quote records nothing, and the fill is journaled",
          "[trading][journal]") {
    TradeRig rig;
    const QString ref = working_call(rig);
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(hub::SnapshotTopic{kUnderlying}, underlying_quote(t - 1000));
    auto x = call_fill(rig, ref, "u1", t);
    QString unmarked = "u1";
    SECTION("a replay (no receipt time)") { x.received = 0; }
    SECTION("a stale snapshot") {
        auto s = underlying_quote(t - 1000);
        s.stale = true;
        rig.hub.publish(hub::SnapshotTopic{kUnderlying}, s);
    }
    SECTION("a delayed quote") {
        auto s = underlying_quote(t - 1000);
        s.quote_delayed = true;
        rig.hub.publish(hub::SnapshotTopic{kUnderlying}, s);
    }
    SECTION("a delayed feed") {
        hub::FeedStatus f;
        f.instrument = kUnderlying;
        f.state = "delayed";
        rig.hub.publish(hub::FeedStatusTopic{kUnderlying}, f);
    }
    SECTION("a quote older than 5 s") { rig.hub.publish(hub::SnapshotTopic{kUnderlying}, underlying_quote(t - 8000)); }
    SECTION("no quote") { rig.hub.clear_last(hub::SnapshotTopic{kUnderlying}); }
    SECTION("a correction: the corrected fill had one, the correction doesn't") {
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == 1; }));
        CHECK(execution_raw(rig, "u1").contains("underlying"));
        x = call_fill(rig, ref, "u1b", t + 1000);
        x.corrects = "u1";
        unmarked = "u1b";
    }
    SECTION("a repeat with its commission: the first row stands") {
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == 1; }));
        const QJsonObject first = execution_raw(rig, "u1");
        rig.hub.publish(hub::SnapshotTopic{kUnderlying}, underlying_quote(t + 500));  // a later quote, not to be taken
        x.commission = 0.65;
        x.received = t + 600;
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        REQUIRE(rig.spin_until([&] { return rig.order(ref).commission().has_value(); }));
        CHECK(execution_raw(rig, "u1") == first);
        CHECK(first["underlying"].toObject()["at"].toInteger() == t - 1000);
        return;
    }
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).executions.count(x.exec_id) == 1; }));
    const QJsonObject raw = execution_raw(rig, unmarked);
    CHECK(raw["symbol"].toString() == kCall);  // the row is written
    CHECK_FALSE(raw.contains("underlying"));
    CHECK(rig.order(ref).filled() == 1);
}

TEST_CASE("a stock fill records nothing", "[trading][journal]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(hub::SnapshotTopic{kUnderlying}, underlying_quote(t - 500));  // the stock's own quote, fresh
    auto x = exec_for("s1", rig.order(r.order_ref).broker_order_id, {}, 10, t);
    x.order_ref = r.order_ref;
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).filled() == 10; }));
    const QJsonObject raw = execution_raw(rig, "s1");
    CHECK(raw["symbol"].toString() == "DEMO1");
    CHECK_FALSE(raw.contains("underlying"));
}

TEST_CASE("an outside order's option fill finds its underlying through the master", "[trading][journal]") {
    TradeRig rig;
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(hub::SnapshotTopic{kUnderlying}, underlying_quote(t - 1000));
    auto fill = [&](const market::Execution& x) {
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        REQUIRE(rig.spin_until([&] {
            const auto* o = rig.svc->order("ext:demo:perm-" + x.exec_id);
            return o && o->executions.count(x.exec_id) == 1 && (!x.commission || o->commission());
        }));
        return execution_raw(rig, x.exec_id);
    };
    SECTION("without a lookup nothing names the underlying") { CHECK_FALSE(fill(outside_fill("o1", t)).contains("underlying")); }
    SECTION("the master knows the contract, and is asked once per fill") {
        QStringList asked;
        set_underlying_of(rig, [&asked](const QString& symbol) -> InstrumentId {
            asked << symbol;
            return symbol == kCall ? kUnderlying : 0;
        });
        auto x = outside_fill("o2", t);
        const QJsonObject u = fill(x)["underlying"].toObject();
        CHECK(u["basis"].toString() == "mid");
        CHECK(u["px"].toDouble() == Catch::Approx(581.12));
        CHECK(asked == QStringList{kCall});
        // Its commission, arriving later, is a repeat: nothing is worked out again.
        x.commission = 0.65;
        x.received = t + 700;
        fill(x);
        CHECK(asked == QStringList{kCall});
    }
    SECTION("the master doesn't know it") {
        set_underlying_of(rig, [](const QString&) -> InstrumentId { return 0; });
        CHECK_FALSE(fill(outside_fill("o3", t)).contains("underlying"));
    }
    SECTION("an exception while working it out records nothing, and the fill is journaled and applied") {
        set_underlying_of(rig, [](const QString&) -> InstrumentId { throw std::runtime_error("lookup failed"); });
        const QJsonObject raw = fill(outside_fill("o4", t));
        CHECK(raw["symbol"].toString() == kCall);
        CHECK_FALSE(raw.contains("underlying"));
        const auto* o = rig.svc->order("ext:demo:perm-o4");
        REQUIRE(o);
        CHECK(o->state == OrderState::Filled);
        CHECK(o->filled() == 1);
    }
}

TEST_CASE("a restored order whose contract this store doesn't know asks the master, not its stored underlying id",
          "[trading][journal]") {
    TradeRig rig;
    const QString ref = working_call(rig);
    bool known = true;
    SECTION("this store knows the contract: the order's own underlying") {
        rig.restart();  // no master lookup: the stored ids are kept
    }
    SECTION("this store doesn't: the stored underlying id is another store's, and isn't used") {
        rig.master_lookup = [](const Instrument&) -> std::optional<Instrument> { return std::nullopt; };
        rig.restart();
        known = false;
    }
    CHECK((rig.order(ref).request.instrument.id != 0) == known);
    CHECK(rig.order(ref).request.instrument.underlying == kUnderlying);  // still carried, as the journal stored it
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(hub::SnapshotTopic{kUnderlying}, underlying_quote(t - 1000));
    rig.hub.publish(market::ExecutionsTopic{"demo"}, call_fill(rig, ref, "r1", t));
    REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == 1; }));
    CHECK(execution_raw(rig, "r1").contains("underlying") == known);
}

TEST_CASE("recording the underlying changes no field of the execution, the order or its state", "[trading][journal]") {
    // The same fills, of identical orders: one with a fresh quote (recorded), one with none.
    TradeRig rig;
    set_underlying_of(rig, [](const QString& symbol) -> InstrumentId { return symbol == kCall ? kUnderlying : 0; });
    // App orders of two contracts, filled in two parts: partly filled, then filled. The fills come after both orders'
    // statuses, so each order's last update is its fills' time.
    const QString with = working_call(rig, 2), without = working_call(rig, 2);
    const Millis t = QDateTime::currentMSecsSinceEpoch() + 1000;
    auto quote = [&](bool fresh) {
        if (fresh) rig.hub.publish(hub::SnapshotTopic{kUnderlying}, underlying_quote(t - 1000));
        else rig.hub.clear_last(hub::SnapshotTopic{kUnderlying});
    };
    auto part = [&](const QString& ref, const QString& id, double cum, std::optional<double> commission) {
        auto x = call_fill(rig, ref, id, t);
        x.cum_qty = cum;
        x.commission = commission;
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == cum; }));
    };
    quote(true);
    part(with, "w1", 1, std::nullopt);
    part(with, "w2", 2, 0.65);
    quote(false);
    part(without, "n1", 1, std::nullopt);
    part(without, "n2", 2, 0.65);
    REQUIRE(execution_raw(rig, "w1").contains("underlying"));
    REQUIRE(execution_raw(rig, "w2").contains("underlying"));
    REQUIRE_FALSE(execution_raw(rig, "n1").contains("underlying"));
    // Outside orders of one contract each.
    quote(true);
    rig.hub.publish(market::ExecutionsTopic{"demo"}, outside_fill("ow", t));
    REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:perm-ow") != nullptr; }));
    quote(false);
    rig.hub.publish(market::ExecutionsTopic{"demo"}, outside_fill("on", t));
    REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:perm-on") != nullptr; }));
    REQUIRE(execution_raw(rig, "ow").contains("underlying"));
    REQUIRE_FALSE(execution_raw(rig, "on").contains("underlying"));

    auto same_order = [&](const QString& ra, const QString& rb) {
        INFO(ra.toStdString() << " vs " << rb.toStdString());
        const auto& a = rig.order(ra);
        const auto& b = rig.order(rb);
        CHECK(a.state == b.state);
        CHECK(a.filled() == b.filled());
        CHECK(a.commission() == b.commission());
        CHECK(a.updated == b.updated);
        CHECK(a.resolved == b.resolved);
        CHECK(a.final_from_error == b.final_from_error);
        CHECK(a.client_id == b.client_id);
        CHECK(a.request.quantity == b.request.quantity);
        REQUIRE(a.executions.size() == b.executions.size());
        for (auto ia = a.executions.begin(), ib = b.executions.begin(); ia != a.executions.end(); ++ia, ++ib) {
            const auto& xa = ia->second;
            const auto& xb = ib->second;
            CHECK(xa.qty == xb.qty);
            CHECK(xa.price == xb.price);
            CHECK(xa.time == xb.time);
            CHECK(xa.received == xb.received);
            CHECK(xa.commission == xb.commission);
            CHECK(xa.symbol == xb.symbol);
            CHECK(xa.cum_qty == xb.cum_qty);
        }
    };
    same_order(with, without);
    same_order("ext:demo:perm-ow", "ext:demo:perm-on");

    // Every journaled event of each pair, in order, without their ids, the times of the broker's statuses and the
    // recorded underlying.
    auto events = [&](const QString& ref) {
        rig.journal->flush();
        std::lock_guard lock(rig.user->mutex());
        auto s = rig.user->db().prepare(
            "SELECT source, IFNULL(state, ''), IFNULL(broker_status, ''), IFNULL(filled, -1), IFNULL(qty, -1), IFNULL(price, -1), "
            "IFNULL(commission, -1), CASE WHEN source IN ('execution', 'commission') THEN at ELSE 0 END, account, "
            "IFNULL(json_remove(raw_json, '$.underlying'), '') FROM order_event WHERE order_ref = ?1 ORDER BY id");
        s.bind(1, ref);
        QStringList out;
        while (s.step()) {
            QStringList row;
            for (int i = 0; i < 10; ++i) row << s.text(i);
            out << row.join('|');
        }
        return out;
    };
    const QStringList ea = events(with), eb = events(without);
    CHECK(ea.size() >= 4);  // the statuses, two executions and a commission
    CHECK(ea == eb);
    CHECK(events("ext:demo:perm-ow") == events("ext:demo:perm-on"));
    const auto ca = rig.journal->current(with), cb = rig.journal->current(without);
    REQUIRE(ca);
    REQUIRE(cb);
    CHECK(ca->state == cb->state);
    CHECK(ca->filled == cb->filled);
}
