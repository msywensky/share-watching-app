// SPDX-License-Identifier: Apache-2.0
// SWA tests: the broker conformance suite (docs/ib-alpaca-trading-plan.md, "Adding a broker later" and Phase 8
// item 8). What every IOrderRouter must do for OrderService to work with it unchanged, checked through the neutral
// types only: resolve, place, amend (keeping the id or replacing, as its capabilities say), cancel, fills as
// executions (corrections naming what they correct), refusal of an op confirmed on an earlier connection, and
// reconcile; and for a router that takes options, a single-leg option order placed to open, amended and cancelled
// (Alpaca plan A4, item 9). A new broker adds a BrokerTarget over its own fake and calls broker_conformance() from a
// TEST_CASE.
#pragma once

#include <array>

#include <QObject>
#include <QUuid>

#include <functional>
#include <optional>
#include <vector>

#include "catch_amalgamated.hpp"
#include "hub/hub.hpp"
#include "market/broker.hpp"
#include "test_support.hpp"

namespace swa_test {

struct BrokerTarget {
    swa::hub::DataHub* hub{nullptr};
    swa::market::IOrderRouter* router{nullptr};
    QString account;
    swa::Instrument stock;    // a stock the router resolves
    double working_price{0};  // a limit buy price on the ladder that works without filling
    // An option the router resolves, and a limit buy price for it that works without filling. Required when the router's
    // capabilities take options.
    swa::Instrument option;
    double option_working_price{0};
    // A buy stop price on the ladder far enough above the market that it works without triggering (B1). Required when the
    // router's capabilities take stop orders.
    double stop_working_price{0};
    // Makes the broker report a fill of `qty` at `price` for an order it acknowledged.
    std::function<void(const QString& broker_order_id, const QString& order_ref, double qty, double price)> fill;
    // Makes the broker correct an execution it reported; empty when the broker never corrects executions.
    std::function<void(const QString& exec_id, double qty)> correct;
};

namespace conformance {

inline bool wait(const std::function<bool()>& cond, int ms = 4000) {
    for (int waited = 0; waited < ms && !cond(); waited += 10) spin(10);
    return cond();
}

// Everything the router's broker publishes about orders and executions.
struct Recorder {
    QObject ctx;
    std::vector<swa::market::OrderUpdate> updates;
    std::vector<swa::market::Execution> execs;
    swa::hub::Subscription a, b;
    Recorder(swa::hub::DataHub& hub, const QString& broker) {
        a = hub.subscribe(swa::market::OrdersTopic{broker}, &ctx, [this](const swa::market::OrderUpdate& u) { updates.push_back(u); },
                          swa::hub::Throttle::ordered());
        b = hub.subscribe(swa::market::ExecutionsTopic{broker}, &ctx, [this](const swa::market::Execution& x) { execs.push_back(x); },
                          swa::hub::Throttle::ordered());
    }
    // The broker's id for an order, from the first update that names it (for a broker that names the order in its reply).
    QString broker_id_of(const QString& ref) const {
        for (const auto& u : updates)
            if (u.handle.order_ref == ref && !u.handle.broker_order_id.isEmpty()) return u.handle.broker_order_id;
        return {};
    }
    std::optional<swa::market::OrderState> state(const QString& ref) const {
        for (auto it = updates.rbegin(); it != updates.rend(); ++it)
            if (it->handle.order_ref == ref && !it->warning_only && it->state != swa::market::OrderState::Unknown) return it->state;
        return std::nullopt;
    }
    const swa::market::Execution* exec_for(const QString& ref, const QString& id) const {
        for (const auto& x : execs)
            if ((!ref.isEmpty() && x.order_ref == ref) || (!id.isEmpty() && x.broker_order_id == id)) return &x;
        return nullptr;
    }
};

inline swa::market::BrokerContract resolve(BrokerTarget& t, const swa::Instrument& in) {
    std::optional<swa::market::BrokerContract> got;
    t.router->resolve(in, [&](swa::market::BrokerContract bc) { got = bc; });
    REQUIRE(wait([&] { return got.has_value(); }));
    return *got;
}
inline swa::market::BrokerContract resolve(BrokerTarget& t) { return resolve(t, t.stock); }

inline swa::market::OrderOp place_op(BrokerTarget& t, const swa::market::BrokerContract& bc, double qty, double price) {
    swa::market::OrderOp op;
    op.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    op.kind = swa::market::OrderOp::Place;
    auto& r = op.request;
    r.broker = t.router->broker_id();
    r.account = t.account;
    r.instrument = t.stock;
    r.contract = bc;
    r.side = swa::market::Side::Buy;
    r.quantity = qty;
    r.type = swa::market::OrderType::Limit;
    r.limit_price = price;
    r.tif = swa::market::Tif::Day;
    r.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    op.account = t.account;
    op.connection_generation = t.router->connection_generation();
    return op;
}

inline swa::market::DispatchResult dispatch(BrokerTarget& t, const swa::market::OrderOp& op) {
    std::optional<swa::market::DispatchResult> r;
    int calls = 0;
    t.router->dispatch(op, [&](swa::market::DispatchResult d) {
        r = d;
        ++calls;
    });
    REQUIRE(wait([&] { return r.has_value(); }));
    spin(20);
    CHECK(calls == 1);  // `done` runs once
    return *r;
}

// A bracket (B2) of one share: a buy limit entry at `entry`, a sell limit take profit at `target`, a sell stop at `stop`.
inline std::array<swa::market::OrderOp, 3> bracket_ops(BrokerTarget& t, const swa::market::BrokerContract& bc, double entry,
                                                        double target, double stop) {
    using namespace swa::market;
    std::array<OrderOp, 3> ops{place_op(t, bc, 1, entry), place_op(t, bc, 1, target), place_op(t, bc, 1, stop)};
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    ops[0].request.bracket_role = BracketRole::Entry;
    ops[1].request.bracket_role = BracketRole::TakeProfit;
    ops[2].request.bracket_role = BracketRole::StopLoss;
    for (int k = 1; k < 3; ++k) {
        ops[k].request.side = Side::Sell;
        ops[k].request.parent_ref = ops[0].request.order_ref;
        ops[k].request.effect = PositionEffect::Close;
    }
    ops[2].request.type = OrderType::Stop;
    ops[2].request.limit_price = kNaN;
    ops[2].request.stop_price = stop;
    for (auto& op : ops) op.request.bracket_id = id;
    return ops;
}

inline QVector<swa::market::DispatchResult> dispatch_bracket(BrokerTarget& t, const std::array<swa::market::OrderOp, 3>& ops) {
    std::optional<QVector<swa::market::DispatchResult>> r;
    int calls = 0;
    t.router->dispatch_bracket(ops[0], ops[1], ops[2], [&](QVector<swa::market::DispatchResult> d) {
        r = d;
        ++calls;
    });
    REQUIRE(wait([&] { return r.has_value(); }));
    spin(20);
    CHECK(calls == 1);  // `done` runs once, with the three results
    REQUIRE(r->size() == 3);
    return *r;
}

// Exits for a position already held (0024), one share: a sell limit take profit at `target`, a sell stop at `stop`.
inline std::array<swa::market::OrderOp, 2> exits_ops(BrokerTarget& t, const swa::market::BrokerContract& bc, double target, double stop) {
    const auto b = bracket_ops(t, bc, target, target, stop);
    std::array<swa::market::OrderOp, 2> ops{b[1], b[2]};
    for (auto& op : ops) {
        op.request.parent_ref.clear();
        op.request.exits_only = true;
    }
    return ops;
}

inline QVector<swa::market::DispatchResult> dispatch_exits(BrokerTarget& t, const std::array<swa::market::OrderOp, 2>& ops) {
    std::optional<QVector<swa::market::DispatchResult>> r;
    int calls = 0;
    t.router->dispatch_exits(ops[0], ops[1], [&](QVector<swa::market::DispatchResult> d) {
        r = d;
        ++calls;
    });
    REQUIRE(wait([&] { return r.has_value(); }));
    spin(20);
    CHECK(calls == 1);  // `done` runs once, with both results
    REQUIRE(r->size() == 2);
    CHECK_FALSE(((*r)[0].sent && !(*r)[1].sent));  // the take profit is never sent when the stop loss isn't
    return *r;
}

inline bool exec_for_ref(const Recorder& rec, const QString& ref) {
    for (const auto& x : rec.execs)
        if (x.order_ref == ref) return true;
    return false;
}

inline bool working(std::optional<swa::market::OrderState> s) {
    return s == swa::market::OrderState::Working || s == swa::market::OrderState::Submitting;
}

}  // namespace conformance

inline void broker_conformance(BrokerTarget& t) {
    using namespace swa::market;
    namespace cf = conformance;
    REQUIRE(t.router);
    cf::Recorder rec(*t.hub, t.router->broker_id());
    const auto caps = t.router->capabilities();
    REQUIRE(t.router->trading_blocked().isEmpty());

    SECTION("capabilities offer limit DAY orders") {
        CHECK(caps.order_types.contains(OrderType::Limit));
        CHECK(caps.tifs.contains(Tif::Day));
        CHECK_FALSE(caps.multi_leg);
    }
    SECTION("resolve gives an exact, tradable contract with a tick ladder") {
        const auto bc = cf::resolve(t);
        CHECK(bc.tradable);
        CHECK(bc.standard);
        CHECK_FALSE(bc.ref.isEmpty());
        CHECK_FALSE(bc.ladder.tiers.isEmpty());
        CHECK(bc.ladder.on_ladder(t.working_price));
    }
    SECTION("an op confirmed on an earlier connection is refused untransmitted") {
        auto op = cf::place_op(t, cf::resolve(t), 1, t.working_price);
        op.connection_generation += 1000;
        const auto r = cf::dispatch(t, op);
        CHECK_FALSE(r.sent);
        spin(50);
        CHECK_FALSE(rec.state(op.request.order_ref).has_value());
    }

    if (caps.options) {
        SECTION("an option order opens, is amended and is cancelled") {
            REQUIRE_FALSE(t.option.code.isEmpty());
            const auto obc = cf::resolve(t, t.option);
            CHECK(obc.tradable);
            CHECK(obc.standard);
            CHECK(obc.multiplier == Catch::Approx(100));
            REQUIRE(obc.ladder.on_ladder(t.option_working_price));
            auto oop = cf::place_op(t, obc, 1, t.option_working_price);
            oop.request.instrument = t.option;
            oop.request.effect = PositionEffect::Open;  // as OrderService decides it at the confirmation
            const QString oref = oop.request.order_ref;
            auto sent = cf::dispatch(t, oop);
            REQUIRE(sent.sent);
            if (sent.broker_order_id.isEmpty()) {
                REQUIRE(cf::wait([&] { return !rec.broker_id_of(oref).isEmpty(); }));
                sent.broker_order_id = rec.broker_id_of(oref);
            }
            REQUIRE(cf::wait([&] { return rec.state(oref) == OrderState::Working; }));
            OrderOp amend = oop;
            amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            amend.kind = OrderOp::Amend;
            amend.broker_order_id = sent.broker_order_id;
            amend.request.limit_price = obc.ladder.step(t.option_working_price, 1);
            QString live_ref = oref;
            if (!caps.modify_keeps_id) {
                amend.replaces_ref = oref;
                amend.request.order_ref = live_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
            }
            const auto amended = cf::dispatch(t, amend);
            REQUIRE(amended.sent);
            REQUIRE(cf::wait([&] { return cf::working(rec.state(live_ref)); }));
            QString live_id = caps.modify_keeps_id ? sent.broker_order_id : amended.broker_order_id;
            if (live_id.isEmpty()) {
                REQUIRE(cf::wait([&] { return !rec.broker_id_of(live_ref).isEmpty(); }));
                live_id = rec.broker_id_of(live_ref);
            }
            OrderOp cancel = amend;
            cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            cancel.kind = OrderOp::Cancel;
            cancel.broker_order_id = live_id;
            cancel.request.order_ref = live_ref;
            cancel.replaces_ref.clear();
            REQUIRE(cf::dispatch(t, cancel).sent);
            REQUIRE(cf::wait([&] { return rec.state(live_ref) == OrderState::Cancelled; }));
        }
    }

    if (caps.order_types.contains(OrderType::Stop)) {
        // A stop and a stop-limit are placed, the stop is amended, and both are cancelled (docs/bracket-orders-plan.md, B1).
        SECTION("stop and stop-limit orders are placed, amended and cancelled") {
            REQUIRE(caps.order_types.contains(OrderType::StopLimit));
            REQUIRE(t.stop_working_price > 0);
            const auto sbc = cf::resolve(t);
            REQUIRE(sbc.ladder.on_ladder(t.stop_working_price));
            for (auto type : {OrderType::Stop, OrderType::StopLimit}) {
                auto sop = cf::place_op(t, sbc, 1, type == OrderType::StopLimit ? sbc.ladder.step(t.stop_working_price, 2) : kNaN);
                sop.request.type = type;
                sop.request.stop_price = t.stop_working_price;
                const QString sref = sop.request.order_ref;
                auto sent = cf::dispatch(t, sop);
                REQUIRE(sent.sent);
                if (sent.broker_order_id.isEmpty()) {
                    REQUIRE(cf::wait([&] { return !rec.broker_id_of(sref).isEmpty(); }));
                    sent.broker_order_id = rec.broker_id_of(sref);
                }
                REQUIRE(cf::wait([&] { return rec.state(sref) == OrderState::Working; }));
                OrderOp amend = sop;
                amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                amend.kind = OrderOp::Amend;
                amend.broker_order_id = sent.broker_order_id;
                amend.request.stop_price = sbc.ladder.step(t.stop_working_price, 1);
                if (type == OrderType::StopLimit) amend.request.limit_price = sbc.ladder.step(t.stop_working_price, 3);
                QString live_ref = sref;
                if (!caps.modify_keeps_id) {
                    amend.replaces_ref = sref;
                    amend.request.order_ref = live_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
                }
                const auto amended = cf::dispatch(t, amend);
                REQUIRE(amended.sent);
                REQUIRE(cf::wait([&] { return cf::working(rec.state(live_ref)); }));
                QString live_id = caps.modify_keeps_id ? sent.broker_order_id : amended.broker_order_id;
                if (live_id.isEmpty()) {
                    REQUIRE(cf::wait([&] { return !rec.broker_id_of(live_ref).isEmpty(); }));
                    live_id = rec.broker_id_of(live_ref);
                }
                OrderOp cancel = amend;
                cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                cancel.kind = OrderOp::Cancel;
                cancel.broker_order_id = live_id;
                cancel.request.order_ref = live_ref;
                cancel.replaces_ref.clear();
                REQUIRE(cf::dispatch(t, cancel).sent);
                REQUIRE(cf::wait([&] { return rec.state(live_ref) == OrderState::Cancelled; }));
                CHECK(rec.execs.empty());  // nothing triggered
            }
        }
    }

    if (caps.brackets) {
        // Brackets (B2): far from the market, so nothing fills unless the test fills it.
        SECTION("brackets: sent as a unit, exits held, OCO, the entry's cancel takes the exits") {
            REQUIRE(caps.order_types.contains(OrderType::Stop));
            REQUIRE(t.stop_working_price > t.working_price);
            const auto bbc = cf::resolve(t);
            const double entry = t.working_price, target = t.stop_working_price, stop = bbc.ladder.step(t.working_price, -5);
            auto ops = cf::bracket_ops(t, bbc, entry, target, stop);
            std::array<QString, 3> refs{ops[0].request.order_ref, ops[1].request.order_ref, ops[2].request.order_ref};
            auto ids_of = [&](const QVector<DispatchResult>& rs) {
                std::array<QString, 3> ids;
                for (int k = 0; k < 3; ++k) {
                    ids[k] = rs[k].broker_order_id;
                    if (ids[k].isEmpty()) {
                        REQUIRE(cf::wait([&] { return !rec.broker_id_of(refs[k]).isEmpty(); }));
                        ids[k] = rec.broker_id_of(refs[k]);
                    }
                }
                return ids;
            };

            SECTION("an op that can't be written refuses all three, and nothing is written") {
                ops[2].connection_generation = t.router->connection_generation() - 1;
                const auto rs = cf::dispatch_bracket(t, ops);
                for (const auto& r : rs) CHECK_FALSE(r.sent);
                spin(100);
                for (const auto& ref : refs) CHECK_FALSE(rec.state(ref).has_value());
            }
            SECTION("the entry's cancel cancels the held exits") {
                const auto rs = cf::dispatch_bracket(t, ops);
                for (const auto& r : rs) REQUIRE(r.sent);
                const auto ids = ids_of(rs);
                for (const auto& ref : refs) REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Working; }));
                OrderOp cancel = ops[0];
                cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                cancel.kind = OrderOp::Cancel;
                cancel.broker_order_id = ids[0];
                REQUIRE(cf::dispatch(t, cancel).sent);
                for (const auto& ref : refs) REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Cancelled; }));
                CHECK(rec.execs.empty());
            }
            SECTION("the entry's fill releases the exits, and one exit's fill cancels the other") {
                REQUIRE(t.fill);
                const auto rs = cf::dispatch_bracket(t, ops);
                for (const auto& r : rs) REQUIRE(r.sent);
                const auto ids = ids_of(rs);
                for (const auto& ref : refs) REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Working; }));
                t.fill(ids[0], refs[0], 1, entry);
                REQUIRE(cf::wait([&] { return rec.state(refs[0]) == OrderState::Filled; }));
                t.fill(ids[1], refs[1], 1, target);
                REQUIRE(cf::wait([&] { return rec.state(refs[1]) == OrderState::Filled; }));
                REQUIRE(cf::wait([&] { return rec.state(refs[2]) == OrderState::Cancelled; }));
                CHECK_FALSE(cf::exec_for_ref(rec, refs[2]));
            }
            if (caps.exit_cancel_cancels_other) {
                // A router that says one exit's cancel takes the other (IB's OCA group): after the fill, cancelling the take
                // profit cancels the stop loss too, and nothing else is sent for it.
                SECTION("one exit's cancel takes the other exit, as the router says") {
                    REQUIRE(t.fill);
                    const auto rs = cf::dispatch_bracket(t, ops);
                    for (const auto& r : rs) REQUIRE(r.sent);
                    const auto ids = ids_of(rs);
                    for (const auto& ref : refs) REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Working; }));
                    t.fill(ids[0], refs[0], 1, entry);
                    REQUIRE(cf::wait([&] { return rec.state(refs[0]) == OrderState::Filled; }));
                    OrderOp cancel = ops[1];
                    cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                    cancel.kind = OrderOp::Cancel;
                    cancel.broker_order_id = ids[1];
                    REQUIRE(cf::dispatch(t, cancel).sent);
                    REQUIRE(cf::wait([&] { return rec.state(refs[1]) == OrderState::Cancelled; }));
                    REQUIRE(cf::wait([&] { return rec.state(refs[2]) == OrderState::Cancelled; }));
                    CHECK(rec.state(refs[0]) == OrderState::Filled);
                    // A cancel of the other exit sent anyway (Cancel exits sends both): its refusal changes nothing.
                    OrderOp again = ops[2];
                    again.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                    again.kind = OrderOp::Cancel;
                    again.broker_order_id = ids[2];
                    cf::dispatch(t, again);
                    spin(150);
                    CHECK(rec.state(refs[2]) == OrderState::Cancelled);
                }
            }
        }
    }

    if (caps.brackets && caps.options && !caps.option_bracket_modes.contains(OptionBracketMode::Premium)) {
        SECTION("an option bracket on the option's own price is refused whole where the router doesn't offer it") {
            const auto obc = cf::resolve(t, t.option);
            const double entry = t.option_working_price;
            auto ops = cf::bracket_ops(t, obc, entry, obc.ladder.step(entry, 20), obc.ladder.step(entry, -5));
            for (auto& op : ops) {
                op.request.instrument = t.option;
                op.request.exit_basis = ExitBasis::Premium;
            }
            ops[0].request.effect = PositionEffect::Open;
            const auto rs = cf::dispatch_bracket(t, ops);
            for (const auto& r : rs) CHECK_FALSE(r.sent);
            spin(100);
            for (const auto& op : ops) CHECK_FALSE(rec.state(op.request.order_ref).has_value());
        }
    }

    if (caps.brackets && caps.options && caps.option_bracket_modes.contains(OptionBracketMode::Premium)) {
        // Decision 0020: an option bracket whose exits are on the option's own price, a limit and a stop with no condition,
        // held under the entry. Far from the market, so nothing fills unless the test fills it.
        SECTION("option brackets on the option's own price: sent as a unit, exits held with no condition, OCO") {
            REQUIRE_FALSE(t.option.code.isEmpty());
            const auto obc = cf::resolve(t, t.option);
            const double entry = t.option_working_price, target = obc.ladder.step(entry, 20), stop = obc.ladder.step(entry, -5);
            auto ops = cf::bracket_ops(t, obc, entry, target, stop);
            for (auto& op : ops) {
                op.request.instrument = t.option;
                op.request.exit_basis = ExitBasis::Premium;
            }
            ops[0].request.effect = PositionEffect::Open;  // as OrderService decides it at the confirmation
            REQUIRE(bracket_shape_problem(ops[0].request, ops[1].request, ops[2].request).isEmpty());
            std::array<QString, 3> refs{ops[0].request.order_ref, ops[1].request.order_ref, ops[2].request.order_ref};
            auto ids_of = [&](const QVector<DispatchResult>& rs) {
                std::array<QString, 3> ids;
                for (int k = 0; k < 3; ++k) {
                    ids[k] = rs[k].broker_order_id;
                    if (ids[k].isEmpty()) {
                        REQUIRE(cf::wait([&] { return !rec.broker_id_of(refs[k]).isEmpty(); }));
                        ids[k] = rec.broker_id_of(refs[k]);
                    }
                }
                return ids;
            };
            auto nothing_written = [&](const QVector<DispatchResult>& rs) {
                for (const auto& r : rs) CHECK_FALSE(r.sent);
                spin(100);
                for (const auto& ref : refs) CHECK_FALSE(rec.state(ref).has_value());
            };

            SECTION("an exit that waits for another price is refused with the other two, and nothing is written") {
                PriceTrigger trig;
                trig.instrument = 7;
                trig.symbol = "OTHER";
                trig.contract_ref = "999";
                trig.price = 1;
                ops[2].request.trigger = trig;
                nothing_written(cf::dispatch_bracket(t, ops));
            }
            SECTION("legs that disagree on what the exits are on are refused, and nothing is written") {
                ops[2].request.exit_basis = ExitBasis::Underlying;
                nothing_written(cf::dispatch_bracket(t, ops));
            }
            SECTION("a take profit that isn't a limit order is refused, and nothing is written") {
                ops[1].request.type = OrderType::Market;
                ops[1].request.limit_price = kNaN;
                nothing_written(cf::dispatch_bracket(t, ops));
            }
            SECTION("the entry's cancel cancels the held exits") {
                const auto rs = cf::dispatch_bracket(t, ops);
                for (const auto& r : rs) REQUIRE(r.sent);
                const auto ids = ids_of(rs);
                for (const auto& ref : refs) REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Working; }));
                OrderOp cancel = ops[0];
                cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                cancel.kind = OrderOp::Cancel;
                cancel.broker_order_id = ids[0];
                REQUIRE(cf::dispatch(t, cancel).sent);
                for (const auto& ref : refs) REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Cancelled; }));
                CHECK(rec.execs.empty());
            }
            SECTION("the entry's fill releases the exits, and the stop's fill cancels the take profit") {
                REQUIRE(t.fill);
                const auto rs = cf::dispatch_bracket(t, ops);
                for (const auto& r : rs) REQUIRE(r.sent);
                const auto ids = ids_of(rs);
                for (const auto& ref : refs) REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Working; }));
                t.fill(ids[0], refs[0], 1, entry);
                REQUIRE(cf::wait([&] { return rec.state(refs[0]) == OrderState::Filled; }));
                t.fill(ids[2], refs[2], 1, stop);
                REQUIRE(cf::wait([&] { return rec.state(refs[2]) == OrderState::Filled; }));
                REQUIRE(cf::wait([&] { return rec.state(refs[1]) == OrderState::Cancelled; }));
                CHECK_FALSE(cf::exec_for_ref(rec, refs[1]));
            }
        }
    }

    // Exits for a position already held (0024).
    if (!caps.exit_pairs) {
        SECTION("a pair of exits is refused whole where the router doesn't link them") {
            const auto xbc = cf::resolve(t);
            const auto ops = cf::exits_ops(t, xbc, xbc.ladder.step(t.working_price, 20), xbc.ladder.step(t.working_price, -5));
            for (const auto& r : cf::dispatch_exits(t, ops)) CHECK_FALSE(r.sent);
            spin(100);
            for (const auto& op : ops) CHECK_FALSE(rec.state(op.request.order_ref).has_value());
        }
    } else {
        SECTION("exits for a position held: sent as a pair, one's fill ends the other, never the target without the stop") {
            REQUIRE(t.stop_working_price > t.working_price);
            REQUIRE(t.fill);
            const auto xbc = cf::resolve(t);
            const double target = t.stop_working_price, stop = xbc.ladder.step(t.working_price, -5);
            auto ops = cf::exits_ops(t, xbc, target, stop);
            const std::array<QString, 2> refs{ops[0].request.order_ref, ops[1].request.order_ref};
            auto nothing_written = [&] {
                for (const auto& r : cf::dispatch_exits(t, ops)) CHECK_FALSE(r.sent);
                spin(100);
                for (const auto& ref : refs) CHECK_FALSE(rec.state(ref).has_value());
            };
            // Both working, with the broker's ids.
            auto working = [&] {
                const auto rs = cf::dispatch_exits(t, ops);
                std::array<QString, 2> ids;
                for (int k = 0; k < 2; ++k) {
                    REQUIRE(rs[k].sent);
                    REQUIRE(cf::wait([&] { return rec.state(refs[k]) == OrderState::Working; }));
                    ids[k] = rs[k].broker_order_id.isEmpty() ? rec.broker_id_of(refs[k]) : rs[k].broker_order_id;
                }
                return ids;
            };
            SECTION("either one that can't be written refuses both") {
                const int k = GENERATE(0, 1);
                ops[k].still_valid = [] { return QString("changed while it waited (test)"); };
                nothing_written();
            }
            SECTION("two that aren't a pair are refused") {
                const int how = GENERATE(0, 1, 2, 3);
                if (how == 0) ops[0].request.exits_only = false;
                if (how == 1) ops[0].request.quantity = 2;
                if (how == 2) ops[1].request.bracket_id = "another";
                if (how == 3) ops[0].request.bracket_id = ops[1].request.bracket_id = QString();
                nothing_written();
            }
            SECTION("the target's fill cancels the stop") {
                const auto ids = working();
                t.fill(ids[0], refs[0], 1, target);
                REQUIRE(cf::wait([&] { return rec.state(refs[0]) == OrderState::Filled; }));
                REQUIRE(cf::wait([&] { return rec.state(refs[1]) == OrderState::Cancelled; }));
                CHECK_FALSE(cf::exec_for_ref(rec, refs[1]));
            }
            SECTION("the stop's fill cancels the target") {
                const auto ids = working();
                t.fill(ids[1], refs[1], 1, stop);
                REQUIRE(cf::wait([&] { return rec.state(refs[1]) == OrderState::Filled; }));
                REQUIRE(cf::wait([&] { return rec.state(refs[0]) == OrderState::Cancelled; }));
                CHECK_FALSE(cf::exec_for_ref(rec, refs[0]));
            }
            SECTION("a cancel of one ends it, and the other as the router says") {
                const auto ids = working();
                OrderOp cancel = ops[0];
                cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                cancel.kind = OrderOp::Cancel;
                cancel.broker_order_id = ids[0];
                REQUIRE(cf::dispatch(t, cancel).sent);
                REQUIRE(cf::wait([&] { return rec.state(refs[0]) == OrderState::Cancelled; }));
                if (caps.exit_cancel_cancels_other) REQUIRE(cf::wait([&] { return rec.state(refs[1]) == OrderState::Cancelled; }));
                CHECK(rec.execs.empty());
            }
        }
    }
    if (caps.options && !caps.option_exit_modes.contains(OptionBracketMode::Premium)) {
        SECTION("a pair on an option's own price is refused whole where the router doesn't offer it") {
            const auto obc = cf::resolve(t, t.option);
            auto ops = cf::exits_ops(t, obc, obc.ladder.step(t.option_working_price, 20), obc.ladder.step(t.option_working_price, -5));
            for (auto& op : ops) {
                op.request.instrument = t.option;
                op.request.exit_basis = ExitBasis::Premium;
            }
            for (const auto& r : cf::dispatch_exits(t, ops)) CHECK_FALSE(r.sent);
            spin(100);
            for (const auto& op : ops) CHECK_FALSE(rec.state(op.request.order_ref).has_value());
        }
    }

    SECTION("an op the order service no longer holds valid is refused untransmitted") {
        auto op = cf::place_op(t, cf::resolve(t), 1, t.working_price);
        op.still_valid = [] { return QString("changed while it waited (test)"); };
        const auto r = cf::dispatch(t, op);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("changed while it waited"));
        spin(50);
        CHECK_FALSE(rec.state(op.request.order_ref).has_value());
    }

    SECTION("an order that waits for another contract's price is refused untransmitted where the router can't hold it (B9)") {
        // Sent without its trigger, an exit would go to the market as soon as its entry fills: a router without
        // conditional_exits refuses any trigger, and every router refuses one with no contract or level.
        auto incomplete = cf::place_op(t, cf::resolve(t), 1, t.working_price);
        incomplete.request.trigger = PriceTrigger{};
        CHECK_FALSE(cf::dispatch(t, incomplete).sent);
        if (!caps.conditional_exits) {
            auto op = cf::place_op(t, cf::resolve(t), 1, t.working_price);
            PriceTrigger trig;
            trig.contract_ref = "999";
            trig.price = 1;
            op.request.trigger = trig;
            const auto r = cf::dispatch(t, op);
            CHECK_FALSE(r.sent);
            CHECK(r.message.contains("waits for another contract's price"));
            spin(50);
            CHECK_FALSE(rec.state(op.request.order_ref).has_value());
        }
        spin(50);
        CHECK_FALSE(rec.state(incomplete.request.order_ref).has_value());
    }

    const auto bc = cf::resolve(t);
    const auto op = cf::place_op(t, bc, 2, t.working_price);
    const QString ref = op.request.order_ref;
    auto placed = cf::dispatch(t, op);
    REQUIRE(placed.sent);
    if (placed.broker_order_id.isEmpty()) {
        // A broker that names the order in its reply (not at dispatch, as Alpaca does) says so in its first update.
        REQUIRE(cf::wait([&] { return !rec.broker_id_of(ref).isEmpty(); }));
        placed.broker_order_id = rec.broker_id_of(ref);
    }
    REQUIRE_FALSE(placed.broker_order_id.isEmpty());
    REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Working; }));

    SECTION("a place is acknowledged under the app's order ref") {
        bool matched = false;
        for (const auto& u : rec.updates)
            if (u.handle.order_ref == ref) matched = matched || u.handle.broker_order_id == placed.broker_order_id;
        CHECK(matched);
        CHECK(rec.execs.empty());
    }
    SECTION("an amend keeps the order or replaces it, as the capabilities say") {
        OrderOp amend = op;
        amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        amend.kind = OrderOp::Amend;
        amend.broker_order_id = placed.broker_order_id;
        amend.request.limit_price = bc.ladder.step(t.working_price, 1);
        if (!caps.modify_keeps_id) {
            amend.replaces_ref = ref;
            amend.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
        }
        const auto r = cf::dispatch(t, amend);
        REQUIRE(r.sent);
        if (caps.modify_keeps_id) {
            CHECK(r.broker_order_id == placed.broker_order_id);
            REQUIRE(cf::wait([&] { return cf::working(rec.state(ref)); }));
        } else {
            CHECK(r.broker_order_id != placed.broker_order_id);
            REQUIRE(cf::wait([&] { return cf::working(rec.state(amend.request.order_ref)); }));
            REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Replaced; }));
        }
    }
    SECTION("a cancel ends as Cancelled") {
        OrderOp cancel = op;
        cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        cancel.kind = OrderOp::Cancel;
        cancel.broker_order_id = placed.broker_order_id;
        REQUIRE(cf::dispatch(t, cancel).sent);
        REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Cancelled; }));
    }
    SECTION("fills arrive as executions: partly filled, then Filled") {
        t.fill(placed.broker_order_id, ref, 1, t.working_price);
        REQUIRE(cf::wait([&] { return rec.exec_for(ref, placed.broker_order_id) != nullptr; }));
        const auto* x = rec.exec_for(ref, placed.broker_order_id);
        CHECK(x->qty == Catch::Approx(1));
        CHECK(x->price == Catch::Approx(t.working_price));
        CHECK(x->side == Side::Buy);
        CHECK_FALSE(x->exec_id.isEmpty());
        CHECK(x->corrects.isEmpty());
        const QString first = x->exec_id;
        REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::PartiallyFilled; }));
        t.fill(placed.broker_order_id, ref, 1, t.working_price);
        REQUIRE(cf::wait([&] { return rec.state(ref) == OrderState::Filled; }));
        CHECK(std::count_if(rec.execs.begin(), rec.execs.end(), [&](const Execution& e) {
                  return e.exec_id != first && (e.order_ref == ref || e.broker_order_id == placed.broker_order_id);
              }) >= 1);
        if (t.correct) {
            t.correct(first, 1);
            REQUIRE(cf::wait([&] {
                return std::any_of(rec.execs.begin(), rec.execs.end(), [&](const Execution& e) { return e.corrects == first; });
            }));
        }
    }
    SECTION("reconcile reports what it checked") {
        std::optional<ReconcileResult> r;
        t.router->reconcile([&](ReconcileResult res) { r = res; });
        REQUIRE(cf::wait([&] { return r.has_value(); }));
        CHECK(r->ok);
        CHECK_FALSE(r->sources.isEmpty());
    }
}

}  // namespace swa_test
