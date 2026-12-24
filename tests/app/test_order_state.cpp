// SPDX-License-Identifier: Apache-2.0
// SWA tests: the one rule for an order's state (src/trading/order_state.hpp; docs/dry-efficiency-plan.md DE9, 0021 O4 to
// O6), live and after a restart, and the seeded restart-equivalence test. Synthetic only.
#include <random>

#include "restart_equivalence.hpp"
#include "trading_rig.hpp"

using namespace swa;
using namespace swa_test;

namespace {

using S = OrderState;

std::string key(S s) { return market::order_state_key(s).toStdString(); }

// An order the broker has said nothing about: no acknowledgement, no permanent reference.
QString unacked(TradeRig& rig, double qty) {
    demo::DemoBroker::Faults f;
    f.drop_acks = true;
    rig.broker->set_faults(f);
    rig.svc->set_ack_timeout_ms(60000);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, qty, 9.00));
    REQUIRE(r.sent);
    REQUIRE(rig.order(r.order_ref).perm_ref.isEmpty());
    REQUIRE(rig.order(r.order_ref).state == S::Submitting);
    return r.order_ref;
}

void execute(TradeRig& rig, const QString& ref, const QString& id, double qty) {
    auto x = exec_for(id, rig.order(ref).broker_order_id, rig.order(ref).perm_ref, qty);
    x.order_ref = ref;
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    REQUIRE(rig.spin_until([&] { return rig.order(ref).executions.count(id) == 1; }));
}

}  // namespace

TEST_CASE("the rule for an order's state: what a final state gives way to", "[trading][state]") {
    using orders::fold_state;
    auto is = [](const orders::StateFold& f, S s, bool from_error) { return f.state == s && f.from_error == from_error; };
    CHECK(is(fold_state(S::Submitting, false, S::Rejected, "error"), S::Rejected, true));
    CHECK(is(fold_state(S::Working, false, S::Rejected, "order_status"), S::Rejected, false));
    // O5: the broker's own Rejected takes over an error's, and no later error reopens or reflags it.
    CHECK(is(fold_state(S::Rejected, true, S::Rejected, "order_status"), S::Rejected, false));
    // A lookup that found nothing may have been too early: not the broker's own word.
    CHECK(is(fold_state(S::PendingReplace, false, S::Rejected, "lookup"), S::Rejected, true));
    CHECK(is(fold_state(S::Rejected, true, S::Rejected, "lookup"), S::Rejected, true));
    CHECK(is(fold_state(S::Rejected, false, S::Rejected, "lookup"), S::Rejected, false));
    CHECK(is(fold_state(S::Rejected, true, S::Rejected, "error"), S::Rejected, true));
    for (const auto* source : {"error", "order_status", "local", "execution"})
        for (S s : {S::Submitting, S::Working, S::PartiallyFilled, S::Filled, S::Cancelled, S::Rejected, S::Unknown}) {
            CHECK(is(fold_state(S::Rejected, false, s, source), S::Rejected, false));
            CHECK(is(fold_state(S::Filled, false, s, source), S::Filled, false));
            CHECK(is(fold_state(S::Cancelled, false, s, source), S::Cancelled, false));
        }
    // The app's own decision after an error stands over it; a broker's Unknown doesn't.
    CHECK(is(fold_state(S::Rejected, true, S::Unknown, "local"), S::Unknown, false));
    CHECK(is(fold_state(S::Rejected, true, S::Unknown, "order_status"), S::Rejected, true));
    CHECK_FALSE(orders::fill_state(0, 10));
    CHECK(orders::fill_state(4, 10) == S::PartiallyFilled);
    CHECK(orders::fill_state(10, 10) == S::Filled);
    CHECK(orders::fill_state(4, 0) == S::PartiallyFilled);  // a quantity nobody gave covers nothing
}

TEST_CASE("the broker's own Rejected is final: it clears an error's, and a later error doesn't reopen it (O5)", "[trading][state][errors]") {
    TradeRig rig;
    const QString ref = unacked(rig, 10);
    SECTION("an error's first, then the broker's") {
        publish(rig, update_for(rig, ref, S::Rejected, "error"));
        REQUIRE(rig.order(ref).final_from_error);
        publish(rig, update_for(rig, ref, S::Rejected));
    }
    SECTION("the broker's first, then an error's, with no permanent reference") {
        publish(rig, update_for(rig, ref, S::Rejected));
        publish(rig, update_for(rig, ref, S::Rejected, "error"));
    }
    SECTION("the broker's first, then an error's, with a permanent reference") {
        auto u = update_for(rig, ref, S::Rejected);
        u.perm_ref = "p-77";
        publish(rig, u);
        REQUIRE(rig.order(ref).perm_ref == "p-77");
        auto late = update_for(rig, ref, S::Rejected, "error");
        late.message = "a late error";
        publish(rig, late);
        CHECK(rig.order(ref).warning.isEmpty());  // nothing says the order is being checked with the broker: it ended
        CHECK(rig.order(ref).message.isEmpty());
        rig.journal->flush();
        CHECK(rig.journal->load_order(ref)->message.isEmpty());  // nor does it give the reason after a restart
    }
    CHECK(key(rig.order(ref).state) == "rejected");
    CHECK_FALSE(rig.order(ref).final_from_error);
    check_loaded(*rig.svc, *rig.journal);
    publish(rig, update_for(rig, ref, S::Working));  // final now: a late status changes nothing
    CHECK(key(rig.order(ref).state) == "rejected");
    check_loaded(*rig.svc, *rig.journal);
}

TEST_CASE("an error's Rejected never ends an order with fills, whichever came first (O6)", "[trading][state][errors]") {
    TradeRig rig;
    const QString ref = unacked(rig, 10);
    // The state the error's report left, before the demo broker answers the question it raises with the order as it has it.
    QStringList states;
    QObject::connect(rig.svc.get(), &swa::orders::OrderService::order_changed, rig.svc.get(), [&](const QString& r) {
        if (r == ref) states << market::order_state_key(rig.svc->order(r)->state);
    });
    SECTION("a partial fill, then the error") {
        execute(rig, ref, "x1", 4);
        spin(20);
        states.clear();
        publish(rig, update_for(rig, ref, S::Rejected, "error"));
        CHECK(states.value(0).toStdString() == "partially_filled");
        CHECK_FALSE(states.contains("rejected"));
        CHECK(rig.order(ref).filled() == 4);
    }
    SECTION("a fill a status reported, then the error") {
        auto u = update_for(rig, ref, S::Submitting);
        u.filled = 3;
        publish(rig, u);
        states.clear();
        publish(rig, update_for(rig, ref, S::Rejected, "error"));
        CHECK(states.value(0).toStdString() == "partially_filled");
        CHECK_FALSE(states.contains("rejected"));
        CHECK(rig.order(ref).filled() == 3);
    }
    SECTION("fills that cover a quantity the broker lowered, then the error: Filled, and the journal says so") {
        auto u = update_for(rig, ref, S::Working);
        u.details = details_of(4, 9.00);  // 10 was placed: the replay alone couldn't tell that 4 is all of it
        publish(rig, u);
        REQUIRE(rig.order(ref).request.quantity == 4);
        u = update_for(rig, ref, S::Submitting);
        u.filled = 4;
        publish(rig, u);
        REQUIRE(key(rig.order(ref).state) != "filled");
        publish(rig, update_for(rig, ref, S::Rejected, "error"));
        CHECK(key(rig.order(ref).state) == "filled");
    }
    SECTION("the error, then a fill that covers the order") {
        publish(rig, update_for(rig, ref, S::Rejected, "error"));
        REQUIRE(rig.order(ref).final_from_error);
        execute(rig, ref, "x1", 10);
        CHECK(key(rig.order(ref).state) == "filled");
    }
    SECTION("the error, then a status that says nothing but a fill") {
        publish(rig, update_for(rig, ref, S::Rejected, "error"));
        auto u = update_for(rig, ref, S::Unknown);
        u.filled = 2;
        publish(rig, u);
        CHECK(key(rig.order(ref).state) == "partially_filled");
    }
    CHECK_FALSE(rig.order(ref).final_from_error);
    check_loaded(*rig.svc, *rig.journal);
}

TEST_CASE("rows from before the rule: an error's Rejected with fills that cover the order replays as Filled (O6)", "[trading][state][journal]") {
    TradeRig rig;
    const QString ref = unacked(rig, 10);
    // As a stop between the rows, or an older build, left them: the error and the fills, and nothing the app made of them.
    auto err = update_for(rig, ref, S::Rejected, "error");
    double qty = 0;
    std::string want;
    SECTION("covered") { qty = 10, want = "filled"; }
    SECTION("not covered") { qty = 4, want = "partially_filled"; }
    SECTION("covered, but a report gave the order a larger quantity") {
        auto w = update_for(rig, ref, S::Working);
        w.details = details_of(15, 9.00);
        rig.journal->append_update(ref, w);
        qty = 10, want = "partially_filled";
    }
    rig.journal->append_update(ref, err);
    SECTION("a later Replaced doesn't hide it from the start-up read") {
        qty = 4, want = "partially_filled";
        rig.journal->append_update(ref, update_for(rig, ref, S::Replaced));
    }
    auto x = exec_for("old-1", {}, {}, qty);
    rig.journal->append_execution(ref, x);
    rig.journal->flush();
    const auto j = rig.journal->load_order(ref);
    REQUIRE(j);
    REQUIRE(j->state);
    CHECK(key(*j->state) == want);
    CHECK_FALSE(j->state_from_error);
    QStringList kept;
    for (const auto& o : rig.journal->load(std::numeric_limits<Millis>::max())) kept << o.order_ref;
    if (want != "filled") CHECK(kept.contains(ref));
}

TEST_CASE("a fill known only from the broker's status survives a restart, and isn't held back from a close twice (O4)", "[trading][state][positions]") {
    TradeRig rig;
    rig.bid = 30.00;
    rig.ask = 30.05;
    rig.broker->set_position("DEMO1", 10, 25);
    rig.wait_position("DEMO1", 10);
    const auto sell = rig.send(rig.place(TradeRig::stock(), Side::Sell, 6, 31.00));
    REQUIRE(sell.sent);
    auto done = update_for(rig, sell.order_ref, S::Filled);
    done.filled = 6;
    publish(rig, done);
    REQUIRE(rig.order(sell.order_ref).state == S::Filled);
    REQUIRE(rig.order(sell.order_ref).executions.empty());
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 4);  // the positions may not have it yet
    check_loaded(*rig.svc, *rig.journal);

    rig.broker->set_position("DEMO1", 4, 25);  // the list the next connection starts with has the fill
    rig.restart();
    rig.wait_position("DEMO1", 4);
    const auto& o = rig.order(sell.order_ref);
    CHECK(key(o.state) == "filled");
    CHECK(o.filled() == 6);
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 4);
    CHECK(has(rig.issues(rig.place(TradeRig::stock(), Side::Sell, 4, 31.00)), "close.covered", Issue::Pass));
}

TEST_CASE("a refused change that leaves the order waiting for another isn't loaded as Rejected", "[trading][state][errors]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(60000);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    rig.broker->set_faults(hold);
    REQUIRE(rig.send(*rig.svc->amend_draft(r.order_ref, 12, 9.50)).sent);
    REQUIRE(rig.svc->cancel(r.order_ref).sent);
    REQUIRE(rig.order(r.order_ref).state == S::PendingCancel);
    // An error that doesn't say which of the two changes it is about: the order keeps waiting.
    publish(rig, update_for(rig, r.order_ref, S::Rejected, "error"));
    REQUIRE(rig.order(r.order_ref).state == S::PendingCancel);
    check_loaded(*rig.svc, *rig.journal);
}

TEST_CASE("fills that cover only the smaller quantity of an unconfirmed amend don't end the order", "[trading][state][amend]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.order(ref).state == S::Working);
    demo::DemoBroker::Faults hold;
    hold.hold_dispatch = true;
    // A restart whose broker hasn't said a word about the order yet: on connecting, IB sends the executions first.
    auto restart_unheard = [&] {
        rig.svc.reset();
        rig.broker->stop();
        demo::DemoBroker::Options o;
        o.fill_interval_ms = 0;
        rig.broker = std::make_unique<demo::DemoBroker>(rig.hub, o);
        rig.broker->start();
        rig.restart();
        REQUIRE(rig.order(ref).state == S::Unknown);
    };
    SECTION("raised, and no answer: the first quantity fills") {
        rig.svc->set_ack_timeout_ms(50);
        rig.broker->set_faults(hold);
        REQUIRE(rig.send(*rig.svc->amend_draft(ref, 20, 9.00)).sent);
        REQUIRE(rig.spin_until([&] { return !rig.order(ref).amend_waiting; }));
        REQUIRE(rig.order(ref).pending_amend);
        execute(rig, ref, "a1", 10);
    }
    SECTION("lowered, and a restart: the fills arrive before the broker's word on the order") {
        rig.broker->set_faults(hold);
        REQUIRE(rig.send(*rig.svc->amend_draft(ref, 5, 9.00)).sent);
        restart_unheard();
        REQUIRE(rig.order(ref).request.quantity == 5);
        execute(rig, ref, "a1", 5);
    }
    SECTION("raised outside the app, and a restart") {
        auto u = update_for(rig, ref, S::Working);
        u.details = details_of(15, 9.00);
        publish(rig, u);
        REQUIRE(rig.order(ref).request.quantity == 15);
        restart_unheard();
        execute(rig, ref, "a1", 10);
    }
    CHECK(key(rig.order(ref).state) == "partially_filled");
    CHECK(rig.order(ref).cancellable());
    check_loaded(*rig.svc, *rig.journal);
    auto done = update_for(rig, ref, S::Filled);  // the broker's own word still ends it
    done.filled = rig.order(ref).filled();
    publish(rig, done);
    CHECK(key(rig.order(ref).state) == "filled");
    check_loaded(*rig.svc, *rig.journal);
}

TEST_CASE("a finished order keeps its quantity and price over a restart", "[trading][state][amend]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    REQUIRE(rig.order(ref).state == S::Working);
    double quantity = 0, limit = 9.00;
    SECTION("an amend the broker refused isn't part of it") {
        demo::DemoBroker::Faults hold;
        hold.hold_dispatch = true;
        rig.broker->set_faults(hold);
        REQUIRE(rig.send(*rig.svc->amend_draft(ref, 12, 9.10)).sent);
        auto no = update_for(rig, ref, S::Unknown, "error");
        no.warning_only = no.change_refused = no.refusal_certain = true;
        publish(rig, no);
        REQUIRE(rig.order(ref).state == S::Working);
        quantity = 10;
    }
    SECTION("an amend that landed is") {
        REQUIRE(rig.send(*rig.svc->amend_draft(ref, 12, 9.10)).sent);
        REQUIRE(rig.spin_until([&] { return rig.order(ref).request.quantity == 12; }));
        quantity = 12, limit = 9.10;
    }
    SECTION("an amend only the fill confirms is") {
        rig.svc->set_ack_timeout_ms(60000);
        demo::DemoBroker::Faults hold;
        hold.hold_dispatch = true;
        rig.broker->set_faults(hold);
        REQUIRE(rig.send(*rig.svc->amend_draft(ref, 12, 9.10)).sent);
        quantity = 12, limit = 9.10;
    }
    SECTION("the broker lowered it") {
        auto u = update_for(rig, ref, S::Working);
        u.details = details_of(4, 8.90);
        publish(rig, u);
        quantity = 4, limit = 8.90;
    }
    auto done = update_for(rig, ref, S::Filled);
    done.filled = quantity;
    publish(rig, done);
    REQUIRE(rig.order(ref).state == S::Filled);
    CHECK(rig.order(ref).request.quantity == quantity);
    CHECK(rig.order(ref).request.limit_price == Catch::Approx(limit));
    check_loaded(*rig.svc, *rig.journal, true);
}

TEST_CASE("a fill only a status reported isn't free to close while the order still works", "[trading][state][positions]") {
    TradeRig rig;
    rig.bid = 30.00;
    rig.ask = 30.05;
    rig.broker->set_position("DEMO1", 10, 25);
    rig.wait_position("DEMO1", 10);
    const auto sell = rig.send(rig.place(TradeRig::stock(), Side::Sell, 6, 31.00));
    REQUIRE(sell.sent);
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 4);
    auto part = update_for(rig, sell.order_ref, S::PartiallyFilled);
    part.filled = 2;
    publish(rig, part);
    REQUIRE(rig.order(sell.order_ref).executions.empty());
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 4);  // the position list still says 10
    auto x = exec_for("s1", rig.order(sell.order_ref).broker_order_id, rig.order(sell.order_ref).perm_ref, 2);
    x.order_ref = sell.order_ref;
    x.side = Side::Sell;
    rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    REQUIRE(rig.spin_until([&] { return rig.order(sell.order_ref).executions.size() == 1; }));
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == 4);  // held once, not twice
}

TEST_CASE("an execution a correction replaced counts no more, though the broker reports it again", "[trading][state][executions]") {
    TradeRig rig;
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    auto first = exec_for("c.01", rig.order(r.order_ref).broker_order_id, rig.order(r.order_ref).perm_ref, 6);
    first.order_ref = r.order_ref;
    first.cum_qty = 6;
    auto second = first;
    second.exec_id = "c.02";
    second.qty = second.cum_qty = 5;
    second.corrects = "c.01";
    auto send = [&](const market::Execution& x) {
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        spin(30);
    };
    send(first);
    send(second);
    REQUIRE(rig.order(r.order_ref).filled() == 5);
    SECTION("in the same run") {}
    SECTION("after a restart") { rig.restart(); }
    SECTION("with its commission") { first.commission = 1.0; }
    auto again = first;  // as IB does on a new connection: the original with no word of its correction, then the correction
    again.corrects.clear();
    send(again);
    CHECK(rig.order(r.order_ref).filled() == 5);
    CHECK(key(rig.order(r.order_ref).state) != "filled");
    send(second);
    CHECK(rig.order(r.order_ref).filled() == 5);
    CHECK(rig.order(r.order_ref).executions.size() == 1);
    CHECK(key(rig.order(r.order_ref).state) != "filled");
    check_loaded(*rig.svc, *rig.journal);
}

TEST_CASE("an order marked resolved that then filled isn't resolved again after a restart", "[trading][state]") {
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(50);
    demo::DemoBroker::Faults f;
    f.drop_acks = true;
    f.reconcile_incomplete = true;
    rig.broker->set_faults(f);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);
    const QString ref = r.order_ref;
    publish(rig, update_for(rig, ref, S::Unknown));
    REQUIRE(rig.order(ref).state == S::Unknown);
    rig.svc->mark_resolved(ref);
    REQUIRE(rig.order(ref).resolved);
    check_loaded(*rig.svc, *rig.journal);  // resolved, both ways
    execute(rig, ref, "x1", 2);
    REQUIRE_FALSE(rig.order(ref).resolved);
    auto u = update_for(rig, ref, S::Unknown);
    u.broker_status.clear();
    publish(rig, u);
    REQUIRE(rig.order(ref).state == S::Unknown);
    CHECK_FALSE(rig.order(ref).resolved);
    check_loaded(*rig.svc, *rig.journal);
}

TEST_CASE("a bracket's three orders load as the running app holds them, from the send to the exit's fill", "[trading][state][equivalence][bracket]") {
    TradeRig rig;
    swa::orders::BracketDraft d;
    d.entry = rig.request(TradeRig::stock(), Side::Buy, 10, 9.90);
    d.target_price = 10.40;
    d.stop_type = market::OrderType::Stop;
    d.stop_price = 9.60;
    QVector<Issue> list;
    const auto c = rig.svc->confirm_bracket(d, {}, &list);
    INFO(codes(list).toStdString());
    REQUIRE(c);
    const auto r = rig.svc->submit_bracket(*c);
    REQUIRE(r.sent);
    check_loaded(*rig.svc, *rig.journal);
    auto all = [&](std::array<S, 3> want) {
        const bool there = rig.spin_until([&] {
            for (int k = 0; k < 3; ++k)
                if (rig.order(r.order_refs[k]).state != want[k]) return false;
            return true;
        });
        spin(20);
        check_loaded(*rig.svc, *rig.journal);
        return there;
    };
    auto fill = [&](int k, double qty, double price) { rig.broker->fill(rig.order(r.order_refs[k]).broker_order_id, qty, price); };
    CHECK(all({S::Working, S::Working, S::Working}));
    fill(0, 4, 9.90);
    CHECK(all({S::PartiallyFilled, S::Working, S::Working}));
    rig.restart();
    rig.svc->reconcile();
    CHECK(all({S::PartiallyFilled, S::Working, S::Working}));
    fill(0, 6, 9.90);
    CHECK(all({S::Filled, S::Working, S::Working}));
    fill(1, 10, 10.40);
    CHECK(all({S::Filled, S::Filled, S::Cancelled}));
    rig.restart();
    rig.svc->reconcile();
    CHECK(all({S::Filled, S::Filled, S::Cancelled}));
}

namespace {

// Random events for one order at a time: the broker's reports and executions by hand, the app's own ops through the service
// and what the demo broker itself does. Only what a broker module can deliver: an exec id keeps its values. One a
// correction replaced may be reported again, as IB does after a reconnect. Now and then the app restarts in between.
struct RandomOrders {
    TradeRig& rig;
    std::mt19937 rng;
    QString prefix;
    QStringList refs;
    int execs{0};
    std::map<QString, market::Execution> reported;  // by exec id, as first reported
    double px{8.00};
    std::map<std::string, int> seen;  // what was reached, so the test can say it covered the cases

    RandomOrders(TradeRig& r, quint32 seed) : rig(r), rng(seed), prefix(QString("r%1-").arg(seed)) {}
    int pick(int n) { return int(rng() % quint32(n)); }
    bool one_in(int n) { return pick(n) == 0; }
    void settle() { spin(2); }

    void faults() {
        demo::DemoBroker::Faults f;
        f.drop_acks = one_in(2);
        f.hold_dispatch = one_in(6);
        f.refuse_dispatch = !f.hold_dispatch && one_in(8);
        f.duplicate_events = one_in(4);
        rig.broker->set_faults(f);
        rig.svc->set_ack_timeout_ms(one_in(5) ? 1 : 60000);  // some waits run out at once
    }
    void place() {
        faults();
        rig.clock += 10'000;  // past the duplicate check
        px = px > 9.5 ? 8.00 : px + 0.01;
        const auto d = rig.place(TradeRig::stock(), Side::Buy, 2 + pick(9), std::round(px * 100) / 100);
        QVector<Issue> issues;
        if (const auto c = rig.svc->confirm(d, {}, &issues)) {
            const auto r = rig.svc->submit(*c);
            if (!r.order_ref.isEmpty()) refs << r.order_ref;
        }
        settle();
    }
    void report(const QString& ref) {
        static constexpr S states[] = {S::Submitting, S::Working, S::Working, S::PartiallyFilled, S::Filled, S::Cancelled, S::Rejected, S::Unknown};
        const auto& o = rig.order(ref);
        auto u = update_for(rig, ref, states[pick(8)], one_in(3) ? "open_order" : "order_status");
        if (one_in(3)) {  // an error: a rejection, a cancel (IB's 202), or a state nobody can tell
            u.source = "error";
            u.state = one_in(5) ? S::Cancelled : one_in(5) ? S::Unknown : S::Rejected;
            u.message = "synthetic error";
        } else {
            if (one_in(3)) u.filled = pick(int(o.request.quantity) + 1);
            if (one_in(3)) u.details = details_of(one_in(4) ? 1 + pick(12) : o.request.quantity, o.request.limit_price);
            if (one_in(6)) u.perm_ref = "p-" + ref;
            u.broker_status = one_in(2) ? "Synthetic" : "";
        }
        if (one_in(8)) {
            u.source = "error";
            u.warning_only = true;
            u.change_refused = one_in(2);
            u.refusal_certain = one_in(2);
            if (one_in(2)) u.refused = market::OrderUpdate::Refused::Cancel;
        }
        rig.hub.publish(market::OrdersTopic{"demo"}, u);
    }
    void execution(const QString& ref) {
        const auto& o = rig.order(ref);
        auto x = exec_for(prefix + QString::number(++execs), o.broker_order_id, o.perm_ref, 1 + pick(int(o.request.quantity)));
        x.order_ref = ref;
        x.price = 9.00 + pick(20) * 0.01;
        if (!o.executions.empty() && one_in(2)) {
            auto it = o.executions.begin();
            std::advance(it, pick(int(o.executions.size())));
            if (one_in(2)) {
                x.corrects = it->first;  // a correction: another quantity under a new id
            } else {
                x = it->second;  // the same again, perhaps with its commission now
                x.corrects.clear();
                if (!x.commission) x.commission = 1.25;
            }
        }
        if (!o.corrected.empty() && one_in(3))
            if (auto it = reported.find(*o.corrected.begin()); it != reported.end()) {
                x = it->second;
                x.corrects.clear();
                ++seen["a corrected execution again"];
            }
        reported.emplace(x.exec_id, x);
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
    }
    void step(const QString& ref) {
        const auto& o = rig.order(ref);
        switch (pick(12)) {
        case 0: case 1: case 2: case 3: case 4: report(ref); break;
        case 5: case 6: execution(ref); break;
        case 7: rig.svc->cancel(ref); break;
        case 8:
            if (const auto d = rig.svc->amend_draft(ref, std::max(1.0, o.filled() + 1 + pick(6)), 8.50))
                if (const auto c = rig.svc->confirm(*d, {})) {
                    const auto r = rig.svc->submit(*c);
                    if (!r.order_ref.isEmpty() && !refs.contains(r.order_ref)) refs << r.order_ref;
                }
            break;
        case 9: rig.broker->fill(o.broker_order_id, 1, 9.00); break;
        case 10: rig.svc->mark_resolved(ref); break;
        default: faults(); break;
        }
        settle();
        const auto& n = rig.order(ref);
        ++seen[key(n.state) + (n.final_from_error ? " by an error" : "")];
        if (!n.executions.empty()) ++seen["executions"];
        else if (n.filled() > 0) ++seen["filled by a status alone"];
    }
};

// Seeds 1 to 40; SWA_STATE_SEED and SWA_STATE_SEEDS (at least 40) name others.
quint32 first_seed() { return quint32(std::max(1, qEnvironmentVariableIntValue("SWA_STATE_SEED"))); }
quint32 seed_count() { return quint32(std::max(40, qEnvironmentVariableIntValue("SWA_STATE_SEEDS"))); }

}  // namespace

TEST_CASE("after any sequence of events a restart gives the state the running app has", "[trading][state][equivalence]") {
    std::map<std::string, int> seen;
    const quint32 first = first_seed(), last = first + seed_count();
    for (quint32 seed = first; seed < last;) {
        demo::DemoBroker::Options o;
        o.replace_mode = seed / 20 % 2;  // both amend models
        TradeRig rig(o);
        for (int k = 0; k < 20 && seed < last; ++k, ++seed) {
            CAPTURE(seed);
            RandomOrders make(rig, seed);
            make.place();
            if (make.refs.isEmpty()) continue;
            for (int i = 4 + make.pick(12); i > 0; --i) {
                const QString ref = make.refs[make.pick(int(make.refs.size()))];
                if (make.one_in(20)) {
                    rig.restart();
                    ++make.seen["a restart in between"];
                }
                make.step(ref);
                // Every step, the order alone; the whole journal once per seed.
                rig.journal->flush();
                const auto j = rig.journal->load_order(ref);
                REQUIRE(j);
                const auto& live = rig.order(ref);
                const S replayed = j->state.value_or(S::Submitting);
                INFO("step " << i << ": the app says " << key(live.state) << ", the journal " << key(replayed));
                REQUIRE(market::order_state_terminal(live.state) == market::order_state_terminal(replayed));
                if (market::order_state_terminal(live.state)) {
                    REQUIRE(key(live.state) == key(replayed));
                    REQUIRE(live.final_from_error == j->state_from_error);
                }
                REQUIRE(live.filled() == Catch::Approx(j->filled));
            }
            for (const auto& [what, n] : make.seen) seen[what] += n;
        }
        INFO("the seeds before " << seed);
        check_loaded(*rig.svc, *rig.journal);
    }
    // What the sequences reached: without these the test would say little.
    for (const auto* what : {"submitting", "working", "partially_filled", "pending_replace", "pending_cancel", "filled", "cancelled",
                             "rejected", "rejected by an error", "unknown", "executions", "filled by a status alone", "a corrected execution again",
                             "a restart in between"}) {
        INFO(what);
        CHECK(seen[what] > 0);
    }
}

TEST_CASE("after a restart and a reconcile the states are those of the app that ran on", "[trading][state][equivalence]") {
    // Driven through the broker alone, so it knows every order as the app does.
    const quint32 first = first_seed(), count = seed_count() / 10;
    for (quint32 seed = first; seed < first + count; ++seed) {
        CAPTURE(seed);
        demo::DemoBroker::Options o;
        o.replace_mode = seed % 2;
        TradeRig rig(o);
        std::mt19937 rng(seed);
        auto pick = [&](int n) { return int(rng() % quint32(n)); };
        QStringList refs;
        for (int k = 0; k < 6; ++k) {
            rig.clock += 10'000;
            const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 2 + pick(8), 8.00 + k * 0.01));
            REQUIRE(r.sent);
            refs << r.order_ref;
        }
        for (int i = 0; i < 14; ++i) {
            const QString ref = refs[pick(int(refs.size()))];
            const auto& t = rig.order(ref);
            switch (pick(6)) {
            case 0: rig.svc->cancel(ref); break;
            case 1: rig.broker->cancel_outside(t.broker_order_id); break;
            case 2:
                if (const auto d = rig.svc->amend_draft(ref, t.filled() + 1 + pick(5), 8.50))
                    if (const auto c = rig.svc->confirm(*d, {})) {
                        const auto r = rig.svc->submit(*c);
                        if (!r.order_ref.isEmpty() && !refs.contains(r.order_ref)) refs << r.order_ref;
                    }
                break;
            default:
                if (t.working() && t.filled() < t.request.quantity) rig.broker->fill(t.broker_order_id, 1 + pick(int(t.request.quantity - t.filled())), 9.00);
                break;
            }
            spin(3);
        }
        rig.svc->reconcile();
        REQUIRE(rig.spin_until([&] {
            for (const auto& x : rig.svc->orders())
                if (x.state == S::PendingCancel || x.state == S::PendingReplace || x.state == S::Submitting || x.state == S::Unknown) return false;
            return true;
        }));
        struct Was { S state; double filled, avg, quantity; };
        std::map<QString, Was> before;
        for (const auto& x : rig.svc->orders()) before[x.order_ref] = {x.state, x.filled(), x.avg_fill(), x.request.quantity};
        check_loaded(*rig.svc, *rig.journal, true);
        rig.restart();
        rig.svc->reconcile();
        rig.spin_until([&] { return rig.svc->unknown_count() == 0; });
        CHECK(rig.svc->orders().size() == before.size());
        for (const auto& [ref, was] : before) {
            INFO(ref.toStdString());
            CHECK(key(rig.order(ref).state) == key(was.state));
            CHECK(rig.order(ref).filled() == Catch::Approx(was.filled));
            CHECK(rig.order(ref).avg_fill() == Catch::Approx(was.avg));
            if (was.state != S::Replaced) CHECK(rig.order(ref).request.quantity == was.quantity);
        }
    }
}
