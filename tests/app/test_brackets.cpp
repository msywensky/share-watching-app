// SPDX-License-Identifier: Apache-2.0
// Brackets in the order service, the journal and the demo broker (docs/bracket-orders-plan.md B2, decision 0018): one
// confirmation and one journal transaction for three legs, the bracket price rule, exits counted once in the netting, the
// demo's held exits and OCO, the app's cancel of exits whose entry ended unfilled, the reduced-position flag, leg amends
// and a restart. The router-level bracket section of the conformance suite is in broker_conformance.hpp.
#include <catch_amalgamated.hpp>

#include "test_support.hpp"
#include "trading_rig.hpp"

using namespace swa_test;
using swa::market::BracketRole;
using swa::market::OrderType;
using swa::orders::BracketDraft;

namespace {

// A bracket on DEMO1 (bid 10.00, ask 10.05): the entry at `entry` (a limit unless `type` says otherwise), the take profit at
// `target`, the stop loss at `stop`.
BracketDraft bracket(TradeRig& rig, Side side, double qty, double entry, double target, double stop,
                     OrderType stop_type = OrderType::Stop, double stop_limit = kNaN, OrderType type = OrderType::Limit) {
    BracketDraft d;
    d.entry = rig.request(TradeRig::stock(), side, qty, type == OrderType::Market ? kNaN : entry);
    d.entry.type = type;
    if (type == OrderType::Stop) {
        d.entry.limit_price = kNaN;
        d.entry.stop_price = entry;
    }
    d.target_price = target;
    d.stop_type = stop_type;
    d.stop_price = stop;
    d.stop_limit_price = stop_limit;
    return d;
}

swa::orders::BracketSubmitResult send_bracket(TradeRig& rig, const BracketDraft& d, const QSet<QString>& acks = {}) {
    QVector<Issue> list;
    auto c = rig.svc->confirm_bracket(d, acks, &list);
    if (!c) {
        swa::orders::BracketSubmitResult r;
        r.issues = list;
        r.message = "not confirmed: " + codes(list);
        return r;
    }
    return rig.svc->submit_bracket(*c);
}

const swa::orders::TrackedOrder& leg(TradeRig& rig, const swa::orders::BracketSubmitResult& r, int k) { return rig.order(r.order_refs[k]); }

bool all_working(TradeRig& rig, const swa::orders::BracketSubmitResult& r) {
    for (int k = 0; k < 3; ++k)
        if (leg(rig, r, k).state != OrderState::Working) return false;
    return true;
}

}  // namespace

TEST_CASE("a bracket's three legs are confirmed once, journaled together and sent as one", "[trading][bracket]") {
    TradeRig rig;
    const int before = rig.broker->dispatched();
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE_FALSE(r.bracket_id.isEmpty());
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    CHECK(rig.broker->dispatched() == before + 3);

    const auto& e = leg(rig, r, 0);
    const auto& tp = leg(rig, r, 1);
    const auto& sl = leg(rig, r, 2);
    CHECK(e.request.bracket_role == BracketRole::Entry);
    CHECK(tp.request.bracket_role == BracketRole::TakeProfit);
    CHECK(sl.request.bracket_role == BracketRole::StopLoss);
    for (const auto* o : {&e, &tp, &sl}) CHECK(o->request.bracket_id == r.bracket_id);
    CHECK(e.request.parent_ref.isEmpty());
    CHECK(tp.request.parent_ref == e.order_ref);
    CHECK(sl.request.parent_ref == e.order_ref);
    // The exits: the other side, the entry's quantity, a limit and a stop, closing by rule.
    CHECK(tp.request.side == Side::Sell);
    CHECK(tp.request.type == OrderType::Limit);
    CHECK(tp.request.limit_price == Catch::Approx(10.40));
    CHECK(sl.request.type == OrderType::Stop);
    CHECK(sl.request.stop_price == Catch::Approx(9.60));
    CHECK(tp.request.quantity == Catch::Approx(10));
    CHECK(tp.request.effect == market::PositionEffect::Close);
    CHECK(sl.request.effect == market::PositionEffect::Close);
    // Held: waiting for the entry, shown as such, though the state is Working.
    CHECK(rig.svc->held(tp));
    CHECK(rig.svc->held(sl));
    CHECK_FALSE(rig.svc->held(e));
    CHECK(rig.svc->bracket_orders(r.bracket_id).size() == 3);

    SECTION("a restart restores the three with their roles and the bracket") {
        rig.restart();
        CHECK(rig.svc->bracket_orders(r.bracket_id).size() == 3);
        CHECK(rig.order(r.order_refs[1]).request.bracket_role == BracketRole::TakeProfit);
        CHECK(rig.order(r.order_refs[2]).request.parent_ref == r.order_refs[0]);
        REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
        CHECK(rig.svc->held(rig.order(r.order_refs[1])));
    }
}

TEST_CASE("a bracket is recorded all or nothing: a failed journal commit sends none", "[trading][bracket][crash]") {
    TradeRig rig;
    const int before = rig.broker->dispatched();
    const size_t orders = rig.svc->orders().size();
    rig.journal->fail_next_commit();
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("journal"));
    CHECK(rig.svc->orders().size() == orders);
    CHECK(rig.broker->dispatched() == before);
    rig.restart();
    CHECK(rig.svc->orders().size() == orders);
}

TEST_CASE("a bracket stopped after its intent is three orders that may have been sent", "[trading][bracket][crash]") {
    TradeRig rig;
    rig.svc->set_crash_hook([](swa::orders::OrderService::CrashPoint p) { return p == swa::orders::OrderService::CrashPoint::AfterIntent; });
    const int before = rig.broker->dispatched();
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    CHECK_FALSE(r.sent);
    CHECK(rig.broker->dispatched() == before);
    rig.restart();
    for (int k = 0; k < 3; ++k) {
        const auto& o = rig.order(r.order_refs[k]);
        CHECK(o.state == OrderState::Unknown);
        CHECK(o.maybe_sent);
        CHECK(o.request.bracket_id == r.bracket_id);
    }
}

TEST_CASE("the bracket's prices are checked in order, and each exit by its role", "[trading][bracket][validate]") {
    TradeRig rig;  // bid 10.00, ask 10.05
    auto i = [&](const BracketDraft& d) { return rig.svc->validate_bracket(d); };
    SECTION("a buy: stop < entry < target") {
        CHECK(has(i(bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60)), "bracket.order", Issue::Pass));
        CHECK(has(i(bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.95)), "bracket.stop", Issue::Refusal));
        CHECK(has(i(bracket(rig, Side::Buy, 10, 9.90, 9.85, 9.60)), "bracket.target", Issue::Refusal));
        CHECK(has(i(bracket(rig, Side::Buy, 10, 9.90, 9.50, 9.60)), "bracket.exits.order", Issue::Refusal));
    }
    SECTION("a sell: target < entry < stop") {
        CHECK(has(i(bracket(rig, Side::Sell, 10, 10.20, 9.80, 10.50)), "bracket.order", Issue::Pass));
        CHECK(has(i(bracket(rig, Side::Sell, 10, 10.20, 9.80, 10.10)), "bracket.stop", Issue::Refusal));
        CHECK(has(i(bracket(rig, Side::Sell, 10, 10.20, 10.30, 10.50)), "bracket.target", Issue::Refusal));
    }
    SECTION("an exit's own checks carry its role") {
        CHECK(has(i(bracket(rig, Side::Buy, 10, 9.90, 10.405, 9.60)), "take_profit.price.tick", Issue::Refusal));
        CHECK(has(i(bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.605)), "stop_loss.stop.tick", Issue::Refusal));
        // A sell stop-limit exit's limit can't be above its stop.
        CHECK(has(i(bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60, OrderType::StopLimit, 9.65)), "stop_loss.stoplimit.side", Issue::Refusal));
    }
    SECTION("a stop-limit exit is a warning to acknowledge") {
        const auto d = bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60, OrderType::StopLimit, 9.50);
        CHECK(has(i(d), "bracket.stoplimit", Issue::Warning));
        CHECK_FALSE(rig.svc->confirm_bracket(d, {}));
        CHECK(send_bracket(rig, d, {"bracket.stoplimit"}).sent);
    }
    SECTION("a held exit's stop isn't checked against the market: a buy stop entry above it") {
        // The stop loss at 10.10 is above the bid now, but it waits for an entry at 10.30.
        const auto list = i(bracket(rig, Side::Buy, 10, 10.30, 10.60, 10.10, OrderType::Stop, kNaN, OrderType::Stop));
        CHECK_FALSE(has(list, "stop_loss.stop.side", Issue::Refusal));
        CHECK(has(list, "bracket.order", Issue::Pass));
        CHECK(has(list, "stop.side", Issue::Pass));  // the entry's own stop is checked
    }
    SECTION("a market entry is checked against the side it would trade at") {
        CHECK(has(i(bracket(rig, Side::Buy, 10, kNaN, 10.40, 9.60, OrderType::Stop, kNaN, OrderType::Market)), "bracket.order", Issue::Pass));
        // A target below the ask of 10.05.
        CHECK(has(i(bracket(rig, Side::Buy, 10, kNaN, 10.03, 9.60, OrderType::Stop, kNaN, OrderType::Market)), "bracket.target", Issue::Refusal));
        rig.have_quote = false;
        CHECK(has(i(bracket(rig, Side::Buy, 10, kNaN, 10.40, 9.60, OrderType::Stop, kNaN, OrderType::Market)), "bracket.entry.price", Issue::Refusal));
    }
    SECTION("the limits apply to the entry; the exits add nothing") {
        swa::orders::OrderService::Limits l = rig.svc->limits();
        l.max_shares = 5;
        rig.svc->set_limits(l);
        const auto list = i(bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
        CHECK(has(list, "limit.quantity", Issue::Refusal));
        CHECK_FALSE(has(list, "take_profit.limit.quantity", Issue::Refusal));
        CHECK_FALSE(has(list, "stop_loss.limit.quantity", Issue::Refusal));
    }
}

TEST_CASE("a bracket changed after its confirmation is refused", "[trading][bracket][validate]") {
    TradeRig rig;
    auto c = rig.svc->confirm_bracket(bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60), {});
    REQUIRE(c);
    const int before = rig.broker->dispatched();
    auto moved = *c;
    moved.draft.stop_price = 9.50;
    const auto r = rig.svc->submit_bracket(moved);
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("changed since you confirmed"));
    CHECK(rig.broker->dispatched() == before);
    CHECK(rig.svc->submit_bracket(*c).sent);
}

TEST_CASE("a bracket's exits count once in what can be closed, from the moment they are sent", "[trading][bracket][netting]") {
    TradeRig rig;
    rig.broker->set_position("DEMO1", 100, 9.00);
    REQUIRE(rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == 100; }));
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    // Two sell exits of 10, one OCO pair: 10 held back, not 20, though the entry hasn't filled.
    CHECK(rig.svc->available_to_close("demo", "DEMO001", "DEMO1") == Catch::Approx(90));
    // A sale that doesn't fit says the exits hold part of it.
    auto over = rig.issues(rig.place(TradeRig::stock(), Side::Sell, 95, 10.00));
    CHECK(has(over, "close.over", Issue::Refusal));
    bool says = false;
    for (const auto& i : over) says = says || i.text.contains("bracket exits: 10");
    CHECK(says);
    // One that fits asks first: it and an exit together could take the position through zero.
    const auto fits = rig.issues(rig.place(TradeRig::stock(), Side::Sell, 50, 10.00));
    CHECK(has(fits, "close.covered", Issue::Pass));
    CHECK(has(fits, "bracket.exits", Issue::Warning));
    // A buy isn't on the exits' side.
    CHECK_FALSE(has(rig.issues(rig.place(TradeRig::stock(), Side::Buy, 5, 9.80)), "bracket.exits", Issue::Warning));
}

TEST_CASE("the demo holds the exits until the entry fills, and one exit's fill cancels the other", "[trading][bracket][demo]") {
    TradeRig rig;
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    // The market goes through the stop while the entry waits: the held stop doesn't fill.
    rig.bid = 9.50;
    rig.ask = 9.95;
    rig.broker->tick();
    spin(30);
    CHECK(leg(rig, r, 2).state == OrderState::Working);
    CHECK(leg(rig, r, 2).filled() == 0);
    // The entry fills; the exits work.
    rig.bid = 9.85;
    rig.ask = 9.90;
    rig.broker->tick();
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Filled; }));
    CHECK_FALSE(rig.svc->held(leg(rig, r, 1)));
    CHECK_FALSE(rig.svc->held(leg(rig, r, 2)));
    // The target fills; the stop is cancelled by the broker.
    rig.bid = 10.40;
    rig.ask = 10.45;
    rig.broker->tick();
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 1).state == OrderState::Filled && leg(rig, r, 2).state == OrderState::Cancelled; }));
    CHECK(leg(rig, r, 2).filled() == 0);
}

TEST_CASE("exits whose entry ended unfilled are cancelled by the app; a partly filled entry keeps them", "[trading][bracket][orphan]") {
    demo::DemoBroker::Options o;
    TradeRig rig(o);
    demo::DemoBroker::Faults f;
    f.keep_orphan_exits = true;  // a broker that leaves them working
    rig.broker->set_faults(f);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    const QString entry_id = leg(rig, r, 0).broker_order_id;

    SECTION("cancelled outside the app with nothing filled") {
        rig.broker->cancel_outside(entry_id);
        REQUIRE(rig.spin_until([&] {
            return leg(rig, r, 1).state == OrderState::Cancelled && leg(rig, r, 2).state == OrderState::Cancelled;
        }));
        CHECK(leg(rig, r, 1).message.contains("entry ended unfilled"));
    }
    SECTION("cancelled by the app with nothing filled") {
        REQUIRE(rig.svc->cancel(r.order_refs[0]).sent);
        REQUIRE(rig.spin_until([&] {
            return leg(rig, r, 1).state == OrderState::Cancelled && leg(rig, r, 2).state == OrderState::Cancelled;
        }));
    }
    SECTION("partly filled, then cancelled: the exits stay, for what filled") {
        rig.broker->set_faults({});
        rig.broker->fill(entry_id, 4, 9.90);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).filled() == Catch::Approx(4); }));
        rig.broker->cancel_outside(entry_id);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Cancelled; }));
        spin(50);
        CHECK(leg(rig, r, 1).state == OrderState::Working);
        CHECK(leg(rig, r, 2).state == OrderState::Working);
        CHECK(leg(rig, r, 1).request.quantity == Catch::Approx(4));  // the demo shrinks them to the fill (D4)
    }
    SECTION("ended while the app was closed: the rule runs when the broker reports them") {
        rig.svc.reset();
        rig.journal->flush();
        rig.journal.reset();
        rig.broker->cancel_outside(entry_id);
        rig.make_service();
        rig.svc->reconcile();
        REQUIRE(rig.spin_until([&] {
            return rig.order(r.order_refs[1]).state == OrderState::Cancelled && rig.order(r.order_refs[2]).state == OrderState::Cancelled;
        }));
    }
}

TEST_CASE("a bracket whose exits exceed the position is flagged; the app doesn't resize them", "[trading][bracket][flag]") {
    TradeRig rig;
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    CHECK(rig.svc->bracket_flag(r.bracket_id).isEmpty());  // the entry may still add the 10
    rig.ask = 9.90;
    rig.broker->tick();
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Filled; }));
    REQUIRE(rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == 10; }));
    CHECK(rig.svc->bracket_flag(r.bracket_id).isEmpty());
    // 6 sold outside the bracket.
    rig.broker->set_position("DEMO1", 4, 9.90);
    REQUIRE(rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == 4; }));
    CHECK(rig.svc->bracket_flag(r.bracket_id) == "Position 4, exits for 10");
    CHECK(leg(rig, r, 1).request.quantity == Catch::Approx(10));
}

TEST_CASE("a bracket's leg is amended alone, its prices kept in order and its quantity the bracket's", "[trading][bracket][amend]") {
    TradeRig rig;
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    const QString sl = r.order_refs[2];
    CHECK(rig.send(*rig.svc->amend_draft(sl, 10, kNaN, 9.70)).sent);
    REQUIRE(rig.spin_until([&] { return rig.order(sl).request.stop_price == Catch::Approx(9.70); }));
    // Above the unfilled entry: out of order.
    CHECK(has(rig.issues(*rig.svc->amend_draft(sl, 10, kNaN, 9.95)), "bracket.stop", Issue::Refusal));
    CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_refs[1], 12, 10.40)), "bracket.quantity", Issue::Refusal));
    // The entry is a leg too: moved above the target, refused.
    CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_refs[0], 10, 10.45)), "bracket.target", Issue::Refusal));

    SECTION("once the entry filled, the stop may pass it") {
        rig.ask = 9.90;
        rig.broker->tick();
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Filled; }));
        rig.bid = 10.10;
        rig.ask = 10.15;
        const auto i = rig.issues(*rig.svc->amend_draft(sl, 10, kNaN, 9.95));
        CHECK_FALSE(has(i, "bracket.stop", Issue::Refusal));
        CHECK(has(i, "stop.side", Issue::Pass));  // a working stop is checked against the market again
    }
}

TEST_CASE("a broker that can't modify a bracket's legs refuses an amend of one", "[trading][bracket][amend]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;
    TradeRig rig(o);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_refs[2], 10, kNaN, 9.70)), "bracket.modify", Issue::Refusal));
}

TEST_CASE("the bracket fields are in the journal payload only on a bracket's legs", "[trading][bracket][journal]") {
    TradeRig rig;
    auto single = rig.request(TradeRig::stock(), Side::Buy, 10, 9.90);
    const auto plain = swa::orders::request_to_json(single);
    CHECK_FALSE(plain.contains("bracket_role"));
    CHECK_FALSE(plain.contains("bracket_id"));
    CHECK_FALSE(plain.contains("parent_ref"));
    single.bracket_role = BracketRole::StopLoss;
    single.bracket_id = "b1";
    single.parent_ref = "e1";
    const auto j = swa::orders::request_to_json(single);
    CHECK(j["bracket_role"].toString() == "stop_loss");
    const auto back = swa::orders::request_from_json(j);
    CHECK(back.bracket_role == BracketRole::StopLoss);
    CHECK(back.bracket_id == "b1");
    CHECK(back.parent_ref == "e1");
}
