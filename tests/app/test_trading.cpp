// SPDX-License-Identifier: Apache-2.0
// Phase 8: OrderService (validation, state machine, confirmation, dispatch and crash gates) and the order journal,
// against the demo broker. Synthetic only.
#include "test_support.hpp"

#include "demo/demo_broker.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"

using namespace swa;
using namespace swa_test;
using market::OrderState;
using market::Side;
using swa::trading::Issue;

namespace {

bool has(const QVector<Issue>& list, const QString& code, Issue::Level level) {
    for (const auto& i : list)
        if (i.code == code && i.level == level) return true;
    return false;
}

QString codes(const QVector<Issue>& list) {
    QStringList out;
    for (const auto& i : list) out << QString("%1:%2").arg(int(i.level)).arg(i.code);
    return out.join(", ");
}

struct TradeRig {
    QTemporaryDir dir;
    std::unique_ptr<store::UserStore> user = store::UserStore::open(dir.path() + "/user2.db");
    hub::DataHub hub;
    std::unique_ptr<demo::DemoBroker> broker;
    std::unique_ptr<swa::trading::OrderJournal> journal;
    std::unique_ptr<swa::trading::OrderService> svc;
    Millis clock{1'800'000'000'000};
    double bid{10.00}, ask{10.05};
    Millis quote_age{0};
    bool stream{true}, delayed{false}, have_quote{true}, session{true};

    explicit TradeRig(demo::DemoBroker::Options o = {}) {
        o.fill_interval_ms = 0;
        broker = std::make_unique<demo::DemoBroker>(hub, o);
        broker->set_quote_fn([this](const Instrument&) -> std::optional<std::pair<double, double>> {
            if (!have_quote) return std::nullopt;
            return std::pair{bid, ask};
        });
        broker->start();
        make_service();
        svc->set_account_enabled(o.id, o.account, true);
        spin(30);
    }
    ~TradeRig() {
        svc.reset();
        broker->stop();
    }
    void make_service() {
        journal = std::make_unique<swa::trading::OrderJournal>(*user);
        svc = std::make_unique<swa::trading::OrderService>(hub, *journal, user.get());
        swa::trading::OrderService::Env env;
        env.now = [this] { return clock; };
        env.quote = [this](const Instrument&) -> std::optional<market::MarketQuote> {
            if (!have_quote) return std::nullopt;
            market::MarketQuote q;
            q.bid = bid;
            q.ask = ask;
            q.last = (bid + ask) / 2;
            q.bid_time = q.ask_time = q.last_time = clock - quote_age;
            q.stream = stream;
            q.delayed = delayed;
            return q;
        };
        env.regular_session = [this](const Instrument&, Millis) -> std::optional<bool> { return session; };
        svc->set_env(env);
        svc->set_ack_timeout_ms(200);
        svc->add_router(broker.get());
    }
    // The app stops (as a killed process would) and starts again on the same database.
    void restart() {
        svc.reset();
        journal->flush();
        journal.reset();
        make_service();
        spin(50);
    }
    static Instrument stock(const QString& code = "DEMO1") {
        Instrument in;
        in.id = 1;
        in.code = code;
        return in;
    }
    static Instrument option(const QString& code = "DEMO1260116C00010000") {
        Instrument in;
        in.id = 2;
        in.code = code;
        in.exchange = "USOPT";
        in.kind = InstrumentKind::Option;
        in.multiplier = 100;
        return in;
    }
    market::OrderRequest request(const Instrument& in, Side side, double qty, double limit = kNaN) {
        market::OrderRequest r;
        r.broker = "demo";
        r.account = "DEMO001";
        r.instrument = in;
        broker->resolve(in, [&r](market::BrokerContract c) { r.contract = c; });
        r.side = side;
        r.quantity = qty;
        r.type = std::isfinite(limit) ? market::OrderType::Limit : market::OrderType::Market;
        r.limit_price = limit;
        return r;
    }
    swa::trading::Draft place(const Instrument& in, Side side, double qty, double limit = kNaN) {
        swa::trading::Draft d;
        d.request = request(in, side, qty, limit);
        return d;
    }
    QVector<Issue> issues(const swa::trading::Draft& d) { return svc->validate(d); }
    swa::trading::SubmitResult send(const swa::trading::Draft& d, const QSet<QString>& acks = {}) {
        QVector<Issue> list;
        auto c = svc->confirm(d, acks, &list);
        if (!c) {
            swa::trading::SubmitResult r;
            r.issues = list;
            r.message = "not confirmed: " + codes(list);
            return r;
        }
        auto r = svc->submit(*c);
        spin(30);
        return r;
    }
    const swa::trading::TrackedOrder& order(const QString& ref) {
        const auto* o = svc->order(ref);
        REQUIRE(o);
        return *o;
    }
    template <class F>
    void spin_until(F done, int ms = 1000) {
        for (int i = 0; i < ms / 10 && !done(); ++i) spin(10);
    }
    void go_live() {
        broker->set_paper_flag(market::PaperFlag::Live);
        svc->set_live_signed_off(true);
        spin(30);
    }
};

}  // namespace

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
        rig.broker->set_paper_flag(market::PaperFlag::Unknown);
        spin(30);
        CHECK(has(rig.issues(rig.place(stock, Side::Buy, 10, 10.05)), "account.unknown", Issue::Refusal));
    }
    SECTION("a live account before the sign-off, and after it") {
        rig.broker->set_paper_flag(market::PaperFlag::Live);
        spin(30);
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
    CHECK_FALSE(swa::trading::blocks(rig.issues(d), {}));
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
    spin(30);
    const auto stock = TradeRig::stock();
    SECTION("a close above the limits needs no acknowledgement, on paper and live") {
        auto list = rig.issues(rig.place(stock, Side::Sell, 1000, 30.00));
        CHECK(has(list, "close.covered", Issue::Pass));
        CHECK_FALSE(swa::trading::blocks(list, {}));
        rig.go_live();
        list = rig.issues(rig.place(stock, Side::Sell, 1000, 30.00));
        CHECK(has(list, "close.covered", Issue::Pass));
        CHECK_FALSE(swa::trading::blocks(list, {}));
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
        spin(30);
        const auto list = rig.issues(rig.place(stock, Side::Sell, 1000, 30.00));
        CHECK(has(list, "positions.loading", Issue::Notice));
        CHECK(has(list, "limit.quantity", Issue::Refusal));
    }
    SECTION("closing a short option") {
        rig.broker->set_position("DEMO1260116C00010000", -5, 1.2, 100, true);
        spin(30);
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
    CHECK_FALSE(swa::trading::blocks(list, {}));
    rig.bid = 1.00;
    rig.ask = 1.30;
    list = rig.issues(rig.place(TradeRig::option(), Side::Buy, 1, 1.00));
    REQUIRE(has(list, "spread", Issue::Notice));
    for (const auto& i : list)
        if (i.code == "spread") CHECK(i.highlight);
    CHECK_FALSE(swa::trading::blocks(list, {}));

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
        spin(30);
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
        rig.broker->set_paper_flag(market::PaperFlag::Unknown);
        spin(30);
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
    spin(30);
    const int before = rig.broker->dispatched();
    const auto sent = rig.svc->cancel_all_working("demo", "DEMO001");
    CHECK(sent.size() == 2);
    CHECK(rig.broker->dispatched() == before + 2);
    spin(30);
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
    double sum = 0;
    for (const auto& [eid, x] : rig.order(r.order_ref).executions) sum += x.qty;
    CHECK(sum == 9);
    const auto cur = rig.journal->current(r.order_ref);
    REQUIRE(cur);
    CHECK(cur->filled == 9);
}

TEST_CASE("a router that refuses before the transmit leaves nothing working", "[trading][gate]") {
    TradeRig rig;
    demo::DemoBroker::Faults f;
    f.refuse_dispatch = true;
    rig.broker->set_faults(f);
    const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
    REQUIRE(r.sent);  // handed over; the router refused it
    CHECK(rig.order(r.order_ref).state == OrderState::Rejected);
    CHECK(rig.order(r.order_ref).message.contains("Not transmitted"));
}

TEST_CASE("crash gate: no duplicate transmit, no lost fill, nothing silently disappears", "[trading][crash]") {
    SECTION("killed after the intent commit") {
        TradeRig rig;
        rig.svc->set_crash_hook([](swa::trading::OrderService::CrashPoint p) { return p == swa::trading::OrderService::CrashPoint::AfterIntent; });
        const auto r = rig.send(rig.place(TradeRig::stock(), Side::Buy, 10, 9.00));
        CHECK(rig.broker->dispatched() == 0);
        rig.restart();
        REQUIRE(rig.svc->order(r.order_ref));
        CHECK(rig.order(r.order_ref).state == OrderState::Unknown);
        CHECK(rig.order(r.order_ref).maybe_sent);
        rig.svc->reconcile();
        spin(50);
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
        rig.svc->set_crash_hook([](swa::trading::OrderService::CrashPoint p) { return p == swa::trading::OrderService::CrashPoint::AfterTransmit; });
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
    spin(30);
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
