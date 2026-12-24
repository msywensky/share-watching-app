// SPDX-License-Identifier: Apache-2.0
// SWA tests: what a restart derives from the order journal equals what the running app holds (docs/RUNTIME_MODEL.md §2.1,
// docs/dry-efficiency-plan.md DE9). `check_loaded` reads the journal into a second OrderService, on a hub of its own, so it
// can run at any point of a test without stopping the first; `restart_equivalence` runs a router through an order's life
// with it, beside broker_conformance. Synthetic only.
#pragma once

#include <QUuid>

#include <limits>
#include <memory>

#include "broker_conformance.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"

namespace swa_test {

// Every order of the app that `live` holds, against the journal read afresh: the fills always, the state and its error flag
// when it is final, else Unknown (the app doesn't claim an order still works until the broker says so). `described`: a real
// broker (or the demo) described every order, so a finished one's quantity and limit are compared too.
inline void check_loaded(const swa::orders::OrderService& live, swa::orders::OrderJournal& journal, bool described = false) {
    using swa::market::order_state_key;
    journal.flush();
    swa::hub::DataHub quiet;
    swa::orders::OrderService loaded(quiet, journal);
    loaded.show_earlier();  // the start-up read goes by the real clock's year, and a rig has its own
    for (const auto& a : live.orders()) {
        if (!a.app_owned) continue;  // an order from outside the app has no op: it comes back with the broker's report
        INFO("order " << a.order_ref.toStdString() << " " << order_state_key(a.state).toStdString() << " filled " << a.filled());
        const auto* b = loaded.order(a.order_ref);
        REQUIRE(b);
        const bool final_state = swa::market::order_state_terminal(a.state);
        CHECK(order_state_key(b->state).toStdString() == order_state_key(final_state ? a.state : swa::market::OrderState::Unknown).toStdString());
        CHECK(b->final_from_error == (final_state && a.final_from_error));
        if (final_state && described) {
            CHECK(b->request.quantity == Catch::Approx(a.request.quantity));
            if (std::isfinite(a.request.limit_price)) CHECK(b->request.limit_price == Catch::Approx(a.request.limit_price));
        }
        CHECK(b->resolved == (!final_state && a.resolved));
        CHECK(b->corrected == a.corrected);
        // Never less than the running app counts on: fills that cover a smaller quantity would end the order too early.
        if (!final_state) CHECK(b->largest_quantity() + 1e-9 >= a.largest_quantity());
        CHECK(b->filled() == Catch::Approx(a.filled()));
        CHECK(b->status_filled == Catch::Approx(a.status_filled));
        CHECK(b->status_ahead() == 0);  // the new connection's position list has every fill read back
        CHECK(b->avg_fill() == Catch::Approx(a.avg_fill()));
        CHECK(b->commission().value_or(0) == Catch::Approx(a.commission().value_or(0)));
        REQUIRE(b->executions.size() == a.executions.size());
        for (const auto& [id, x] : a.executions) {
            REQUIRE(b->executions.count(id) == 1);
            CHECK(b->executions.at(id).qty == x.qty);
            CHECK(b->executions.at(id).price == x.price);
        }
    }
    // The start-up read's own copy of the rule (startup_read_sql): with no order recent enough to be read for its date,
    // every order the replay calls unfinished is still read.
    QSet<QString> kept;
    for (const auto& j : journal.load(std::numeric_limits<swa::Millis>::max())) kept.insert(j.order_ref);
    for (const auto& j : journal.load())
        if (!j.state || !swa::market::order_state_terminal(*j.state)) {
            INFO("the start-up read skipped " << j.order_ref.toStdString());
            CHECK(kept.contains(j.order_ref));
        }
}

// An order's life through a router, with the journal checked after each step: worked, amended, cancelled, partly and fully
// filled, and one left working; then a restart over the same broker, which after a reconcile gives every state again.
inline void restart_equivalence(BrokerTarget& t) {
    using namespace swa;
    using market::OrderState;
    namespace cf = conformance;
    REQUIRE(t.router);
    const QString id = t.router->broker_id();
    TempStores stores;
    std::unique_ptr<orders::OrderJournal> journal;
    std::unique_ptr<orders::OrderService> svc;
    auto start = [&] {
        journal = std::make_unique<orders::OrderJournal>(*stores.user);
        svc = std::make_unique<orders::OrderService>(*t.hub, *journal, stores.user.get());
        orders::OrderService::Env env;
        env.quote = [&t](const Instrument&) -> std::optional<market::MarketQuote> {
            market::MarketQuote q;
            q.bid = t.working_price * 1.01;
            q.ask = q.last = t.working_price * 1.02;
            q.bid_time = q.ask_time = q.last_time = QDateTime::currentMSecsSinceEpoch();
            q.stream = true;
            return q;
        };
        env.regular_session = [](const Instrument&, Millis) -> std::optional<bool> { return true; };
        svc->set_env(env);
        svc->add_router(t.router);
        svc->set_account_enabled(id, t.account, true);
        REQUIRE(cf::wait([&] { return svc->paper_of(id, t.account) == market::PaperFlag::Paper; }));
    };
    start();
    auto send = [&](const orders::Draft& d) {
        QSet<QString> acks;
        for (const auto& i : svc->validate(d))
            if (i.level == orders::Issue::Warning) acks.insert(i.code);
        QVector<orders::Issue> issues;
        const auto c = svc->confirm(d, acks, &issues);
        for (const auto& i : issues)
            if (i.level == orders::Issue::Refusal) UNSCOPED_INFO(i.code.toStdString() << ": " << i.text.toStdString());
        REQUIRE(c);
        const auto r = svc->submit(*c);
        INFO(r.message.toStdString());
        REQUIRE(r.sent);
        return r.order_ref;
    };
    auto state = [&](const QString& ref) {
        const auto* o = svc->order(ref);
        return o ? o->state : OrderState::Draft;
    };
    const auto contract = cf::resolve(t);
    auto place = [&](double qty) {
        orders::Draft d;
        d.request.broker = id;
        d.request.account = t.account;
        d.request.instrument = t.stock;
        if (!d.request.instrument.id) d.request.instrument.id = 1;  // known to this store, so it can be amended
        d.request.contract = contract;
        d.request.quantity = qty;
        d.request.limit_price = t.working_price;
        const QString ref = send(d);
        REQUIRE(cf::wait([&] { return state(ref) == OrderState::Working && !svc->order(ref)->broker_order_id.isEmpty(); }));
        check_loaded(*svc, *journal);
        return ref;
    };
    auto fill = [&](const QString& ref, double qty) {
        const double want = svc->order(ref)->filled() + qty;
        t.fill(svc->order(ref)->broker_order_id, ref, qty, t.working_price);
        REQUIRE(cf::wait([&] {
            const auto* o = svc->order(ref);
            return !o->executions.empty() && o->filled() == Catch::Approx(want) &&
                   (o->state == OrderState::Filled || o->state == OrderState::PartiallyFilled);
        }));
        check_loaded(*svc, *journal);
    };

    const QString amended = place(2);
    QString current = amended;
    const auto draft = svc->amend_draft(amended, 3, t.working_price);
    REQUIRE(draft);
    current = send(*draft);
    check_loaded(*svc, *journal);  // while it is pending
    REQUIRE(cf::wait([&] { return svc->order(current)->cancellable() && svc->order(current)->state != OrderState::PendingReplace; }));
    check_loaded(*svc, *journal);
    REQUIRE(svc->cancel(current).sent);
    check_loaded(*svc, *journal);
    REQUIRE(cf::wait([&] { return state(current) == OrderState::Cancelled; }));
    check_loaded(*svc, *journal);
    const QString partly = place(4);
    fill(partly, 1);
    const QString filled = place(5);
    fill(filled, 2);
    fill(filled, 3);
    CHECK(state(filled) == OrderState::Filled);
    place(6);

    // Both sides reconciled and nothing pending: the same states.
    auto reconciled = [&] {
        const Millis asked = QDateTime::currentMSecsSinceEpoch();
        spin(20);  // more than a tick of a coarse clock
        svc->reconcile(id);
        REQUIRE(cf::wait([&] { return svc->last_reconcile(id) > asked; }, 15000));  // paced requests can wait their turn
        spin(50);
    };
    reconciled();
    std::map<QString, OrderState> before;
    for (const auto& o : svc->orders()) before[o.order_ref] = o.state;
    svc.reset();
    journal->flush();
    journal.reset();
    start();
    for (const auto& [ref, was] : before)
        if (!market::order_state_terminal(was)) CHECK_FALSE(market::order_state_terminal(state(ref)));
    reconciled();
    for (const auto& [ref, was] : before) {
        INFO(ref.toStdString());
        CHECK(market::order_state_key(state(ref)).toStdString() == market::order_state_key(was).toStdString());
    }
    check_loaded(*svc, *journal, true);
}

}  // namespace swa_test
