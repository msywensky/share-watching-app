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

// ---------------------------------------------------------------- review fixes (B2)

TEST_CASE("a bracket opens a position: an entry that would close one is refused, and so is one with no positions", "[trading][bracket][validate]") {
    TradeRig rig;
    rig.broker->set_position("DEMO1", 100, 9.00);
    REQUIRE(rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == 100; }));
    // A sell bracket against the long: its buy exits would open a long once it filled.
    CHECK(has(rig.svc->validate_bracket(bracket(rig, Side::Sell, 50, 10.20, 9.80, 10.50)), "bracket.entry.closes", Issue::Refusal));
    // A buy bracket adds to the long: it opens.
    CHECK_FALSE(has(rig.svc->validate_bracket(bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60)), "bracket.entry.closes", Issue::Refusal));
    rig.broker->publish_positions_incomplete();
    rig.wait_positions_incomplete();
    CHECK(has(rig.svc->validate_bracket(bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60)), "bracket.positions", Issue::Refusal));
}

TEST_CASE("an entry that fills at once needs its stop loss on the right side of the market now", "[trading][bracket][validate]") {
    TradeRig rig;  // bid 10.00, ask 10.05
    // A market entry with the stop between the bid and the ask: it would trigger as the entry fills.
    CHECK(has(rig.svc->validate_bracket(bracket(rig, Side::Buy, 10, kNaN, 10.40, 10.02, OrderType::Stop, kNaN, OrderType::Market)),
              "stop_loss.stop.side", Issue::Refusal));
    // A limit through the market is the same.
    CHECK(has(rig.svc->validate_bracket(bracket(rig, Side::Buy, 10, 10.10, 10.40, 10.02)), "stop_loss.stop.side", Issue::Refusal));
    // A limit that waits isn't: its exits are held until it fills, wherever the market is then.
    CHECK_FALSE(has(rig.svc->validate_bracket(bracket(rig, Side::Buy, 10, 9.95, 10.40, 9.94)), "stop_loss.stop.side", Issue::Refusal));
    CHECK(has(rig.svc->validate_bracket(bracket(rig, Side::Buy, 10, kNaN, 10.40, 9.90, OrderType::Stop, kNaN, OrderType::Market)),
              "bracket.order", Issue::Pass));
}

TEST_CASE("an entry amended so that it fills at once needs its stop loss on the right side of the market now", "[trading][bracket][amend]") {
    TradeRig rig;  // bid 10.00, ask 10.05
    // A limit that waits, its stop just above the bid: allowed, the exits are held until it fills.
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 10.04, 10.40, 10.01));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    // Moved through the ask: it fills now, and the stop would trigger with it (B8; before, only a new bracket was checked).
    CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_refs[0], 10, 10.06)), "stop_loss.stop.side", Issue::Refusal));
    // Moved but still waiting: not checked against the market.
    CHECK_FALSE(has(rig.issues(*rig.svc->amend_draft(r.order_refs[0], 10, 10.03)), "stop_loss.stop.side", Issue::Refusal));
    // The stop moved under the bid first: the entry may then cross.
    REQUIRE(rig.send(*rig.svc->amend_draft(r.order_refs[2], 10, kNaN, 9.95)).sent);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 2).request.stop_price == Catch::Approx(9.95) && !leg(rig, r, 2).pending_amend; }));
    CHECK_FALSE(has(rig.issues(*rig.svc->amend_draft(r.order_refs[0], 10, 10.06)), "stop_loss.stop.side", Issue::Refusal));
}

TEST_CASE("on a live account whether an entry fills at once is judged on a fresh real-time quote", "[trading][bracket][validate]") {
    TradeRig rig;  // bid 10.00, ask 10.05
    // A limit at 10.04, its stop at 10.01: below the ask, it waits; through it, the stop would trigger with the fill.
    auto issues = [&](double entry) { return rig.svc->validate_bracket(bracket(rig, Side::Buy, 10, entry, 10.40, 10.01)); };
    SECTION("paper: the estimate decides, and a stale quote is no check") {
        CHECK_FALSE(has(issues(10.04), "stop_loss.stop.side", Issue::Refusal));
        CHECK(has(issues(10.06), "stop_loss.stop.side", Issue::Refusal));
        rig.quote_age = 600'000;
        CHECK_FALSE(has(issues(10.04), "stop_loss.stop.quote", Issue::Refusal));
    }
    SECTION("live: a stale ask could hide a cross, so it is refused (B8)") {
        rig.set_paper_flag(market::PaperFlag::Live);
        rig.svc->set_live_signed_off(true);
        CHECK_FALSE(has(issues(10.04), "stop_loss.stop.quote", Issue::Refusal));
        CHECK(has(issues(10.06), "stop_loss.stop.side", Issue::Refusal));
        rig.quote_age = 600'000;
        CHECK(has(issues(10.04), "stop_loss.stop.quote", Issue::Refusal));
        rig.have_quote = false;
        CHECK(has(issues(10.04), "stop_loss.stop.quote", Issue::Refusal));
    }
}

TEST_CASE("an exit cancelled alone says what the position, or what the entry may still buy, keeps", "[trading][bracket][cancel]") {
    TradeRig rig;  // a broker that cancels only the one order
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    auto notice = [&](const QString& ref) -> QString {
        const auto list = rig.svc->validate({market::OrderOp::Cancel, {}, ref});
        CHECK_FALSE(swa::orders::blocks(list, {}));  // a cancel is never blocked
        for (const auto& i : list)
            if (i.code == "bracket.exit_alone") {
                CHECK(i.level == Issue::Notice);
                return i.text;
            }
        return {};
    };
    CHECK(notice(r.order_refs[2]) == "The entry may still fill: what it buys would have no stop. Cancel the stop loss anyway?");
    CHECK(notice(r.order_refs[1]) == "The entry may still fill: what it buys would have no target. Cancel the take profit anyway?");
    CHECK(notice(r.order_refs[0]).isEmpty());  // the entry: the bracket goes with it
    // Partly filled: the shares already held lose their stop now.
    rig.broker->fill(leg(rig, r, 0).broker_order_id, 4, 9.90);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).filled() == Catch::Approx(4); }));
    CHECK(notice(r.order_refs[2]) == "The position (4 shares held) and what the entry may still buy would have no stop. Cancel the stop loss anyway?");
    rig.broker->fill(leg(rig, r, 0).broker_order_id, 6, 9.90);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Filled; }));
    CHECK(notice(r.order_refs[2]) == "The position (10 shares held) would keep the take profit but have no stop. Cancel the stop loss?");
    REQUIRE(rig.svc->cancel(r.order_refs[2]).sent);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 2).state == OrderState::Cancelled; }));
    CHECK(notice(r.order_refs[1]) == "The position (10 shares held) would stay open with no exit. Cancel the take profit?");
}

TEST_CASE("where one exit's cancel takes the other (IB) the notice says both go and the entry stays", "[trading][bracket][cancel]") {
    demo::DemoBroker::Options o;
    o.exit_cancel_cancels_other = true;  // IB-like: the exits are one OCA group, the entry isn't in it
    TradeRig rig(o);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    auto notice = [&](const QString& ref) -> QString {
        const auto list = rig.svc->validate({market::OrderOp::Cancel, {}, ref});
        CHECK_FALSE(swa::orders::blocks(list, {}));  // a cancel is never blocked
        for (const auto& i : list) {
            CHECK(i.code != "bracket.cancel_all");  // the entry is never cancelled with an exit here
            if (i.code == "bracket.exit_alone") return i.text;
        }
        return {};
    };
    CHECK(notice(r.order_refs[1]) ==
          "This broker is expected to cancel the stop loss with the take profit, but not the entry, which may still fill: what it "
          "buys would have no exit. Cancel both exits anyway?");
    rig.broker->fill(leg(rig, r, 0).broker_order_id, 4, 9.90);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).filled() == Catch::Approx(4); }));
    CHECK(notice(r.order_refs[2]) ==
          "This broker is expected to cancel the take profit with the stop loss, but not the entry, which may still fill: the "
          "position (4 shares held) and what the entry may still buy would have no exit. Cancel both exits anyway?");
    rig.broker->fill(leg(rig, r, 0).broker_order_id, 6, 9.90);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Filled; }));
    CHECK(notice(r.order_refs[1]) ==
          "This broker cancels the stop loss with the take profit: the position (10 shares held) would stay open with no exit. "
          "Cancel both exits?");
    // And it does: one cancel, both exits gone, the position kept.
    REQUIRE(rig.svc->cancel(r.order_refs[1]).sent);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 1).state == OrderState::Cancelled && leg(rig, r, 2).state == OrderState::Cancelled; }));
    CHECK(leg(rig, r, 0).state == OrderState::Filled);
}

TEST_CASE("a bracket's leg can't be placed alone", "[trading][bracket][validate]") {
    TradeRig rig;
    auto d = rig.place(TradeRig::stock(), Side::Sell, 10, 10.40);
    d.request.bracket_role = BracketRole::TakeProfit;
    CHECK(has(rig.issues(d), "bracket.single", Issue::Refusal));
    d.request.bracket_role = BracketRole::None;
    d.request.parent_ref = "someone";
    CHECK(has(rig.issues(d), "bracket.single", Issue::Refusal));
}

TEST_CASE("a broker that takes only part of a bracket: the app cancels what it took", "[trading][bracket][dispatch]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.bracket_refuse_leg = 2;  // the stop loss refused, the entry and the target written
    rig.broker->set_faults(f);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("only part of the bracket"));
    REQUIRE(rig.spin_until([&] {
        return leg(rig, r, 0).state == OrderState::Cancelled && leg(rig, r, 1).state == OrderState::Cancelled;
    }));
    CHECK(leg(rig, r, 2).state == OrderState::Rejected);
    CHECK(leg(rig, r, 0).message.contains("rejected"));
}

TEST_CASE("a leg the broker gave no answer for is Unknown, not Rejected", "[trading][bracket][dispatch]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.bracket_short_results = true;
    f.drop_acks = true;
    rig.broker->set_faults(f);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    CHECK_FALSE(r.sent);
    spin(30);
    CHECK(leg(rig, r, 2).state == OrderState::Unknown);
    CHECK(leg(rig, r, 2).maybe_sent);
}

TEST_CASE("exits of a rejected entry are cancelled; a rejection only an error report said waits for the broker", "[trading][bracket][orphan]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.keep_orphan_exits = true;
    rig.broker->set_faults(f);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    SECTION("an error report") {
        auto u = update_for(rig, r.order_refs[0], OrderState::Rejected, "error");
        u.message = "rejected (test)";
        publish(rig, u);
        // An error report isn't the broker's word that the entry ended (on an acknowledged order it doesn't end it at all;
        // before the acknowledgement it is a Rejected the broker's evidence may override, final_from_error): the exits stay.
        spin(50);
        CHECK_FALSE((leg(rig, r, 0).state == OrderState::Rejected && !leg(rig, r, 0).final_from_error));
        CHECK(leg(rig, r, 1).state == OrderState::Working);
        CHECK(leg(rig, r, 2).state == OrderState::Working);
    }
    SECTION("the broker's own status") {
        publish(rig, update_for(rig, r.order_refs[0], OrderState::Rejected));
        REQUIRE(rig.spin_until([&] {
            return leg(rig, r, 1).state == OrderState::Cancelled && leg(rig, r, 2).state == OrderState::Cancelled;
        }));
    }
}

TEST_CASE("a cancel of orphan exits that fails is made again at the next reconcile", "[trading][bracket][orphan]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.keep_orphan_exits = true;
    rig.broker->set_faults(f);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    rig.broker->set_blocked("link down (test)");  // cancels are refused
    rig.broker->cancel_outside(leg(rig, r, 0).broker_order_id);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Cancelled; }));
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 1).message.contains("tries again"); }));
    CHECK(leg(rig, r, 1).state == OrderState::Working);

    SECTION("after a reconnect") {
        rig.broker->set_blocked({});
        rig.svc->reconcile();
    }
    SECTION("after a restart: the journal already says the entry ended, and the broker's report is an echo") {
        rig.broker->set_blocked({});
        rig.restart();
    }
    REQUIRE(rig.spin_until([&] {
        return rig.order(r.order_refs[1]).state == OrderState::Cancelled && rig.order(r.order_refs[2]).state == OrderState::Cancelled;
    }));
}

TEST_CASE("the reduced-position flag counts every bracket on the symbol", "[trading][bracket][flag]") {
    TradeRig rig;
    const auto a = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    const auto b = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.89, 10.41, 9.59), {"duplicate"});
    REQUIRE(a.sent);
    REQUIRE(b.sent);
    rig.ask = 9.85;
    rig.broker->tick();
    REQUIRE(rig.spin_until([&] { return leg(rig, a, 0).state == OrderState::Filled && leg(rig, b, 0).state == OrderState::Filled; }));
    REQUIRE(rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == 20; }));
    CHECK(rig.svc->bracket_flag(a.bracket_id).isEmpty());
    rig.broker->set_position("DEMO1", 10, 9.90);
    REQUIRE(rig.spin_until([&] { return rig.svc->position("demo", "DEMO001", "DEMO1") == 10; }));
    // Each bracket's exits fit the 10 alone; together they are 20.
    CHECK(rig.svc->bracket_flag(a.bracket_id) == "Position 10, exits for 20");
    CHECK(rig.svc->bracket_flag(b.bracket_id) == "Position 10, exits for 20");
}

TEST_CASE("a leg amend waits for a sibling's unconfirmed amend; a partly filled entry stays inside its exits", "[trading][bracket][amend]") {
    TradeRig rig;
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    SECTION("a sibling's amend not confirmed yet") {
        demo::DemoBroker::Faults f;
        f.drop_acks = true;
        rig.broker->set_faults(f);
        REQUIRE(rig.send(*rig.svc->amend_draft(r.order_refs[1], 10, 10.30)).sent);
        REQUIRE(rig.spin_until([&] { return rig.order(r.order_refs[1]).pending_amend.has_value(); }));
        CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_refs[2], 10, kNaN, 9.70)), "bracket.amend.pending", Issue::Refusal));
    }
    SECTION("the entry partly filled: its own amend keeps the rule") {
        rig.broker->fill(leg(rig, r, 0).broker_order_id, 4, 9.90);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).filled() == Catch::Approx(4); }));
        CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_refs[0], 10, 10.45)), "bracket.target", Issue::Refusal));
        // The exits' own amend: only their order (the stop may pass the entry).
        CHECK_FALSE(has(rig.issues(*rig.svc->amend_draft(r.order_refs[2], 10, kNaN, 9.95)), "bracket.stop", Issue::Refusal));
    }
}

TEST_CASE("a filled bracket's exit isn't sent again at its full size when the other has just filled in part", "[trading][bracket][amend]") {
    const int filled_exit = GENERATE(1, 2), other_exit = 3 - filled_exit;
    TradeRig rig;
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    const auto move = [&](int k, double qty) { return *rig.svc->amend_draft(r.order_refs[k], qty, k == 1 ? 10.50 : kNaN, k == 2 ? 9.70 : kNaN); };
    // The fill of an exit, and not the broker's report that it lowered the other one.
    const auto fill_exit = [&](const QString& id, double qty, double total) {
        auto x = exec_for(id, leg(rig, r, filled_exit).broker_order_id, {}, qty);
        x.side = Side::Sell;
        x.order_ref = r.order_refs[filled_exit];
        rig.hub.publish(market::ExecutionsTopic{"demo"}, x);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, filled_exit).filled() == Catch::Approx(total); }));
    };
    const auto lower = [&](double qty) {
        auto u = update_for(rig, r.order_refs[other_exit], OrderState::Working, "open_order");
        market::OrderDetails d = details_of(qty, other_exit == 1 ? 10.40 : kNaN);
        d.side = Side::Sell;
        d.type = other_exit == 1 ? OrderType::Limit : OrderType::Stop;
        if (other_exit == 2) d.stop_price = 9.60;
        u.details = d;
        publish(rig, u);
        REQUIRE(leg(rig, r, other_exit).request.quantity == Catch::Approx(qty));
    };

    SECTION("the entry filled") {
        rig.broker->fill(leg(rig, r, 0).broker_order_id, 10, 9.90);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Filled; }));
        CHECK_FALSE(has(rig.issues(move(other_exit, 10)), "close.over", Issue::Refusal));
        const auto confirmed = rig.svc->confirm(move(other_exit, 10), {});
        REQUIRE(confirmed);
        fill_exit("part-1", 4, 4);
        REQUIRE(leg(rig, r, other_exit).request.quantity == Catch::Approx(10));
        const int before = rig.broker->dispatched();
        CHECK(has(rig.issues(move(other_exit, 10)), "close.over", Issue::Refusal));
        CHECK_FALSE(rig.send(move(other_exit, 10)).sent);
        CHECK_FALSE(rig.svc->submit(*confirmed).sent);  // filled between the confirmation and the send
        CHECK(rig.broker->dispatched() == before);
        // The one that filled has 6 of its own 10 left, which is what is left to close. Either can be cancelled.
        CHECK_FALSE(has(rig.issues(move(filled_exit, 10)), "close.over", Issue::Refusal));
        CHECK(rig.svc->cancel(r.order_refs[other_exit]).sent);
    }
    SECTION("the broker's lower size makes it changeable again") {
        rig.broker->fill(leg(rig, r, 0).broker_order_id, 10, 9.90);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Filled; }));
        fill_exit("part-1", 4, 4);
        lower(6);
        CHECK_FALSE(has(rig.issues(move(other_exit, 6)), "close.over", Issue::Refusal));
        CHECK(rig.send(move(other_exit, 6)).sent);
    }
    SECTION("a second fill counts too") {
        rig.broker->fill(leg(rig, r, 0).broker_order_id, 10, 9.90);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Filled; }));
        fill_exit("part-1", 4, 4);
        lower(6);
        fill_exit("part-2", 1, 5);
        CHECK(has(rig.issues(move(other_exit, 6)), "close.over", Issue::Refusal));
    }
    SECTION("the entry may still buy the rest: what it can still buy counts") {
        rig.broker->fill(leg(rig, r, 0).broker_order_id, 6, 9.90);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).filled() == Catch::Approx(6); }));
        CHECK_FALSE(has(rig.issues(move(other_exit, 10)), "close.over", Issue::Refusal));  // no exit filled: as before
        fill_exit("part-1", 4, 4);
        CHECK(has(rig.issues(move(other_exit, 10)), "close.over", Issue::Refusal));
        lower(6);  // 6 bought and 4 to come, less the 4 sold
        CHECK_FALSE(has(rig.issues(move(other_exit, 6)), "close.over", Issue::Refusal));
    }
    SECTION("the entry ended part filled: only what it bought counts") {
        rig.broker->fill(leg(rig, r, 0).broker_order_id, 6, 9.90);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).filled() == Catch::Approx(6); }));
        rig.broker->cancel_outside(leg(rig, r, 0).broker_order_id);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).state == OrderState::Cancelled && leg(rig, r, other_exit).request.quantity == Catch::Approx(6); }));
        CHECK_FALSE(has(rig.issues(move(other_exit, 6)), "close.over", Issue::Refusal));
        fill_exit("part-1", 4, 4);
        CHECK(has(rig.issues(move(other_exit, 6)), "close.over", Issue::Refusal));
        lower(2);
        CHECK_FALSE(has(rig.issues(move(other_exit, 2)), "close.over", Issue::Refusal));
    }
}

// ---------------------------------------------------------------- B3: a bracket whose writes stopped part way

TEST_CASE("an entry whose stop loss never reached the broker is cancelled after a complete reconcile", "[trading][bracket][crash][absent]") {
    // IB writes the three in turn, and only the last transmits. The app stopping between the writes leaves the legs TWS
    // got (untransmitted) and a stop loss the broker never saw: after a restart, a reconcile finds the entry and not the
    // stop loss, and the app cancels the entry and the take profit rather than leave them for a later transmit.
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.bracket_refuse_leg = 2;  // the broker gets the entry and the target, never the stop
    f.drop_acks = true;
    f.keep_orphan_exits = true;
    rig.broker->set_faults(f);
    rig.svc->set_crash_hook([](swa::orders::OrderService::CrashPoint p) { return p == swa::orders::OrderService::CrashPoint::AfterTransmit; });
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    rig.svc->set_crash_hook({});
    rig.broker->set_faults({});
    SECTION("the stop loss is absent: the rest is cancelled") {
        rig.restart();
        REQUIRE(rig.spin_until([&] {
            return rig.order(r.order_refs[0]).state == OrderState::Cancelled && rig.order(r.order_refs[1]).state == OrderState::Cancelled;
        }));
        CHECK(rig.order(r.order_refs[0]).message.contains("never reached the broker"));
        CHECK(rig.order(r.order_refs[2]).state == OrderState::Unknown);  // the owner's to resolve: the broker never named it
    }
    SECTION("a reconcile that didn't finish proves nothing") {
        demo::DemoBroker::Faults g;
        g.reconcile_incomplete = true;
        rig.broker->set_faults(g);
        rig.restart();
        REQUIRE(rig.spin_until([&] { return rig.svc->last_reconcile("demo") > 0; }));
        spin(100);
        CHECK(rig.order(r.order_refs[0]).state != OrderState::Cancelled);
        CHECK(rig.order(r.order_refs[1]).state != OrderState::Cancelled);
    }
}

TEST_CASE("a stop loss answered sent that the broker never got is absent too, once a complete reconcile after it misses it", "[trading][bracket][absent]") {
    // The realistic IB case: the socket took the entry and the target and lost the stop. All three were answered sent
    // with ids; the stop is never reported and goes Unknown at the acknowledgement timeout.
    TradeRig rig;
    rig.svc->set_ack_timeout_ms(50);
    demo::DemoBroker::Faults f;
    f.bracket_lose_leg = 2;
    f.keep_orphan_exits = true;
    rig.broker->set_faults(f);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 2).state == OrderState::Unknown; }));
    CHECK(leg(rig, r, 0).state == OrderState::Working);
    SECTION("an amend of any leg is refused meanwhile: on IB it would transmit the entry") {
        CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_refs[0], 10, 9.85)), "bracket.incomplete", Issue::Refusal));
        CHECK(has(rig.issues(*rig.svc->amend_draft(r.order_refs[1], 10, 10.30)), "bracket.incomplete", Issue::Refusal));
    }
    SECTION("the next complete reconcile doesn't find it: the rest is cancelled") {
        rig.svc->reconcile();
        REQUIRE(rig.spin_until([&] {
            return leg(rig, r, 0).state == OrderState::Cancelled && leg(rig, r, 1).state == OrderState::Cancelled;
        }));
        CHECK(leg(rig, r, 0).message.contains("never reached the broker"));
    }
}

TEST_CASE("an option bracket says what its exits are on, and the broker must hold that kind", "[trading][bracket][validate]") {
    TradeRig rig;
    auto d = bracket(rig, Side::Buy, 1, 0.90, 1.40, 0.60);
    d.entry.instrument = TradeRig::option();
    // Nothing said (decision 0020): never taken as either kind.
    CHECK(has(rig.svc->validate_bracket(d), "bracket.option.exits", Issue::Refusal));
    // Waiting for the underlying: this demo broker doesn't hold conditions, and none are set.
    d.exit_basis = market::ExitBasis::Underlying;
    CHECK(has(rig.svc->validate_bracket(d), "bracket.options", Issue::Refusal));
    CHECK(has(rig.svc->validate_bracket(d), "bracket.option.exits", Issue::Refusal));
    // A stock's exits can't say they are on an option's price.
    auto s = bracket(rig, Side::Buy, 1, 0.90, 1.40, 0.60);
    s.exit_basis = market::ExitBasis::Premium;
    CHECK(has(rig.svc->validate_bracket(s), "bracket.option.exits", Issue::Refusal));
}

// ---------------------------------------------------------------- B4: an exit named only by its entry and role

TEST_CASE("an exit the broker names only by its entry and role is matched to the bracket's leg", "[trading][bracket][match]") {
    // Alpaca names a bracket's legs itself; an app that stopped before the reply learns them only from their entry and
    // role (group_role). The update carries no ref of the app's.
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.bracket_short_results = true;  // the stop loss's id never came back
    f.drop_acks = true;
    rig.broker->set_faults(f);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(leg(rig, r, 0).broker_order_id.size() > 0);
    REQUIRE(leg(rig, r, 2).broker_order_id.isEmpty());
    const int before = int(rig.svc->orders().size());
    market::OrderUpdate u;
    u.handle = {"demo", {}, "x-9"};
    u.perm_ref = "x-9";
    u.state = OrderState::Working;
    u.broker_status = "held";
    u.account = "DEMO001";
    u.app_owned = true;
    u.source = "order_status";
    market::OrderDetails d;
    d.symbol = "DEMO1";
    d.side = Side::Sell;
    d.quantity = 10;
    d.type = OrderType::Stop;
    d.stop_price = 9.60;
    d.bracket_role = market::BracketRole::StopLoss;
    d.parent_broker_id = leg(rig, r, 0).broker_order_id;
    u.details = d;
    SECTION("its entry and role match: the leg takes it") {
        publish(rig, u);
        REQUIRE(rig.spin_until([&] { return leg(rig, r, 2).broker_order_id == "x-9"; }));
        CHECK(leg(rig, r, 2).state == OrderState::Working);
        CHECK(int(rig.svc->orders().size()) == before);  // not an outside order
    }
    SECTION("another entry: not this bracket's, so not taken") {
        u.details->parent_broker_id = "someone-else";
        publish(rig, u);
        spin(50);
        CHECK(leg(rig, r, 2).broker_order_id.isEmpty());
    }
}

TEST_CASE("a broker that cancels a whole bracket with one order says so before the cancel, and never blocks it", "[trading][bracket][cancel]") {
    demo::DemoBroker::Options o;
    o.replace_mode = true;  // Alpaca-like: cancel_cancels_bracket
    TradeRig rig(o);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(r.sent);
    REQUIRE(rig.spin_until([&] { return all_working(rig, r); }));
    auto notice = [&](const QString& ref) -> QString {
        for (const auto& i : rig.svc->validate({market::OrderOp::Cancel, {}, ref}))
            if (i.code == "bracket.cancel_all") {
                CHECK(i.level == Issue::Notice);  // a cancel takes no acknowledgement: never blocked
                return i.text;
            }
        return {};
    };
    CHECK(notice(r.order_refs[1]).contains("the entry and the other exit"));
    rig.broker->fill(leg(rig, r, 0).broker_order_id, 10, 9.90);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 0).filled() > 0; }));
    CHECK(notice(r.order_refs[1]).contains("left with no exit"));
    CHECK(swa::orders::blocks(rig.svc->validate({market::OrderOp::Cancel, {}, r.order_refs[1]}), {}) == false);
    // A broker that cancels only the one order says nothing.
    TradeRig plain;
    const auto p = send_bracket(plain, bracket(plain, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(plain.spin_until([&] { return all_working(plain, p); }));
    for (const auto& i : plain.svc->validate({market::OrderOp::Cancel, {}, p.order_refs[1]})) CHECK(i.code != "bracket.cancel_all");
}

TEST_CASE("an outside row a bracket leg made before it was named never takes the app's exit's updates", "[trading][bracket][match]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.bracket_short_results = true;
    f.drop_acks = true;
    rig.broker->set_faults(f);
    const auto r = send_bracket(rig, bracket(rig, Side::Buy, 10, 9.90, 10.40, 9.60));
    REQUIRE(leg(rig, r, 2).broker_order_id.isEmpty());
    // The leg first went out as an outside order.
    market::OrderUpdate u;
    u.handle = {"demo", {}, "x-9"};
    u.perm_ref = "x-9";
    u.state = OrderState::Working;
    u.broker_status = "held";
    u.account = "DEMO001";
    u.source = "order_status";
    market::OrderDetails d{"DEMO1", Side::Sell, 10, OrderType::Stop, kNaN, market::Tif::Day};
    d.stop_price = 9.60;
    d.bracket_role = market::BracketRole::StopLoss;
    u.details = d;
    publish(rig, u);
    REQUIRE(rig.svc->order("ext:demo:x-9"));
    // Then as the app's, by its entry and role: the app's exit takes it, and every later update.
    u.app_owned = true;
    u.details->parent_broker_id = leg(rig, r, 0).broker_order_id;
    publish(rig, u);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 2).broker_order_id == "x-9"; }));
    u.details.reset();
    u.state = OrderState::Cancelled;
    publish(rig, u);
    REQUIRE(rig.spin_until([&] { return leg(rig, r, 2).state == OrderState::Cancelled; }));
}

TEST_CASE("a broker that can't hold conditions gets no order with a trigger (B9)", "[trading][trigger]") {
    TradeRig rig;  // the demo broker: no conditional exits
    REQUIRE_FALSE(rig.broker->capabilities().conditional_exits);
    swa::orders::Draft d;
    d.request = rig.request(TradeRig::stock(), Side::Sell, 10, 10.40);
    market::PriceTrigger t;
    t.contract_ref = "demo:DEMO2";
    t.price = 12;
    d.request.trigger = t;
    CHECK(has(rig.svc->validate(d), "trigger.broker", Issue::Refusal));
    CHECK_FALSE(rig.svc->confirm(d, {}));
    // A confirmation made some other way is refused at the submit, and the router would refuse it too (conformance).
    const int before = rig.broker->dispatched();
    swa::orders::Confirmation forged;
    forged.draft = d;
    forged.hash = swa::orders::payload_hash(d.kind, d.request, {});
    forged.generation = rig.broker->connection_generation();
    forged.account = d.request.account;
    forged.paper = market::PaperFlag::Paper;
    forged.expires_at = QDateTime::currentMSecsSinceEpoch() + 30000;
    CHECK_FALSE(rig.svc->submit(forged).sent);
    CHECK(rig.broker->dispatched() == before);
}
