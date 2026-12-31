// SPDX-License-Identifier: Apache-2.0
// Phase 8, second round of order-path fixes: the dispatch deadline, an amend that may still land, the pending amend and
// pending cancel tracked apart, an error on an acknowledged order, the position hold-back on local clocks. Against the
// demo broker; the IB halves are in test_ib_orders.cpp and test_ib_account.cpp. Synthetic only.
#include "test_support.hpp"

#include "trading_rig.hpp"

#include <sqlite3.h>

#include "ui/orders_panel.hpp"

using namespace swa;
using namespace swa_test;
using market::OrderState;
using market::Side;
using swa::orders::Issue;

namespace {

market::OrderUpdate refusal(TradeRig& rig, const QString& ref, bool cancel = false, bool certain = true) {
    auto u = update_for(rig, ref, OrderState::Unknown, "error");
    u.warning_only = true;
    u.change_refused = true;
    u.refusal_certain = certain;
    if (cancel) u.refused = market::OrderUpdate::Refused::Cancel;
    u.message = "refused (test)";
    return u;
}

// A long position of `qty` and a working sell of `sell` above the market (it works and doesn't fill).
QString closing_order(TradeRig& rig, double position, double sell) {
    rig.broker->set_position("DEMO1", position, 25);
    rig.wait_position("DEMO1", position);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Sell, sell, 31.00));
    REQUIRE(r.sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::Working);
    return r.order_ref;
}

double free_to_close(TradeRig& rig) { return rig.svc->available_to_close("demo", "DEMO001", "DEMO1"); }

}  // namespace

// ================================================================ B1: the deadline
TEST_CASE("a router that can't write before the deadline refuses the op, so the order is never Unknown and never sent late", "[trading][deadline]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(1000);  // the op's deadline is 800 ms after the hand-off
    SECTION("a place") {
        demo::DemoBroker::Faults f;
        f.delay_dispatch_ms = 900;  // the router is still waiting (a contract lookup) when the deadline passes
        rig.broker->set_faults(f);
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        REQUIRE(rig.order(r.order_ref).state == OrderState::Submitting);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state != OrderState::Submitting; }, 2500));
        CHECK(rig.order(r.order_ref).state == OrderState::Rejected);  // told "not sent", with an answer, not Unknown
        CHECK(rig.order(r.order_ref).message.contains("Not transmitted"));
        CHECK(rig.broker->dispatched() == 0);
        spin(300);  // the ack timer must not turn it Unknown afterwards
        CHECK(rig.order(r.order_ref).state == OrderState::Rejected);
    }
    SECTION("an amend") {
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        demo::DemoBroker::Faults f;
        f.delay_dispatch_ms = 900;
        rig.broker->set_faults(f);
        REQUIRE(rig.send(*rig.svc->amend_draft(r.order_ref, 12, 9.50)).sent);
        REQUIRE(rig.order(r.order_ref).state == OrderState::PendingReplace);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state != OrderState::PendingReplace; }, 2500));
        CHECK(rig.order(r.order_ref).state == OrderState::Working);
        CHECK_FALSE(rig.order(r.order_ref).pending_amend.has_value());  // it was not sent: nothing may still land
        CHECK(rig.order(r.order_ref).message.contains("Not transmitted"));
        CHECK(rig.broker->dispatched() == 1);
        spin(300);
        CHECK(rig.order(r.order_ref).state == OrderState::Working);
    }
    SECTION("a router that answers inside the deadline sends it") {
        demo::DemoBroker::Faults f;
        f.delay_dispatch_ms = 100;
        rig.broker->set_faults(f);
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; }, 2500));
        CHECK(rig.broker->dispatched() == 1);
    }
}

// ================================================================ B2: an amend that may still land
TEST_CASE("an amend that went Unknown keeps counting until the broker's details match it, or it is refused, or the order ends",
          "[trading][amend][netting]") {
    TradeRig rig;
    const QString ref = closing_order(rig, 300, 100);
    CHECK(free_to_close(rig) == 200);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;  // the modify sits in a TWS precaution dialog: no answer
    rig.broker->set_faults(hold);
    REQUIRE(rig.send(*rig.svc->amend_draft(ref, 200, 31.10)).sent);
    CHECK(free_to_close(rig) == 100);  // the larger quantity counts while pending
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Unknown; }));
    CHECK(free_to_close(rig) == 100);
    CHECK(rig.order(ref).pending_amend.has_value());

    // Check again: the broker still shows the order as it was. That is not proof the amend failed.
    auto old_details = update_for(rig, ref, OrderState::Working, "open_order");
    old_details.details = details_of(100, 31.00);
    publish(rig, old_details);
    REQUIRE(rig.order(ref).state == OrderState::Working);
    CHECK(rig.order(ref).request.quantity == 100);  // what is shown follows the broker
    CHECK(rig.order(ref).pending_amend.has_value());
    CHECK(free_to_close(rig) == 100);               // what is netted does not: a second close of 100 is not covered
    CHECK(has(rig.issues(*rig.svc->amend_draft(ref, 150, 31.00)), "order.amend.pending", Issue::Refusal));
    CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Sell, 150, 32.00)), "close.over", Issue::Refusal));
    CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Sell, 100, 32.00)), "close.covered", Issue::Pass));

    SECTION("the modify lands: the details match, the netting is the amended quantity") {
        auto landed = update_for(rig, ref, OrderState::Working, "open_order");
        landed.details = details_of(200, 31.10);
        publish(rig, landed);
        CHECK(rig.order(ref).request.quantity == 200);
        CHECK_FALSE(rig.order(ref).pending_amend.has_value());
        CHECK(free_to_close(rig) == 100);
    }
    SECTION("an error refuses the change: the netting goes back to the order") {
        publish(rig, refusal(rig, ref));
        CHECK_FALSE(rig.order(ref).pending_amend.has_value());
        CHECK(free_to_close(rig) == 200);
        CHECK(rig.order(ref).state == OrderState::Working);
    }
    SECTION("the order ends") {
        publish(rig, update_for(rig, ref, OrderState::Cancelled));
        CHECK_FALSE(rig.order(ref).pending_amend.has_value());
        CHECK(free_to_close(rig) == 300);
    }
}

// ================================================================ L3: after a restart
TEST_CASE("after a restart an unconfirmed amend counts as the larger of the placed and the amended quantity", "[trading][amend][netting][journal]") {
    TradeRig rig;
    const QString ref = closing_order(rig, 300, 100);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    rig.broker->set_faults(hold);
    REQUIRE(rig.send(*rig.svc->amend_draft(ref, 60, 31.00)).sent);  // smaller: the placed 100 is the one at risk
    rig.broker->set_faults({});
    rig.journal->flush();
    for (const auto& j : rig.journal->load())
        if (j.order_ref == ref) {
            CHECK(j.request.quantity == 60);   // the last op
            CHECK(j.max_quantity == 100);      // the largest anything asked for
            CHECK(j.last_op_kind == "amend");
        }
    rig.restart();
    REQUIRE(rig.svc->order(ref));
    REQUIRE(rig.spin_until([&] { return rig.svc->positions_complete("demo"); }));
    // Whether or not the reconciliation has already shown the broker's order (100: the amend never reached it), the
    // netting is the larger quantity, never the amended 60 alone.
    CHECK(rig.order(ref).pending_amend.has_value());
    CHECK(free_to_close(rig) == 200);
}

// ================================================================ H1: an error on an acknowledged order
TEST_CASE("an error alone doesn't end an order the broker acknowledged; before the acknowledgement it does", "[trading][errors]") {
    TradeRig rig;
    SECTION("after the acknowledgement: Unknown until the broker's own report says, never a final Rejected") {
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        REQUIRE_FALSE(rig.order(r.order_ref).perm_ref.isEmpty());
        // The demo broker answers the reconciliation at once (the order is working), so Unknown is only seen in passing.
        bool saw_unknown = false;
        QObject::connect(rig.svc.get(), &swa::orders::OrderService::unknown_changed, rig.svc.get(), [&](int n) { saw_unknown = saw_unknown || n > 0; });
        auto err = update_for(rig, r.order_ref, OrderState::Rejected, "error");
        err.message = "Order rejected (201)";
        publish(rig, err);
        CHECK(saw_unknown);
        CHECK(rig.order(r.order_ref).state != OrderState::Rejected);
        CHECK_FALSE(rig.order(r.order_ref).final_from_error);
        rig.journal->flush();
        const auto cur = rig.journal->current(r.order_ref);
        REQUIRE(cur);
        CHECK(cur->state != "rejected");
        // And it never reloads as Rejected.
        rig.restart();
        REQUIRE(rig.svc->order(r.order_ref));
        CHECK(rig.order(r.order_ref).state != OrderState::Rejected);
    }
    SECTION("before the acknowledgement it is a rejection") {
        demo::DemoBroker::Faults f;
        f.drop_acks = true;  // no status: the order has no permanent reference yet
        rig.broker->set_faults(f);
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        REQUIRE(rig.order(r.order_ref).perm_ref.isEmpty());
        publish(rig, update_for(rig, r.order_ref, OrderState::Rejected, "error"));
        CHECK(rig.order(r.order_ref).state == OrderState::Rejected);
    }
}

// ================================================================ H2: the hold-back compares local times
TEST_CASE("a closing fill is held back by its local receipt time, whatever the broker's execution clock says", "[trading][positions]") {
    TradeRig rig;
    rig.broker->set_position("DEMO1", 10, 25);
    rig.wait_position("DEMO1", 10);
    const auto first = rig.send(rig.place(TradeRig::stock(), Side::Sell, 6, 31.00));
    REQUIRE(first.sent);
    const QString id = rig.order(first.order_ref).broker_order_id;
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    SECTION("a skewed broker clock (an hour behind) doesn't release it") {
        auto x = exec_for("c1", id, rig.order(first.order_ref).perm_ref, 6, now + 50);
        x.side = Side::Sell;
        x.time = now - 3600 * 1000;  // IB's own clock, whatever it says
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        publish(rig, update_for(rig, first.order_ref, OrderState::Filled));
        CHECK(free_to_close(rig) == 4);
    }
    SECTION("a fill with no local receipt time (a replay, or from the journal) is in the list already") {
        auto x = exec_for("c2", id, rig.order(first.order_ref).perm_ref, 6, now + 50);
        x.side = Side::Sell;
        x.received = 0;
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        publish(rig, update_for(rig, first.order_ref, OrderState::Filled));
        CHECK(free_to_close(rig) == 10);
    }
}

// ================================================================ H3, M1, M3: pending changes tracked apart
TEST_CASE("a cancel refused while an amend is pending leaves the amend pending, with its wait running", "[trading][amend][cancel]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(400);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    rig.broker->set_faults(hold);
    REQUIRE(rig.send(*rig.svc->amend_draft(r.order_ref, 12, 9.50)).sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PendingReplace);
    REQUIRE(rig.svc->cancel(r.order_ref).sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PendingCancel);

    SECTION("the cancel is refused: back to the pending amend, not to nothing") {
        publish(rig, refusal(rig, r.order_ref, true));
        CHECK(rig.order(r.order_ref).state == OrderState::PendingReplace);
        CHECK(rig.order(r.order_ref).pending_amend.has_value());
        // The wait is running again: the order does not stay pending without end.
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Unknown; }, 2000));
        CHECK(rig.order(r.order_ref).pending_amend.has_value());  // and the amend still counts
    }
    SECTION("an amend refused with a cancel pending leaves the cancel pending") {
        auto u = refusal(rig, r.order_ref);
        u.refused = market::OrderUpdate::Refused::Unspecified;
        publish(rig, u);  // names neither, and both are pending: neither is undone
        CHECK(rig.order(r.order_ref).state == OrderState::PendingCancel);
        // The wait runs out, and the broker is asked: the order is still working there, so it's Working again.
        // The wait ends in Unknown first; the broker's answer to the reconciliation makes it Working. Wait for that answer
        // (the check used to run as soon as the state left PendingCancel, before the answer arrived).
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; }, 3000));
        CHECK(rig.order(r.order_ref).state == OrderState::Working);
    }
}

TEST_CASE("an order put back to Submitting keeps waiting, and the journal agrees with the live state", "[trading][errors][journal]") {
    TradeRig rig;
    demo::DemoBroker::Faults quiet;
    quiet.drop_acks = true;  // the place is written (the broker has its id) but never acknowledged
    rig.broker->set_faults(quiet);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::Submitting);
    REQUIRE(rig.order(r.order_ref).cancellable());
    REQUIRE(rig.svc->cancel(r.order_ref).sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PendingCancel);
    publish(rig, update_for(rig, r.order_ref, OrderState::Rejected, "error"));  // an error while the cancel is pending
    CHECK(rig.order(r.order_ref).state == OrderState::Submitting);
    CHECK_FALSE(rig.order(r.order_ref).final_from_error);
    rig.journal->flush();
    bool found = false;
    for (const auto& j : rig.journal->load())
        if (j.order_ref == r.order_ref) {
            found = true;
            CHECK(j.state == OrderState::Submitting);  // not a final Rejected on reload
            CHECK_FALSE(j.state_from_error);
        }
    CHECK(found);
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Unknown; }, 2000));  // not stuck
}

TEST_CASE("a refused dispatch puts the order back only if it still shows the pending state the op set", "[trading][cancel]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(1000);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString id = rig.order(r.order_ref).broker_order_id;
    demo::DemoBroker::Faults f;
    f.delay_dispatch_ms = 900;  // the cancel is refused at its deadline
    rig.broker->set_faults(f);
    bool failed = false;
    QObject::connect(rig.svc.get(), &swa::orders::OrderService::dispatch_failed, rig.svc.get(), [&](const QString&, const QString&) { failed = true; });
    REQUIRE(rig.svc->cancel(r.order_ref).sent);
    REQUIRE(rig.order(r.order_ref).state == OrderState::PendingCancel);
    rig.broker->fill(id, 10, 9.00);  // the order fills meanwhile
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Filled; }));
    REQUIRE(rig.spin_until([&] { return failed; }, 2500));
    CHECK(rig.order(r.order_ref).state == OrderState::Filled);  // not put back to Working
    const auto cur = rig.journal->current(r.order_ref);
    REQUIRE(cur);
    CHECK(cur->state == "filled");
}

// ================================================================ L1, L2
TEST_CASE("amending a partly filled closing order compares what is left with what can still be closed", "[trading][amend][validate]") {
    TradeRig rig;
    const QString ref = closing_order(rig, 100, 100);
    rig.broker->fill(rig.order(ref).broker_order_id, 40, 31.00);
    rig.wait_position("DEMO1", 60);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == 40; }));
    // 60 are held and 40 filled: a total of 100 asks for the 60 that are left; 101 asks for one more than there is.
    CHECK(has(rig.issues(*rig.svc->amend_draft(ref, 90, 31.00)), "close.covered", Issue::Pass));
    CHECK_FALSE(has(rig.issues(*rig.svc->amend_draft(ref, 90, 31.00)), "close.over", Issue::Refusal));
    CHECK(has(rig.issues(*rig.svc->amend_draft(ref, 100, 31.10)), "close.covered", Issue::Pass));
    CHECK(has(rig.issues(*rig.svc->amend_draft(ref, 101, 31.00)), "close.over", Issue::Refusal));
}

TEST_CASE("a closing order is never changed into one that opens a position", "[trading][amend][validate]") {
    using market::PositionEffect;
    const bool sell = GENERATE(true, false), option = GENERATE(false, true);
    TradeRig rig;
    const Instrument in = option ? TradeRig::option() : TradeRig::stock();
    const Side side = sell ? Side::Sell : Side::Buy;
    const double qty = option ? 2 : 100, held = sell ? qty : -qty;
    const auto hold = [&](double q) {
        rig.broker->set_position(in.code, q, 9.00, option ? 100 : 1, option);
        rig.wait_position(in.code, q);
    };
    hold(held);
    const auto c = rig.svc->confirm(rig.place(in, side, qty, sell ? 11.00 : 9.00), {});
    REQUIRE(c);
    REQUIRE(c->draft.request.effect == PositionEffect::Close);
    REQUIRE_FALSE(c->draft.request.closes_only);
    const auto spoil = [&](int how) {
        if (how == 0) hold(0);
        if (how == 1) hold(-held);
        if (how == 2) {
            rig.broker->publish_positions_incomplete();
            rig.wait_positions_incomplete();
        }
    };
    SECTION("changed after its position went, turned round, or can't be read") {
        const auto r = rig.svc->submit(*c);
        REQUIRE(r.sent);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; }));
        const auto move = [&] { return *rig.svc->amend_draft(r.order_ref, qty, sell ? 11.10 : 8.90); };
        CHECK(has(rig.issues(move()), "close.covered", Issue::Pass));
        const auto confirmed = rig.svc->confirm(move(), {});
        REQUIRE(confirmed);
        const int before = rig.broker->dispatched();
        spoil(GENERATE(0, 1, 2));
        CHECK(has(rig.issues(move()), "close.only", Issue::Refusal));
        CHECK_FALSE(rig.send(move(), {"cover.call", "cover.unknown", "cover.stock"}).sent);
        CHECK_FALSE(rig.svc->submit(*confirmed).sent);
        CHECK(rig.broker->dispatched() == before);
        CHECK(rig.svc->cancel(r.order_ref).sent);  // it can always be cancelled
    }
    SECTION("and after a restart") {
        const auto r = rig.svc->submit(*c);
        REQUIRE(r.sent);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; }));
        rig.restart();
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working && rig.svc->positions_complete("demo"); }));
        CHECK_FALSE(has(rig.issues(*rig.svc->amend_draft(r.order_ref, qty, sell ? 11.10 : 8.90)), "close.only", Issue::Refusal));
        hold(0);
        CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_ref, qty, sell ? 11.10 : 8.90)), "close.only", Issue::Refusal));
    }
}

namespace {
void hold_stock(TradeRig& rig, double qty) {
    rig.broker->set_position("DEMO1", qty, 9.00);
    rig.wait_position("DEMO1", qty);
}
}  // namespace

TEST_CASE("a stock sale that would open a short position is refused unless short stock orders are allowed", "[trading][short][validate]") {
    TradeRig rig;
    allow_short_stock(*rig.svc, false);
    const auto sell = [&](double q) { return rig.place(TradeRig::stock(), Side::Sell, q, 11.00); };
    const auto refused = [&](const swa::orders::Draft& d) { return has(rig.issues(d), "short.stock", Issue::Refusal); };
    SECTION("nothing held, or short already") {
        const double held = GENERATE(0.0, -50.0);
        hold_stock(rig, held);
        CHECK(refused(sell(10)));
        CHECK_FALSE(rig.send(sell(10)).sent);
        CHECK(rig.broker->dispatched() == 0);
        for (const auto& i : rig.issues(sell(10)))
            if (i.code == "short.stock") CHECK(i.setting == "trading");
        allow_short_stock(*rig.svc, true);
        CHECK_FALSE(refused(sell(10)));
        CHECK(rig.send(sell(10)).sent);
    }
    SECTION("shares held can be sold, never more") {
        hold_stock(rig, 100);
        CHECK_FALSE(refused(sell(100)));
        CHECK(has(rig.issues(sell(101)), "close.over", Issue::Refusal));
        CHECK(rig.send(sell(100)).sent);
    }
    SECTION("the positions aren't loaded: it can't be told from a short sale") {
        hold_stock(rig, 100);
        rig.broker->publish_positions_incomplete();
        rig.wait_positions_incomplete();
        CHECK(refused(sell(10)));
        allow_short_stock(*rig.svc, true);
        CHECK_FALSE(refused(sell(10)));
    }
    SECTION("buying, buying back a short, and options are not affected") {
        CHECK_FALSE(refused(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00)));
        CHECK_FALSE(refused(rig.place(TradeRig::option(), Side::Sell, 1, 11.00)));
        hold_stock(rig, -100);
        CHECK(rig.send(rig.place(TradeRig::stock(), Side::Buy, 100, 9.00)).sent);
    }
    SECTION("a bracket that sells to open") {
        swa::orders::BracketDraft d;
        d.entry = rig.request(TradeRig::stock(), Side::Sell, 10, 10.20);
        d.target_price = 9.80;
        d.stop_price = 10.50;
        CHECK(has(rig.svc->validate_bracket(d), "short.stock", Issue::Refusal));
        CHECK_FALSE(rig.svc->confirm_bracket(d, {}));
        allow_short_stock(*rig.svc, true);
        REQUIRE(rig.svc->confirm_bracket(d, {}));
        const auto r = rig.svc->submit_bracket(*rig.svc->confirm_bracket(d, {}));
        REQUIRE(r.sent);
        REQUIRE(rig.spin_until([&] {
            return rig.order(r.order_refs[0]).state == OrderState::Working && rig.order(r.order_refs[1]).state == OrderState::Working &&
                   rig.order(r.order_refs[2]).state == OrderState::Working;
        }));
        // Switched off again: the entry can't be changed any more, its exits can, and everything can be cancelled.
        allow_short_stock(*rig.svc, false);
        CHECK(refused(*rig.svc->amend_draft(r.order_refs[0], 10, 10.25)));
        CHECK_FALSE(refused(*rig.svc->amend_draft(r.order_refs[2], 10, kNaN, 10.60)));
        CHECK(rig.svc->cancel(r.order_refs[0]).sent);
    }
    SECTION("switched off after the confirmation") {
        allow_short_stock(*rig.svc, true);
        const auto c = rig.svc->confirm(sell(10), {});
        REQUIRE(c);
        allow_short_stock(*rig.svc, false);
        CHECK_FALSE(rig.svc->submit(*c).sent);
        CHECK(rig.broker->dispatched() == 0);
    }
    SECTION("a working short sale can be cancelled, not changed, once it is off") {
        allow_short_stock(*rig.svc, true);
        const auto r = rig.send(sell(10));
        REQUIRE(r.sent);
        allow_short_stock(*rig.svc, false);
        CHECK(refused(*rig.svc->amend_draft(r.order_ref, 10, 11.10)));
        CHECK(rig.svc->cancel(r.order_ref).sent);
    }
}

TEST_CASE("whether short stock orders are allowed is off by default and kept across a restart", "[trading][short][settings]") {
    CHECK_FALSE(swa::orders::OrderService::Limits{}.allow_short_stock);
    CHECK_FALSE(store::keys::trading_allow_short_stock.def);
    TradeRig rig;
    const bool on = GENERATE(true, false);
    allow_short_stock(*rig.svc, !on);
    allow_short_stock(*rig.svc, on);
    rig.svc.reset();
    rig.journal.reset();
    swa::orders::OrderJournal journal(*rig.user);
    swa::orders::OrderService again(rig.hub, journal, rig.user.get());
    CHECK(again.limits().allow_short_stock == on);
}

TEST_CASE("a stock order confirmed to close isn't sent as one that opens", "[trading][short][validate]") {
    const bool sell = GENERATE(true, false), shorts = GENERATE(true, false);
    TradeRig rig;
    allow_short_stock(*rig.svc, shorts);
    const double held = sell ? 100 : -100;
    hold_stock(rig, held);
    const auto c = rig.svc->confirm(rig.place(TradeRig::stock(), sell ? Side::Sell : Side::Buy, 100, sell ? 11.00 : 9.00), {});
    REQUIRE(c);
    REQUIRE(c->draft.request.effect == market::PositionEffect::Close);
    SECTION("its position is there") { CHECK(rig.svc->submit(*c).sent); }
    SECTION("its position went, or turned round") {
        hold_stock(rig, GENERATE(true, false) ? 0 : -held);
        CHECK_FALSE(rig.svc->submit(*c).sent);
        CHECK(rig.broker->dispatched() == 0);
    }
    SECTION("the positions aren't loaded: sent, unless it could be a short sale the owner doesn't allow") {
        rig.broker->publish_positions_incomplete();
        rig.wait_positions_incomplete();
        CHECK(rig.svc->submit(*c).sent == (shorts || !sell));
    }
}

TEST_CASE("a stock order confirmed as opening is still sent when a position it would close appears", "[trading][short][validate]") {
    TradeRig rig;
    allow_short_stock(*rig.svc, true);
    const bool sell = GENERATE(true, false);
    const auto c = rig.svc->confirm(rig.place(TradeRig::stock(), sell ? Side::Sell : Side::Buy, 10, sell ? 11.00 : 9.00), {});
    REQUIRE(c);
    REQUIRE(c->draft.request.effect == market::PositionEffect::Open);
    hold_stock(rig, sell ? 50 : -50);
    CHECK(rig.svc->submit(*c).sent);
}

TEST_CASE("an order that opens a position, or came from outside the app, can still be changed with nothing held", "[trading][amend][validate]") {
    TradeRig rig;
    allow_short_stock(*rig.svc);
    SECTION("one placed to open") {
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Sell, 100, 11.00));
        REQUIRE(r.sent);
        REQUIRE(rig.order(r.order_ref).request.effect == market::PositionEffect::Open);
        const auto d = *rig.svc->amend_draft(r.order_ref, 100, 11.10);
        CHECK_FALSE(has(rig.issues(d), "close.only", Issue::Refusal));
        CHECK(rig.send(d).sent);
    }
    SECTION("an order with no recorded intent") {
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Sell, 100, 11.00));
        REQUIRE(r.sent);
        const_cast<swa::orders::TrackedOrder&>(rig.order(r.order_ref)).request.effect = market::PositionEffect::Unset;
        CHECK_FALSE(has(rig.issues(*rig.svc->amend_draft(r.order_ref, 100, 11.10)), "close.only", Issue::Refusal));
    }
}

TEST_CASE("a cancel is refused while the account's paper or live flag is Unknown, as the plan says", "[trading][cancel][validate]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    rig.set_paper_flag(market::PaperFlag::Unknown);
    const auto c = rig.svc->cancel(r.order_ref);
    CHECK_FALSE(c.sent);
    CHECK(has(c.issues, "account.unknown", Issue::Refusal));
    CHECK(rig.order(r.order_ref).state == OrderState::Working);
    // The other relaxations stay: a known flag, trading switched off, still cancels.
    rig.set_paper_flag(market::PaperFlag::Paper);
    rig.svc->set_account_enabled("demo", "DEMO001", false);
    CHECK(rig.svc->cancel(r.order_ref).sent);
}

// ================================================================ X4: a live market order's own quote age
TEST_CASE("a live market order's quote may be at most 5 s old by default, set apart from the display freshness", "[trading][validate][market]") {
    TradeRig rig;
    rig.go_live();
    rig.svc->set_account_enabled("demo", "DEMO001", true);
    rig.svc->set_freshness_ms(600000);  // the portfolio's display preference at its loosest
    const auto d = rig.place(TradeRig::stock(), Side::Buy, 10);
    CHECK(rig.svc->limits().market_quote_max_age_s == 5);
    rig.quote_age = 4000;
    CHECK(has(rig.issues(d), "market.quote", Issue::Pass));
    rig.quote_age = 8000;
    CHECK(has(rig.issues(d), "market.quote", Issue::Refusal));
    auto l = rig.svc->limits();
    l.market_quote_max_age_s = 10;
    rig.svc->set_limits(l);
    CHECK(has(rig.issues(d), "market.quote", Issue::Pass));
    l.market_quote_max_age_s = 600;  // clamped to 15
    rig.svc->set_limits(l);
    CHECK(rig.svc->limits().market_quote_max_age_s == 15);
    rig.quote_age = 16000;
    CHECK(has(rig.issues(d), "market.quote", Issue::Refusal));
    rig.restart();  // kept in the user settings
    CHECK(rig.svc->limits().market_quote_max_age_s == 15);
}

TEST_CASE("a paper market order still prices from an estimate with the display freshness", "[trading][validate][market]") {
    TradeRig rig;
    rig.quote_age = 8000;
    CHECK_FALSE(has(rig.issues(rig.place(TradeRig::stock(), Side::Buy, 10)), "market.quote", Issue::Refusal));
}

// ================================================================ C1: the router's last look before the write
TEST_CASE("an order whose account, position or orders changed while it waited for the router is refused, not sent",
          "[trading][dispatch][transmit]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(1000);  // the op's deadline is 800 ms after the hand-off
    demo::DemoBroker::Faults slow;
    slow.delay_dispatch_ms = 300;  // the router is still waiting when the change happens
    SECTION("a place, when its account is switched off meanwhile") {
        rig.broker->set_faults(slow);
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        rig.svc->set_account_enabled("demo", "DEMO001", false);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state != OrderState::Submitting; }, 2500));
        CHECK(rig.order(r.order_ref).state == OrderState::Rejected);
        CHECK(rig.order(r.order_ref).message.contains("changed while it waited"));
        CHECK(rig.broker->dispatched() == 0);
    }
    SECTION("an amend, when the order it changes fills meanwhile") {
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; }, 2500));
        rig.broker->set_faults(slow);
        REQUIRE(rig.send(*rig.svc->amend_draft(r.order_ref, 12, 9.50)).sent);
        auto u = update_for(rig, r.order_ref, OrderState::PartiallyFilled);
        u.filled = 4;
        publish(rig, u);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).message.contains("changed while it waited"); }, 2500));
        CHECK(rig.broker->dispatched() == 1);  // only the place went out
        CHECK_FALSE(rig.order(r.order_ref).pending_amend.has_value());
    }
    SECTION("a cancel is sent whatever changed meanwhile") {
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        REQUIRE(r.sent);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; }, 2500));
        rig.broker->set_faults(slow);
        REQUIRE(rig.svc->cancel(r.order_ref).sent);
        rig.svc->set_account_enabled("demo", "DEMO001", false);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Cancelled; }, 2500));
        CHECK(rig.broker->dispatched() == 2);
    }
    SECTION("a live market order whose quote goes stale while it waits") {
        rig.go_live();
        rig.broker->set_faults(slow);
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10));  // market
        REQUIRE(r.sent);
        rig.clock += 60'000;  // the quote was stamped on the old clock: a minute old now, and the limit is 5 s
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state != OrderState::Submitting; }, 2500));
        CHECK(rig.order(r.order_ref).state == OrderState::Rejected);
        CHECK(rig.order(r.order_ref).message.contains("quote went stale"));
        CHECK(rig.broker->dispatched() == 0);
    }
}

// ================================================================ C2: a broker cancel over an error's refusal
TEST_CASE("a broker cancel replaces a Rejected that only an error report said", "[trading][journal]") {
    using S = OrderState;
    // IB's 202 ("Order Canceled") arrives as an error, but it is the broker's own word that the order ended.
    CHECK(orders::fold_state(S::Rejected, true, S::Cancelled, "error").state == S::Cancelled);
    CHECK(orders::fold_state(S::Rejected, true, S::Cancelled, "broker").state == S::Cancelled);
    CHECK(orders::fold_state(S::Rejected, true, S::Working, "broker").state == S::Working);
    // A Rejected the broker itself reported stays final, and so does a Filled.
    CHECK(orders::fold_state(S::Rejected, false, S::Cancelled, "broker").state == S::Rejected);
    CHECK(orders::fold_state(S::Filled, false, S::Cancelled, "broker").state == S::Filled);
}

TEST_CASE("IB's 202 after its 201 refusal leaves the order Cancelled, in the state and the journal", "[trading][journal]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.drop_acks = true;  // never acknowledged: the errors are about an order that didn't get in
    rig.broker->set_faults(f);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    publish(rig, update_for(rig, r.order_ref, OrderState::Rejected, "error"));  // 201
    REQUIRE(rig.order(r.order_ref).state == OrderState::Rejected);
    publish(rig, update_for(rig, r.order_ref, OrderState::Cancelled, "error"));  // 202
    CHECK(rig.order(r.order_ref).state == OrderState::Cancelled);
    const auto cur = rig.journal->current(r.order_ref);
    REQUIRE(cur.has_value());
    CHECK(cur->state == "cancelled");
}

// ================================================================ C3: a quote stamped in the future
TEST_CASE("a quote time-stamped in the future is not fresh, beyond a small clock allowance", "[trading][quote]") {
    using market::Strictness;
    market::MarketQuote q;
    q.bid = 10.00;
    q.ask = 10.05;
    q.last = 10.02;
    q.stream = true;
    const Millis now = 1'800'000'000'000;
    const auto buy = [&] { return market::price_for(q, Side::Buy, Strictness::Strict, now, 5000); };
    const auto sell = [&] { return market::price_for(q, Side::Sell, Strictness::Strict, now, 5000); };
    q.ask_time = q.bid_time = now - 1000;
    CHECK(buy().price == 10.05);
    CHECK(sell().price == 10.00);
    q.ask_time = now + 500;  // the broker's clock a little ahead of this one: skew, still taken
    CHECK(buy().price == 10.05);
    q.ask_time = now + 60'000;
    CHECK_FALSE(buy().price.has_value());
    CHECK(buy().reason.contains("future"));
    q.ask_time = now - 6000;  // older than the window
    CHECK_FALSE(buy().price.has_value());
    // Each side has its own stamp: a future bid refuses a sell, and the estimate (paper) takes any stamp.
    q.ask_time = now - 1000;
    q.bid_time = now + 60'000;
    CHECK_FALSE(sell().price.has_value());
    CHECK(market::price_for(q, Side::Sell, Strictness::Estimate, now, 5000).price == 10.00);
}

// ================================================================ D1: one estimate rule for the ticket and the service
TEST_CASE("the estimate of an order's price is the service's, at any quote age", "[trading][quote]") {
    TradeRig rig;
    rig.quote_age = 60'000;  // a minute old: an estimate doesn't need a fresh quote
    CHECK(rig.svc->estimate_price(TradeRig::stock(), Side::Buy) == 10.05);
    CHECK(rig.svc->estimate_price(TradeRig::stock(), Side::Sell) == 10.00);
    rig.have_quote = false;
    CHECK_FALSE(rig.svc->estimate_price(TradeRig::stock(), Side::Buy).has_value());
}

// ================================================================ E1: an order's address survives later orders
TEST_CASE("an order's address stays valid while many more orders are added", "[trading][storage]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const auto* first = rig.svc->order(r.order_ref);
    REQUIRE(first);
    // Unknown orders reported from outside the app are each added to the book: 500 pushes.
    for (int i = 0; i < 500; ++i) {
        market::OrderUpdate u;
        u.handle = {"demo", QString("ext-%1").arg(i), QString("x%1").arg(i)};
        u.state = OrderState::Working;
        u.source = "order_status";
        u.account = "DEMO001";
        u.app_owned = false;
        u.time = QDateTime::currentMSecsSinceEpoch();
        rig.hub.publish(market::OrdersTopic{"demo"}, u);
    }
    REQUIRE(rig.spin_until([&] { return rig.svc->orders().size() >= 501; }, 5000));
    CHECK(first == rig.svc->order(r.order_ref));
    CHECK(first->order_ref == r.order_ref);
    CHECK(first->state == OrderState::Working);
}

// ================================================================ F1: one state table, one precedence rule
TEST_CASE("every order state has a journal key that reads back, and a label", "[trading][journal]") {
    using S = OrderState;
    const S all[] = {S::Draft,         S::Previewed,      S::Submitting,  S::Working,  S::PartiallyFilled, S::PendingReplace,
                     S::Replaced,      S::PendingCancel,  S::Filled,      S::Cancelled, S::Rejected,        S::Unknown};
    for (const S s : all) {
        CHECK(market::order_state_from_key(market::order_state_key(s)) == s);
        CHECK_FALSE(market::order_state_name(s).isEmpty());
    }
    // The keys are stored in the journal: these must never change.
    CHECK(market::order_state_key(S::PartiallyFilled) == "partially_filled");
    CHECK(market::order_state_key(S::PendingReplace) == "pending_replace");
    CHECK_FALSE(market::order_state_from_key("no-such-state").has_value());
}

TEST_CASE("only broker evidence outranks a Rejected that an error report said", "[trading][journal]") {
    using S = OrderState;
    // IB's 202: the broker's word that the order ended, whether it arrives as an error or not.
    CHECK(orders::outranks_error_rejection(S::Cancelled, true));
    CHECK(orders::outranks_error_rejection(S::Cancelled, false));
    // Evidence that the order exists, from the broker or as an execution.
    CHECK(orders::outranks_error_rejection(S::Working, false));
    CHECK(orders::outranks_error_rejection(S::PartiallyFilled, false));
    CHECK(orders::outranks_error_rejection(S::Filled, false));
    // Another error can be about something else; a Rejected or an Unknown is not evidence either way.
    CHECK_FALSE(orders::outranks_error_rejection(S::Working, true));
    CHECK_FALSE(orders::outranks_error_rejection(S::Rejected, false));
    CHECK_FALSE(orders::outranks_error_rejection(S::Unknown, false));
}

// ================================================================ P4: the restart reads this year's orders
namespace {

// An order placed at `at` and acknowledged; `end` (if any) ends it at `at` + 1 ms.
void write_order(orders::OrderJournal& j, const QString& ref, Millis at, std::optional<OrderState> end) {
    market::OrderOp op;
    op.op_id = ref + "-op";
    op.kind = market::OrderOp::Place;
    op.profile = "demo";
    op.account = "DEMO1";
    op.paper = market::PaperFlag::Paper;
    op.request.broker = "demo";
    op.request.account = "DEMO1";
    op.request.order_ref = ref;
    op.request.instrument.code = "S1";
    op.request.side = Side::Buy;
    op.request.type = market::OrderType::Limit;
    op.request.quantity = 10;
    op.request.limit_price = 10.0;
    j.record_op(op, at, {});
    j.mark_dispatched(op.op_id, at, "7");
    market::OrderUpdate u;
    u.handle = {"demo", ref, "7"};
    u.state = OrderState::Working;
    u.source = "order_status";
    u.account = "DEMO1";
    u.app_owned = true;
    u.time = at;
    j.append_update(ref, u);
    if (end) {
        u.state = *end;
        u.time = at + 1;
        j.append_update(ref, u);
    }
}

}  // namespace

TEST_CASE("the journal's restart read skips a final order from before the year; load(0) reads every order", "[trading][journal]") {
    QTemporaryDir dir;
    auto user = store::UserStore::open(dir.path() + "/user.db");
    orders::OrderJournal journal(*user);
    const Millis last_year = QDateTime(QDate(2026, 6, 1), QTime(12, 0)).toMSecsSinceEpoch();
    const Millis this_year = QDateTime(QDate(2027, 1, 15), QTime(12, 0)).toMSecsSinceEpoch();
    const Millis year_start = QDateTime(QDate(2027, 1, 1), QTime(0, 0)).toMSecsSinceEpoch();
    write_order(journal, "old-final", last_year, OrderState::Cancelled);
    write_order(journal, "old-open", last_year, std::nullopt);
    write_order(journal, "new-final", this_year, OrderState::Cancelled);
    journal.flush();
    auto refs = [](const auto& loaded) {
        QSet<QString> s;
        for (const auto& o : loaded) s.insert(o.order_ref);
        return s;
    };
    CHECK(refs(journal.load(year_start)) == QSet<QString>{"old-open", "new-final"});
    CHECK(refs(journal.load()) == QSet<QString>{"old-final", "old-open", "new-final"});
    // The events come with the orders kept (read by their refs, PERF-04): each order's state is its events' fold.
    for (const auto& o : journal.load(year_start)) CHECK(o.state == (o.order_ref == "new-final" ? OrderState::Cancelled : OrderState::Working));
    for (const auto& o : journal.load()) CHECK(o.state == (o.order_ref == "old-open" ? OrderState::Working : OrderState::Cancelled));
    REQUIRE(journal.load_order("old-final"));
    CHECK(journal.load_order("old-final")->state == OrderState::Cancelled);
    CHECK_FALSE(journal.load_order("no-such-order"));
    CHECK_FALSE(journal.load_order(""));
}

namespace {

// Every field of an order read from the journal, as text.
QString all_fields(const orders::JournalOrder& o, bool with_last_op = true) {
    auto n = [](double v) { return QString::number(v, 'g', 17); };
    QStringList f{o.order_ref, o.replaces_ref, o.broker, o.account, orders::paper_name(o.paper),
                  QString::fromUtf8(QJsonDocument(orders::request_to_json(o.request)).toJson(QJsonDocument::Compact)), n(o.max_quantity),
                  o.state ? market::order_state_key(*o.state) : "none", QString::number(o.state_from_error), o.broker_status, o.message,
                  n(o.filled), n(o.avg_fill), n(o.commission), QString::number(o.has_commission), o.broker_order_id, o.perm_ref, o.client_id,
                  o.last_op_kind, with_last_op ? o.last_op_id : QString(), QString::number(o.last_op_dispatched),
                  QString::number(o.created_at), QString::number(o.updated_at)};
    for (const auto& x : o.executions)
        f << x.exec_id << x.order_ref << x.symbol << x.account << x.corrects << n(x.qty) << n(x.price) << QString::number(x.time)
          << QString::number(int(x.side)) << (x.commission ? n(*x.commission) : "none");
    if (o.reported) f << QString::number(int(o.reported->type)) << n(o.reported->quantity) << n(o.reported->limit_price) << n(o.reported->stop_price);
    return f.join('|');
}

// Orders of every kind the start-up read chooses between, from last year (2026) and this one.
void write_mixed_history(orders::OrderJournal& j) {
    const Millis old = QDateTime(QDate(2026, 6, 1), QTime(12, 0)).toMSecsSinceEpoch();
    const Millis now = QDateTime(QDate(2027, 1, 15), QTime(12, 0)).toMSecsSinceEpoch();
    auto event = [&](const QString& ref, std::optional<OrderState> st, const QString& source, Millis at, const QString& message = {}) {
        market::OrderUpdate u;
        u.handle = {"demo", ref, "7"};
        if (st) u.state = *st;
        u.source = source;
        u.message = message;
        u.account = "DEMO1";
        u.app_owned = true;
        u.time = at;
        j.append_update(ref, u);
    };
    auto fill = [&](const QString& ref, const QString& id, double qty, double px, Millis at, const QString& corrects = {}) {
        market::Execution x;
        x.order_ref = ref;
        x.exec_id = id;
        x.symbol = "AAA";
        x.account = "DEMO1";
        x.qty = qty;
        x.price = px;
        x.time = at;
        x.corrects = corrects;
        j.append_execution(ref, x);
        x.commission = 1.25;
        j.append_execution(ref, x);
    };
    write_order(j, "old-cancelled", old, OrderState::Cancelled);
    write_order(j, "old-open", old + 10, std::nullopt);
    write_order(j, "old-late", old + 20, OrderState::Filled);  // filled, then a late Working: the last state isn't final
    event("old-late", OrderState::Working, "order_status", old + 25);
    write_order(j, "old-error", old + 30, std::nullopt);  // rejected by an error alone, then a fill, which outranks it
    event("old-error", OrderState::Rejected, "error", old + 32, "201");
    fill("old-error", "e1", 4, 10.5, old + 33);
    write_order(j, "old-refused", old + 35, std::nullopt);
    event("old-refused", OrderState::Rejected, "error", old + 36, "201");
    write_order(j, "old-corrected", old + 40, std::nullopt);
    fill("old-corrected", "c1", 6, 10, old + 42);
    fill("old-corrected", "c2", 5, 10.25, old + 43, "c1");
    event("old-corrected", OrderState::Filled, "order_status", old + 44);
    write_order(j, "new-final", now, OrderState::Cancelled);
    write_order(j, "new-open", now + 10, std::nullopt);
    fill("new-open", "n1", 1, 9.75, now + 12);
    event("ext:demo:99", OrderState::Working, "order_status", now + 20);  // from outside the app: never read
    // An op the app stopped after: no event at all.
    market::OrderOp op;
    op.op_id = "op-silent";
    op.kind = market::OrderOp::Place;
    op.account = "DEMO1";
    op.request.broker = "demo";
    op.request.order_ref = "old-silent";
    op.request.quantity = 3;
    j.record_op(op, old + 50, {});
    j.flush();
}

QStringList plan_of(store::UserStore& user, const QString& sql) {
    std::lock_guard lock(user.mutex());
    QStringList out;
    auto s = user.db().prepare("EXPLAIN QUERY PLAN " + sql);
    while (s.step()) out << s.text(3);
    return out;
}

}  // namespace

TEST_CASE("the start-up read and the one-order read give the same orders, with or without the index", "[trading][journal]") {
    QTemporaryDir dir;
    auto user = store::UserStore::open(dir.path() + "/user.db");
    orders::OrderJournal journal(*user);
    write_mixed_history(journal);
    const Millis year_start = QDateTime(QDate(2027, 1, 1), QTime(0, 0)).toMSecsSinceEpoch();
    auto fields = [](const QVector<orders::JournalOrder>& loaded) {
        QStringList out;
        for (const auto& o : loaded) out << all_fields(o);
        return out;
    };
    const auto everything = journal.load(), restart = journal.load(year_start);
    CHECK(everything.size() == 9);
    QStringList refs;
    for (const auto& o : restart) refs << o.order_ref;
    // Everything but last year's finished orders, oldest first.
    CHECK(refs == QStringList{"old-open", "old-late", "old-error", "old-silent", "new-final", "new-open"});
    // What the replay makes of them, written out: the comparisons below only say that the reads agree.
    auto at = [&](const QString& ref) { return *std::find_if(everything.begin(), everything.end(), [&](const auto& o) { return o.order_ref == ref; }); };
    CHECK(at("old-late").state == OrderState::Filled);
    CHECK((at("old-error").state == OrderState::PartiallyFilled && !at("old-error").state_from_error && at("old-error").filled == 4));
    CHECK((at("old-refused").state == OrderState::Rejected && at("old-refused").state_from_error && at("old-refused").message == "201"));
    const auto corrected = at("old-corrected");
    CHECK((corrected.state == OrderState::Filled && corrected.filled == 5 && corrected.avg_fill == 10.25 && corrected.commission == 1.25));
    REQUIRE(corrected.executions.size() == 1);
    CHECK(corrected.executions[0].exec_id == "c2");
    CHECK_FALSE(at("old-silent").state);
    CHECK((at("old-silent").last_op_id == "op-silent" && !at("old-silent").last_op_dispatched && at("old-silent").max_quantity == 3));
    for (const auto& o : everything) {
        INFO(o.order_ref.toStdString());
        const auto one = journal.load_order(o.order_ref);
        REQUIRE(one);
        CHECK(all_fields(*one) == all_fields(o));
    }
    CHECK_FALSE(journal.load_order("ext:demo:99"));
    // The index only makes it faster.
    REQUIRE(user->db().exec("DROP INDEX order_event_state"));
    CHECK(fields(journal.load()) == fields(everything));
    CHECK(fields(journal.load(year_start)) == fields(restart));
}

TEST_CASE("the start-up read finds last states through their own index, and one order through its ref", "[trading][journal]") {
    QTemporaryDir dir;
    auto user = store::UserStore::open(dir.path() + "/user.db");
    const auto startup = plan_of(*user, orders::startup_read_sql());
    const auto one = plan_of(*user, orders::one_order_read_sql());
    INFO(startup.join("\n").toStdString() << "\n--\n" << one.join("\n").toStdString());
    CHECK(startup.contains("SCAN order_event USING INDEX order_event_state"));
    CHECK(startup.filter("SCAN order_event").size() == 1);
    CHECK(startup.filter("SCAN e").isEmpty());
    CHECK(one.contains("SEARCH order_op USING INDEX order_op_ref (order_ref=?)"));
    CHECK(one.filter("SCAN").isEmpty());
}

TEST_CASE("the user store's v6 migration keeps every journal row and drops what nothing reads", "[store][journal]") {
    QTemporaryDir dir;
    const QString path = dir.path() + "/user2.db";
    auto rows = [](store::Db& db, const QString& table) {
        QStringList out;
        auto columns = db.prepare(QString("SELECT group_concat('quote(' || name || ')', ' || ''|'' || ') FROM pragma_table_info('%1')").arg(table));
        REQUIRE(columns.step());
        auto s = db.prepare(QString("SELECT %1 FROM %2 ORDER BY rowid").arg(columns.text(0), table));
        while (s.step()) out << s.text(0);
        return out;
    };
    auto exists = [](store::Db& db, const QString& name) {
        auto s = db.prepare("SELECT count(*) FROM sqlite_master WHERE name = ?1");
        s.bind(1, name);
        return s.step() && s.i64(0) == 1;
    };
    QStringList ops, events;
    qint64 list = 0;
    {
        auto user = store::UserStore::open(path);
        orders::OrderJournal journal(*user);
        write_mixed_history(journal);
        list = user->add_watchlist("Mine");
        for (const char* symbol : {"AAA", "BBB"}) {
            store::WatchItem it;
            it.list_id = list;
            it.symbol = symbol;
            it.decimals = 3;
            REQUIRE(user->add_watch_item(it) > 0);
        }
    }
    {
        auto db = store::Db::open(path);
        REQUIRE(db);
        REQUIRE(make_user_store_v5(*db));
        REQUIRE(db->exec("UPDATE watch_item SET instrument_id = 77; INSERT INTO order_preview (payload_json, at) VALUES ('{}', 1);"));
        ops = rows(*db, "order_op");
        events = rows(*db, "order_event");
        REQUIRE(ops.size() == 9);
        REQUIRE(events.size() > 15);
    }
    auto user = store::UserStore::open(path);
    REQUIRE(user);
    CHECK(user->opened_version() == 5);
    CHECK_FALSE(user->newer_than_build());
    CHECK(user->db().user_version() == store::UserStore::known_version());
    CHECK(rows(user->db(), "order_op") == ops);
    CHECK(rows(user->db(), "order_event") == events);
    CHECK_FALSE(exists(user->db(), "order_preview"));
    CHECK_FALSE(exists(user->db(), "order_current"));
    CHECK(exists(user->db(), "order_event_state"));
    const auto items = user->watch_items(list);
    REQUIRE(items.size() == 2);
    CHECK((items[0].symbol == "AAA" && items[1].symbol == "BBB" && items[1].decimals == 3));
    // The copy from before holds everything, the dropped table too.
    auto before = store::Db::open(path + ".bak-v5", true);
    REQUIRE(before);
    CHECK(before->user_version() == 5);
    CHECK(rows(*before, "order_op") == ops);
    CHECK(rows(*before, "order_event") == events);
    CHECK(exists(*before, "order_preview"));
}

TEST_CASE("a journal that can't be read to its end says so", "[store][journal]") {
    QTemporaryDir dir;
    auto user = store::UserStore::open(dir.path() + "/user2.db");
    orders::OrderJournal journal(*user);
    write_mixed_history(journal);
    const Millis year_start = QDateTime(QDate(2027, 1, 1), QTime(0, 0)).toMSecsSinceEpoch();
    auto all_failed = [&](bool expected) {
        bool everything = !expected, restart = !expected, one = !expected;
        (void)journal.load(0, &everything);
        (void)journal.load(year_start, &restart);
        const auto order = journal.load_order("old-open", &one);
        CHECK(everything == expected);
        CHECK(restart == expected);
        CHECK(one == expected);
        CHECK(order.has_value() != expected);
    };
    all_failed(false);
    const auto whole = journal.load(year_start).size();
    // One read that breaks off is tried again, and says nothing.
    int breaks = 1;
    sqlite3_progress_handler(user->db().raw(), 20, [](void* n) { return *static_cast<int*>(n) > 0 ? (*static_cast<int*>(n))-- : 0; }, &breaks);
    bool once = true;
    CHECK(journal.load(year_start, &once).size() == whole);
    CHECK(breaks == 0);
    CHECK_FALSE(once);
    // SQLite breaks each statement off after its first few steps, as it does on a damaged page.
    sqlite3_progress_handler(user->db().raw(), 20, [](void*) { return 1; }, nullptr);
    all_failed(true);
    sqlite3_progress_handler(user->db().raw(), 0, nullptr, nullptr);
    all_failed(false);
    // The orders alone, without their events, aren't the whole either.
    REQUIRE(user->db().exec("ALTER TABLE order_event RENAME TO gone"));
    all_failed(true);
}

TEST_CASE("an order record that can't be read keeps placing and changing orders off, not cancelling the ones it could", "[trading][journal]") {
    TradeRig rig;
    const auto placed = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.90));
    REQUIRE(placed.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(placed.order_ref).state == OrderState::Working; }));
    REQUIRE_FALSE(rig.svc->place_refusal("demo", "DEMO001"));
    rig.journal->flush();
    auto refused = [&] {
        const auto no = rig.svc->place_refusal("demo", "DEMO001");
        return no && no->code == "journal.unread";
    };
    // The order the app read stays its own, and can be cancelled. The one it couldn't read comes back with the broker's report
    // as one from outside the app, which can't be cancelled here (the message says so).
    bool read = true;
    SECTION("at the start") {
        REQUIRE(rig.user->db().exec("ALTER TABLE order_event RENAME TO gone"));
        rig.restart();
        REQUIRE(rig.spin_until([&] { return !rig.svc->place_refusal("demo", "DEMO001") || refused(); }));
        CHECK(refused());
        REQUIRE(rig.spin_until([&] { return rig.svc->order(placed.order_ref) != nullptr; }));
        read = false;
    }
    SECTION("when the broker reports an order that isn't in memory") {
        REQUIRE(rig.user->db().exec("ALTER TABLE order_op RENAME TO gone"));
        int told = 0;
        QObject::connect(rig.svc.get(), &orders::OrderService::accounts_changed, [&] { ++told; });
        auto u = update_for(rig, placed.order_ref, OrderState::Working);
        u.handle = {"demo", "from-an-earlier-year", "99"};
        publish(rig, u);
        CHECK(refused());
        CHECK(told > 0);  // the forms check again
        REQUIRE(rig.user->db().exec("ALTER TABLE gone RENAME TO order_op"));  // only that read failed: a cancel can be recorded
        CHECK(refused());                                                     // until a start reads it whole
    }
    CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Buy, 5, 9.80)), "journal.unread", Issue::Refusal));
    const auto amend = rig.svc->amend_draft(placed.order_ref, 12, 9.85);
    REQUIRE(amend);
    const auto issues = rig.svc->validate(*amend);
    INFO(codes(issues).toStdString());
    REQUIRE(rig.order(placed.order_ref).app_owned == read);
    CHECK(has(issues, read ? "journal.unread" : "order.outside", Issue::Refusal));
    swa::orders::Draft cancel;
    cancel.kind = market::OrderOp::Cancel;
    cancel.target_ref = placed.order_ref;
    cancel.request = rig.order(placed.order_ref).request;
    CHECK_FALSE(has(rig.svc->validate(cancel), "journal.unread", Issue::Refusal));
    CHECK(has(rig.svc->validate(cancel), "order.outside", Issue::Refusal) == !read);
    CHECK(rig.svc->cancel(placed.order_ref).sent == read);
}

TEST_CASE("earlier orders that can't be read leave trading on, and none are shown half read", "[trading][journal]") {
    TradeRig rig;
    const Millis last_year = QDateTime(QDate(QDate::currentDate().year() - 1, 6, 1), QTime(12, 0)).toMSecsSinceEpoch();
    write_order(*rig.journal, "old-final", last_year, OrderState::Cancelled);
    rig.journal->flush();
    rig.restart();
    REQUIRE_FALSE(rig.svc->place_refusal("demo", "DEMO001"));
    REQUIRE(rig.user->db().exec("ALTER TABLE order_event RENAME TO gone"));
    CHECK_FALSE(rig.svc->show_earlier());
    CHECK(rig.svc->order("old-final") == nullptr);  // without its events it would show as one that may still be working
    CHECK_FALSE(rig.svc->place_refusal("demo", "DEMO001"));
    REQUIRE(rig.user->db().exec("ALTER TABLE gone RENAME TO order_event"));
    CHECK(rig.svc->show_earlier());
    REQUIRE(rig.svc->order("old-final"));
    CHECK(rig.svc->order("old-final")->state == OrderState::Cancelled);
}

TEST_CASE("the start-up read keeps an old order whose fill outranks an error, whatever else the events hold", "[trading][journal]") {
    QTemporaryDir dir;
    auto user = store::UserStore::open(dir.path() + "/user2.db");
    orders::OrderJournal journal(*user);
    write_mixed_history(journal);
    const Millis year_start = QDateTime(QDate(2027, 1, 1), QTime(0, 0)).toMSecsSinceEpoch();
    // Rejected by an error, then by the broker itself, then a fill: the broker's word is final (O5). The read, which only
    // sees a rejected order with a fill, keeps it all the same: it may read too much, never too little.
    const Millis old = QDateTime(QDate(2026, 6, 1), QTime(12, 0)).toMSecsSinceEpoch();
    write_order(journal, "old-twice", old, std::nullopt);
    for (const char* source : {"error", "order_status"}) {
        market::OrderUpdate u;
        u.handle = {"demo", "old-twice", "7"};
        u.state = OrderState::Rejected;
        u.source = source;
        u.time = old + 1;
        journal.append_update("old-twice", u);
    }
    market::Execution x;
    x.order_ref = "old-twice";
    x.exec_id = "twice-1";
    x.qty = 4;
    x.price = 10;
    x.time = old + 2;
    journal.append_execution("old-twice", x);
    journal.flush();
    REQUIRE(journal.load_order("old-twice"));
    REQUIRE(journal.load_order("old-twice")->state == OrderState::Rejected);
    CHECK_FALSE(journal.load_order("old-twice")->state_from_error);
    auto refs = [&] {
        QStringList out;
        for (const auto& o : journal.load(year_start)) out << o.order_ref;
        return out;
    };
    const auto before = refs();
    CHECK(before.contains("old-error"));          // rejected by an error alone, then filled: the replay says partially filled
    CHECK(before.contains("old-twice"));
    CHECK_FALSE(before.contains("old-refused"));  // rejected by an error alone, and nothing else
    // A final event with no ref, which only an edit from outside can make, hides no order.
    REQUIRE(user->db().exec("INSERT INTO order_event (order_ref, source, state) VALUES (NULL, 'order_status', 'filled')"));
    CHECK(refs() == before);
}

TEST_CASE("an order reported as not recorded is not in the journal, and a queued event isn't lost with it", "[store][journal]") {
    QTemporaryDir dir;
    const QString path = dir.path() + "/user2.db";
    auto user = store::UserStore::open(path);
    REQUIRE(user);
    orders::OrderJournal journal(*user);
    write_order(journal, "first", 1000, std::nullopt);
    journal.flush();
    // Another program holds the lock until just after the writer has given up on its transaction.
    auto other = store::Db::open(path);
    REQUIRE(other);
    sqlite3_busy_handler(user->db().raw(), [](void* o, int) {
        static_cast<store::Db*>(o)->exec("ROLLBACK");
        return 0;
    }, other.get());
    market::OrderOp op;
    op.op_id = "op-second";
    op.kind = market::OrderOp::Place;
    op.request.order_ref = "second";
    REQUIRE(other->exec("BEGIN IMMEDIATE"));
    CHECK_FALSE(journal.record_op(op, 2000));  // so nothing is sent
    CHECK(journal.op_count("second") == 0);    // and no start shows it as an order that may have been
    REQUIRE(other->exec("BEGIN IMMEDIATE"));
    market::OrderUpdate u;
    u.handle = {"demo", "first", "7"};
    u.state = OrderState::Filled;
    u.source = "order_status";
    u.time = 3000;
    journal.append_update("first", u);
    journal.flush();
    REQUIRE(journal.load_order("first"));
    CHECK(journal.load_order("first")->state == OrderState::Filled);
    CHECK(journal.record_op(op, 4000));
    CHECK(journal.op_count("second") == 1);
}

TEST_CASE("a restart leaves a finished order from an earlier year in the journal; show_earlier reads it in", "[trading][journal]") {
    TradeRig rig;
    // By the wall clock, which the restart's read runs on (the service reads the journal before the rig sets its clock).
    const Millis last_year = QDateTime(QDate(QDate::currentDate().year() - 1, 6, 1), QTime(12, 0)).toMSecsSinceEpoch();
    write_order(*rig.journal, "old-final", last_year, OrderState::Cancelled);
    rig.journal->flush();
    rig.restart();
    CHECK(rig.svc->order("old-final") == nullptr);
    rig.svc->show_earlier();
    REQUIRE(rig.svc->order("old-final"));
    CHECK(rig.svc->order("old-final")->state == OrderState::Cancelled);
    rig.svc->show_earlier();  // a second call changes nothing
    CHECK(rig.svc->orders().size() == 1);
}

TEST_CASE("a restart reads every order finished this year, with its executions", "[trading][journal]") {
    TradeRig rig;
    // Decision A of the cleanup plan, and RUNTIME_MODEL.md D2: this year's orders, not only the last few days' (DEF-03).
    const Millis jan = QDateTime(QDate(QDate::currentDate().year(), 1, 1), QTime(1, 0)).toMSecsSinceEpoch();
    write_order(*rig.journal, "jan-final", jan, OrderState::Filled);
    market::Execution x;
    x.order_ref = "jan-final";
    x.exec_id = "jan-x1";
    x.account = "DEMO1";
    x.symbol = "S1";
    x.qty = 10;
    x.price = 10.0;
    x.time = jan;
    rig.journal->append_execution("jan-final", x);
    rig.journal->flush();
    rig.restart();
    REQUIRE(rig.svc->order("jan-final"));
    CHECK(rig.svc->order("jan-final")->state == OrderState::Filled);
    CHECK(rig.svc->executions_of("demo").size() == 1);  // the portfolio's transactions include it
}

TEST_CASE("the Filled and Closed tabs list earlier days only with Show earlier orders on", "[trading][ui]") {
    const Millis now = QDateTime(QDate(2027, 1, 15), QTime(12, 0)).toMSecsSinceEpoch();
    orders::TrackedOrder filled;
    filled.state = OrderState::Filled;
    filled.created = filled.updated = now - 2 * 86400000LL;
    orders::TrackedOrder cancelled = filled;
    cancelled.state = OrderState::Cancelled;
    using Tab = ui::OrdersModel::Tab;
    CHECK_FALSE(ui::OrdersModel::in_tab(filled, Tab::Filled, now));
    CHECK(ui::OrdersModel::in_tab(filled, Tab::Filled, now, true));
    CHECK_FALSE(ui::OrdersModel::in_tab(cancelled, Tab::Closed, now));
    CHECK(ui::OrdersModel::in_tab(cancelled, Tab::Closed, now, true));
}

// ================================================================ P5: the unknown count and the ref index
namespace {

int recount_unknown(const orders::OrderService& svc) {
    int n = 0;
    for (const auto& o : svc.orders())
        n += o.app_owned && o.state == OrderState::Unknown && !o.resolved && o.broker_status != "done_for_day";
    return n;
}

}  // namespace

TEST_CASE("the unknown count equals the unknown orders through an unacknowledged order, a resolution and a restart", "[trading][counts]") {
    TradeRig rig;
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;  // never sent: the acknowledgement times out and the order is Unknown
    rig.broker->set_faults(hold);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Unknown; }, 3000));
    CHECK(rig.svc->unknown_count() == 1);
    CHECK(rig.svc->unknown_count() == recount_unknown(*rig.svc));
    rig.restart();  // the journal's load adds the order back as Unknown
    CHECK(rig.svc->unknown_count() == 1);
    CHECK(rig.svc->unknown_count() == recount_unknown(*rig.svc));
    rig.svc->mark_resolved(ref);
    CHECK(rig.svc->unknown_count() == 0);
    CHECK(rig.svc->unknown_count() == recount_unknown(*rig.svc));
}

TEST_CASE("an order Alpaca ended for the day is Unknown but not counted as unresolved", "[trading][counts]") {
    TradeRig rig;
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    rig.broker->set_faults(hold);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Unknown; }, 3000));
    CHECK(rig.svc->unknown_count() == 1);
    // The broker's own word for it: the day has ended. The state stays Unknown (no guess), but it is not a problem to resolve.
    market::OrderUpdate u;
    u.handle = {"demo", ref, "9001"};
    u.state = OrderState::Unknown;
    u.broker_status = "done_for_day";
    u.account = rig.order(ref).account;
    u.source = "order_status";
    u.message = "Ended for the day by Alpaca.";
    u.time = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).broker_status == "done_for_day"; }, 3000));
    CHECK(rig.order(ref).state == OrderState::Unknown);
    CHECK(rig.svc->unknown_count() == 0);
    CHECK(rig.svc->unknown_count() == recount_unknown(*rig.svc));
}

// ================================================================ A3 review: fills, gates and unwinds (B1, B2, B3)
TEST_CASE("a fill the order already holds under another id is not counted again", "[trading][counts]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 2, 9.00));  // rests; the demo doesn't fill it
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working; }, 3000));
    auto fill = [&](const QString& exec_id, double qty, double cum) {
        market::Execution x;
        x.account = rig.order(ref).account;
        x.order_ref = ref;
        x.exec_id = exec_id;
        x.symbol = "DEMO1";
        x.side = Side::Buy;
        x.qty = qty;
        x.cum_qty = cum;
        x.time = QDateTime::currentMSecsSinceEpoch();
        x.received = x.time;
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    };
    fill("stream-1", 1, 1);      // the stream's execution
    fill("activity-1", 1, 1);    // the same share from the FILL activity, under its own id (a reconcile after a restart)
    REQUIRE(rig.spin_until([&] { return rig.order(ref).executions.size() >= 1; }, 3000));
    spin(50);
    CHECK(rig.order(ref).filled() == Catch::Approx(1));
    fill("activity-2", 1, 2);    // the second share is new
    REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() > 1.5; }, 3000));
    CHECK(rig.order(ref).filled() == Catch::Approx(2));
}

TEST_CASE("a router whose trading is gated by its own checks is not refused by its status topic", "[trading][gates]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.status_separate = true;  // as the Alpaca router: its status is another connection
    rig.broker->set_faults(f);
    auto st = *rig.hub.last(hub::BrokerStatusTopic{"demo"});
    st.state = "disconnected";
    rig.hub.publish(hub::BrokerStatusTopic{"demo"}, st);
    spin(50);
    CHECK_FALSE(has(rig.issues(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00)), "account.missing", Issue::Refusal));
    // The same status refuses a router whose trading depends on its status (IB's connection).
    rig.broker->set_faults({});
    rig.hub.publish(hub::BrokerStatusTopic{"demo"}, st);
    spin(50);
    CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00)), "account.missing", Issue::Refusal));
}

TEST_CASE("a replacement the broker never took undoes the pending change on the order it replaced", "[trading][counts]") {
    demo::DemoBroker::Options replace_mode;
    replace_mode.replace_mode = true;  // Alpaca's way: a change is a new order that replaces the old (the demo amends in place otherwise)
    TradeRig rig(replace_mode);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working; }, 3000));
    demo::DemoBroker::Faults hold;
    hold.drop_acks = true;  // the change is sent and never acknowledged: the replacement stays Submitting
    rig.broker->set_faults(hold);
    const auto amend = rig.svc->amend_draft(ref, 12, 9.10);
    REQUIRE(amend);
    REQUIRE(rig.send(*amend).sent);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::PendingReplace; }, 3000));
    const QString new_ref = rig.order(ref).replaced_by;
    REQUIRE_FALSE(new_ref.isEmpty());
    // Alpaca has no such replacement (the router's lookup found nothing): the change never took effect.
    market::OrderUpdate u;
    u.handle.broker = "demo";
    u.handle.order_ref = new_ref;
    u.state = OrderState::Rejected;
    u.account = rig.order(ref).account;
    u.source = "lookup";
    u.message = "Alpaca has no order for this change; it did not take effect.";
    u.time = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working; }, 3000));
    CHECK_FALSE(rig.order(ref).pending_amend.has_value());
    CHECK(rig.order(ref).request.quantity == Catch::Approx(10));  // the change is not shown as made
    CHECK(rig.order(new_ref).state == OrderState::Rejected);
    // The lookup came too early: the replacement works after all, and the broker's word stands.
    u.source = "order_status";
    u.state = OrderState::Working;
    u.message.clear();
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    CHECK(rig.spin_until([&] { return rig.order(new_ref).state == OrderState::Working; }, 3000));
}

// ================================================================ C5: a cancel the broker doesn't confirm
TEST_CASE("a cancel the broker doesn't confirm is checked with the broker at once", "[trading][cancel]") {
    TradeRig rig;
    const QString ref = closing_order(rig, 300, 100);  // a working sell above the market: it doesn't fill
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;  // the cancel is never sent, so the broker still has the order working
    rig.broker->set_faults(hold);
    const auto r = rig.svc->cancel(ref);
    REQUIRE(r.sent);
    // The acknowledgement times out; the reconciliation reads the broker's state at once, and the order is working there.
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working && !rig.order(ref).pending_cancel; }, 3000));
    CHECK(rig.svc->unknown_count() == 0);
}

// ================================================================ the journal's columns: op_id, client_id, remaining
namespace {

struct OpRow {
    QString op_id, kind;
};

QVector<OpRow> op_rows(TradeRig& rig, const QString& where, const QString& ref) {
    rig.journal->flush();
    std::lock_guard lock(rig.user->mutex());
    auto s = rig.user->db().prepare("SELECT op_id, kind FROM order_op WHERE " + where + " ORDER BY rowid");
    s.bind(1, ref);
    QVector<OpRow> out;
    while (s.step()) out.push_back({s.text(0), s.text(1)});
    return out;
}

// Each event's op_id, in the order the events were written ("NULL" for none).
QStringList event_ops(TradeRig& rig, const QString& ref, const QString& source = {}) {
    rig.journal->flush();
    std::lock_guard lock(rig.user->mutex());
    auto s = rig.user->db().prepare("SELECT op_id FROM order_event WHERE order_ref = ?1 AND (?2 = '' OR source = ?2) ORDER BY id");
    s.bind(1, ref).bind(2, source);
    QStringList out;
    while (s.step()) out << (s.is_null(0) ? QString("NULL") : s.text(0));
    return out;
}

}  // namespace

TEST_CASE("each event is written under the last op the app recorded for its order", "[trading][journal]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working; }, 3000));
    const auto place = op_rows(rig, "order_ref = ?1", ref);
    REQUIRE(place.size() == 1);
    CHECK(rig.order(ref).last_op == place[0].op_id);
    const QStringList placed = event_ops(rig, ref);
    REQUIRE(placed.size() >= 2);  // the local Submitting, then the broker's Working
    for (const auto& id : placed) CHECK(id == place[0].op_id);

    const auto amend = rig.svc->amend_draft(ref, 12, 9.00);
    REQUIRE(amend);
    REQUIRE(rig.send(*amend).sent);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working && rig.order(ref).request.quantity == 12; }, 3000));
    const auto ops = op_rows(rig, "order_ref = ?1", ref);
    REQUIRE(ops.size() == 2);
    CHECK(ops[1].kind == "amend");
    const QStringList amended = event_ops(rig, ref).mid(placed.size());
    REQUIRE_FALSE(amended.isEmpty());  // PendingReplace, then the broker's acknowledgement
    for (const auto& id : amended) CHECK(id == ops[1].op_id);

    // An execution goes under the op too (one the broker reports for the order: the demo's limit isn't reached).
    market::Execution x;
    x.account = rig.order(ref).account;
    x.order_ref = ref;
    x.exec_id = "test.x1";
    x.symbol = "DEMO1";
    x.side = Side::Buy;
    x.qty = 2;
    x.price = 9.00;
    x.commission = 1.0;
    x.time = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).filled() == 2; }, 3000));
    CHECK(event_ops(rig, ref, "execution") == QStringList{ops[1].op_id});
    CHECK(event_ops(rig, ref, "commission") == QStringList{ops[1].op_id});

    REQUIRE(rig.svc->cancel(ref).sent);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Cancelled; }, 3000));
    const auto all = op_rows(rig, "order_ref = ?1", ref);
    REQUIRE(all.size() == 3);
    CHECK(event_ops(rig, ref).last() == all[2].op_id);
    CHECK_FALSE(event_ops(rig, ref).contains("NULL"));

    rig.restart();  // the journal names the last op as the running app did
    CHECK(rig.order(ref).last_op == all[2].op_id);
}

TEST_CASE("a replaced order writes its events under the replace, which is recorded under the replacement", "[trading][journal]") {
    demo::DemoBroker::Options replace_mode;
    replace_mode.replace_mode = true;
    TradeRig rig(replace_mode);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working; }, 3000));
    const int before = int(event_ops(rig, ref).size());
    const auto amend = rig.svc->amend_draft(ref, 12, 9.00);
    REQUIRE(amend);
    const auto sent = rig.send(*amend);
    REQUIRE(sent.sent);
    const QString new_ref = sent.order_ref;
    REQUIRE(new_ref != ref);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Replaced && rig.order(new_ref).state == OrderState::Working; }, 3000));
    const auto replace = op_rows(rig, "replaces_ref = ?1", ref);
    REQUIRE(replace.size() == 1);
    CHECK(op_rows(rig, "order_ref = ?1", new_ref).front().op_id == replace[0].op_id);  // the replacement's own place
    for (const auto& id : event_ops(rig, ref).mid(before)) CHECK(id == replace[0].op_id);  // PendingReplace, Replaced
    for (const auto& id : event_ops(rig, new_ref)) CHECK(id == replace[0].op_id);
    CHECK(rig.order(ref).last_op == replace[0].op_id);

    rig.restart();
    CHECK(rig.order(ref).last_op == replace[0].op_id);
    CHECK(rig.order(new_ref).last_op == replace[0].op_id);
}

TEST_CASE("an order from outside the app has no op on its events", "[trading][journal][outside]") {
    TradeRig rig;
    market::OrderUpdate u;
    u.handle = {"demo", "", "900"};
    u.perm_ref = "p900";
    u.app_owned = false;
    u.state = OrderState::Working;
    u.account = "DEMO001";
    u.source = "open_order";
    u.time = QDateTime::currentMSecsSinceEpoch();
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:p900") != nullptr; }, 3000));
    CHECK(event_ops(rig, "ext:demo:p900") == QStringList{"NULL"});
}

TEST_CASE("each op records the API client it was sent as, and a change sent as another client is refused", "[trading][client]") {
    demo::DemoBroker::Options as17;
    as17.client_id = "17";
    TradeRig rig(as17);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working; }, 3000));
    CHECK(rig.order(ref).client_id == "17");
    {
        rig.journal->flush();
        std::lock_guard lock(rig.user->mutex());
        auto s = rig.user->db().prepare("SELECT client_id, typeof(client_id) FROM order_op WHERE order_ref = ?1");
        s.bind(1, ref);
        REQUIRE(s.step());
        CHECK(s.i64(0) == 17);
        CHECK(s.text(1) == "integer");
    }

    // The app now connects as client 18 (the setting was changed): the order's id would name client 18's order, or none.
    rig.broker->set_client_id("18");
    auto refused = [&] {
        const auto amend = rig.svc->amend_draft(ref, 12, 9.00);
        REQUIRE(amend);
        CHECK(has(rig.issues(*amend), "order.client", Issue::Refusal));
        const auto c = rig.svc->cancel(ref);
        CHECK_FALSE(c.sent);
        CHECK(c.message.contains("client 17"));
        CHECK(rig.svc->cancel_all_working("demo", "DEMO001").isEmpty());
        CHECK(rig.journal->op_count(ref) == 1);  // nothing recorded
    };
    refused();
    SECTION("after a restart too: the client is read from the journal before any report names it") {
        rig.svc.reset();
        rig.journal->flush();
        rig.journal.reset();
        rig.make_service();  // reads the journal; the hub delivers nothing until the event loop runs
        CHECK(rig.order(ref).client_id == "17");
        swa::orders::Draft d;
        d.kind = market::OrderOp::Cancel;
        d.target_ref = ref;
        CHECK(has(rig.issues(d), "order.client", Issue::Refusal));
        // The broker's reconcile then reports the order with the client that placed it.
        REQUIRE(rig.spin_until([&] { return rig.order(ref).state == OrderState::Working; }, 3000));
        CHECK(rig.order(ref).client_id == "17");
        refused();
    }
    SECTION("connected as the client that placed it again, the change goes") {
        rig.broker->set_client_id("17");
        const auto amend = rig.svc->amend_draft(ref, 12, 9.00);
        REQUIRE(amend);
        CHECK_FALSE(has(rig.issues(*amend), "order.client", Issue::Refusal));
        CHECK(rig.svc->cancel(ref).sent);
    }
}

TEST_CASE("an order id reported for another client doesn't match an order the broker hasn't named by its permanent reference",
          "[trading][client]") {
    demo::DemoBroker::Options as17;
    as17.client_id = "17";
    TradeRig rig(as17);
    demo::DemoBroker::Faults quiet;
    quiet.drop_acks = true;  // the order is written (it has the broker's id) and no report names its permanent reference
    rig.broker->set_faults(quiet);
    rig.svc->set_ack_timeout_ms(5000);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.spin_until([&] { return !rig.order(ref).broker_order_id.isEmpty(); }, 3000));
    REQUIRE(rig.order(ref).perm_ref.isEmpty());
    const QString id = rig.order(ref).broker_order_id;

    market::OrderUpdate u;
    u.handle = {"demo", "", id};
    u.state = OrderState::Working;
    u.account = rig.order(ref).account;
    u.app_owned = false;
    u.source = "open_order";
    u.time = QDateTime::currentMSecsSinceEpoch();
    u.client_id = "18";
    u.perm_ref = "p-other";
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    REQUIRE(rig.spin_until([&] { return rig.svc->order("ext:demo:p-other") != nullptr; }, 3000));
    CHECK(rig.order(ref).perm_ref.isEmpty());  // client 18's order with the same id is another order
    CHECK(rig.order(ref).state == OrderState::Submitting);

    u.client_id = "17";
    u.perm_ref = "p-mine";
    rig.hub.publish(market::OrdersTopic{"demo"}, u);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).perm_ref == "p-mine"; }, 3000));  // the same client's id is this order
    CHECK(rig.order(ref).state == OrderState::Working);
}

TEST_CASE("the journal keeps what remains as the broker reports it, for diagnosis", "[trading][journal]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return rig.order(r.order_ref).state == OrderState::Working; }, 3000));
    rig.journal->flush();
    std::lock_guard lock(rig.user->mutex());
    auto s = rig.user->db().prepare("SELECT source, remaining FROM order_event WHERE order_ref = ?1 ORDER BY id");
    s.bind(1, r.order_ref);
    bool reported = false;
    while (s.step()) {
        if (s.text(0) == "local") {
            CHECK(s.is_null(1));  // the app's own events have no broker figure
        } else {
            REQUIRE_FALSE(s.is_null(1));
            CHECK(s.f64(1) == Catch::Approx(10));
            reported = true;
        }
    }
    CHECK(reported);
}

// ================================================================ round 3
TEST_CASE("an error that isn't a known refusal stops the wait for an amend but keeps it in the netting", "[trading][amend][netting]") {
    TradeRig rig;
    const QString ref = closing_order(rig, 300, 100);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    rig.broker->set_faults(hold);
    REQUIRE(rig.send(*rig.svc->amend_draft(ref, 200, 31.10)).sent);
    REQUIRE(rig.order(ref).state == OrderState::PendingReplace);
    publish(rig, refusal(rig, ref, false, false));  // some error on the acknowledged order: nothing says the amend failed
    CHECK(rig.order(ref).state == OrderState::Working);
    CHECK(rig.order(ref).pending_amend.has_value());
    CHECK(free_to_close(rig) == 100);  // the amend may still land: 200 counts
    CHECK(has(rig.issues(*rig.svc->amend_draft(ref, 150, 31.00)), "order.amend.pending", Issue::Refusal));
    publish(rig, refusal(rig, ref, false, true));  // a known refusal releases it
    CHECK_FALSE(rig.order(ref).pending_amend.has_value());
    CHECK(free_to_close(rig) == 200);
}

TEST_CASE("a fill the order status reported before its execution is held back until the execution arrives", "[trading][positions]") {
    TradeRig rig;
    rig.broker->set_position("DEMO1", 10, 25);
    rig.wait_position("DEMO1", 10);
    const auto first = rig.send(rig.place(TradeRig::stock(), Side::Sell, 6, 31.00));
    REQUIRE(first.sent);
    auto done = update_for(rig, first.order_ref, OrderState::Filled);
    done.filled = 6;  // orderStatus says Filled; no execDetails yet
    publish(rig, done);
    REQUIRE(rig.order(first.order_ref).state == OrderState::Filled);
    CHECK(free_to_close(rig) == 4);  // the fill is not in the list yet, as far as anyone knows
    auto x = exec_for("s1", rig.order(first.order_ref).broker_order_id, rig.order(first.order_ref).perm_ref, 6, 1);
    x.side = Side::Sell;  // received long before the list's as-of time
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    spin(50);
    CHECK(rig.order(first.order_ref).filled() == 6);
    CHECK(free_to_close(rig) == 10);  // the execution is in, and the list is past it: no double count
}

TEST_CASE("two fills of one order: a list that has only the first is as of before the second", "[trading][positions]") {
    TradeRig rig;
    rig.broker->set_position("DEMO1", 100, 25);
    rig.wait_position("DEMO1", 100);
    const auto first = rig.send(rig.place(TradeRig::stock(), Side::Sell, 100, 31.00));
    REQUIRE(first.sent);
    const QString id = rig.order(first.order_ref).broker_order_id, perm = rig.order(first.order_ref).perm_ref;
    const Millis t1 = QDateTime::currentMSecsSinceEpoch() + 100, t2 = t1 + 50;
    auto x1 = exec_for("f1", id, perm, 40, t1);
    auto x2 = exec_for("f2", id, perm, 60, t2);
    x1.side = x2.side = Side::Sell;
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x1);
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x2);
    auto done = update_for(rig, first.order_ref, OrderState::Filled);
    done.filled = 100;
    publish(rig, done);
    REQUIRE(rig.order(first.order_ref).state == OrderState::Filled);
    // IB's position message for the first fill: 60 left. As of before the second fill.
    market::PositionList list;
    list.complete = true;
    list.generation = rig.broker->connection_generation();
    list.time = t2 - 1;
    market::Position p;
    p.account = "DEMO001";
    p.symbol = "DEMO1";
    p.qty = 60;
    list.positions.push_back(p);
    rig.hub.publish(market::PositionsTopic{"demo"}, list);
    rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == std::optional<double>(60); });
    CHECK(free_to_close(rig) == 0);  // the real position is 0: a sell of 60 must not pass as a covered close
    CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Sell, 60, 32.00)), "close.over", Issue::Refusal));
    // A later list (the second fill's message): released.
    list.time = t2 + 1;
    list.positions.front().qty = 40;  // (something else changed the position; nothing is held now)
    rig.hub.publish(market::PositionsTopic{"demo"}, list);
    rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == std::optional<double>(40); });
    CHECK(free_to_close(rig) == 40);
}
