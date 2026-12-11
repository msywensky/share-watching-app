// SPDX-License-Identifier: Apache-2.0
// SWA tests: IB order routing (docs/ib-alpaca-trading-plan.md, Phase 8 item 3) against a scripted FakeIbServer, and
// the shared outgoing message limit (market::MessageBucket). Synthetic only: made-up accounts, contract ids, symbols
// and prices; no recorded IB traffic.
#include "ib/ib.hpp"
#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ib/ib_orders.hpp"
#include "market/message_bucket.hpp"
#include "store/stores.hpp"
#include "test_ib_support.hpp"
#include "test_support.hpp"

using namespace swa;

namespace {

ib::Config fast_config(quint16 port) {
    ib::Config c;
    c.port = port;
    c.heartbeat_ms = 100000;
    c.reconnect = {50, 200, 2.0, 0, 400};
    return c;
}

bool wait_for(const std::function<bool()>& cond, int ms = 4000) {
    for (int waited = 0; waited < ms && !cond(); waited += 20) swa_test::spin(20);
    return cond();
}

QByteArray num(qint64 v) { return QByteArray::number(v); }

QList<QByteArray> details_frame(int req_id, const QByteArray& symbol, qint64 con_id) {
    return {"10", num(req_id), symbol, "STK", "", "0", "", "SMART", "USD", symbol, "MKT", symbol, num(con_id), "0.01", "", "LMT,MKT",
            "SMART,NYSE", "1", "0", "Synthetic Inc", "NYSE", "", "", "", "", "US/Eastern", "tradinghours", "liquid", "", "", "0", "0",
            symbol, "STK", "4563,4564", "", "COMMON", "0.0001", "0.0001", "1"};
}

// An openOrder frame (the v178 layout, synthetic values, as in test_ibproto) for a limit buy of 10 TESTA at 1.5.
QList<QByteArray> open_order_frame(int order_id, int client_id, const QByteArray& ref, const QByteArray& status, bool what_if = false,
                                   qint64 perm_id = 5551234) {
    QList<QByteArray> f{num(order_id), "111", "TESTA", "STK", "", "0", "?", "", "SMART", "USD", "TESTA", "NMS",
                        "BUY", "10", "LMT", "1.5", "0.0", "DAY", "", "DU0000001", "", "0", ref, num(client_id), num(perm_id),
                        "0", "0", "0", "", "5551234.0/DU0000001/100",
                        "", "", "",
                        "", "", "", "", "", "0", "", "-1",
                        "0", "", "", "", "", "",
                        "2147483647", "0", "0", "0", "", "3", "0", "0", "", "0", "0", "", "0",
                        "None", "",
                        "0", "", "", "", "?", "0", "0", ""};
    f += QList<QByteArray>{"0", "0", "", "", "", "", "",
                           "0", "0", "0",
                           "2147483647", "2147483647", "",
                           "",
                           "0", "", "IB", "0", "0",
                           "",
                           "0", what_if ? "1" : "0", status,
                           "0.0", "0.0", "1033147.92", "115.03", "104.57", "114.01", "115.03", "104.57", "1033261.93",
                           "", "1.0", "1.3", "USD", "", "0", "0",
                           "0"};
    f += QList<QByteArray>{"None", "1.7976931348623157E308", "2.0", "1.7976931348623157E308", "1.7976931348623157E308",
                           "1.7976931348623157E308", "1.7976931348623157E308", "0", "", "", "", "0", "1", "0", "0", "0",
                           "", "", "0", "", "100", "0.02", "", ""};
    return QList<QByteArray>{"5"} + f;
}

QList<QByteArray> status_frame(int order_id, const QByteArray& status, double filled, int client_id, qint64 perm_id = 5551234) {
    return {"3", num(order_id), status, QByteArray::number(filled), QByteArray::number(10 - filled), "1.5", num(perm_id), "0", "1.5",
            num(client_id), "", "0.0"};
}
QList<QByteArray> error_frame(int id, int code, const QByteArray& text) { return {"4", "2", num(id), num(code), text, ""}; }

constexpr int kPlaceRef = 26, kPlaceAccount = 23, kWhatIf = 84;

// A connected client, contracts and router against a fake TWS that answers contract and market-rule requests.
struct OrderRig {
    swa_test::FakeIbServer server;
    hub::DataHub hub;
    swa_test::TempStores stores;
    market::BrokerContractCache cache{*stores.user};
    std::unique_ptr<ib::IbClient> client;
    std::unique_ptr<ib::IbContracts> contracts;
    std::unique_ptr<ib::IbOrderRouter> router;
    QList<QList<QByteArray>> log;
    QVector<market::OrderUpdate> updates;
    hub::Subscription sub;
    std::function<void(const QList<QByteArray>&)> script;
    int client_id{17};

    OrderRig() {
        REQUIRE(server.listen());
        server.on_frame = [this](const QList<QByteArray>& f) {
            log.push_back(f);
            const QByteArray id = f.value(0);
            if (id == "9") {
                const int req = f.value(2).toInt();
                server.send_frame(details_frame(req, f.value(4), 111));
                server.send_frame({"52", "1", num(req)});
            } else if (id == "91") {  // the SMART rule: 0.0001 below $1, 0.01 above
                server.send_frame({"93", f.value(1), "2", "0", "0.0001", "1", "0.01"});
            }
            if (script) script(f);
        };
        client = std::make_unique<ib::IbClient>(fast_config(server.port()), hub);
        contracts = std::make_unique<ib::IbContracts>(*client, cache);
        router = std::make_unique<ib::IbOrderRouter>(*client, *contracts, hub);
        sub = hub.subscribe(market::OrdersTopic{"ib"}, &server, [this](const market::OrderUpdate& u) { updates.push_back(u); },
                            hub::Throttle::ordered());
        client->start();
        REQUIRE(wait_for([this] { return client->connected(); }));
    }
    ~OrderRig() { client->stop(); }

    QList<QList<QByteArray>> sent(const QByteArray& id) const {
        QList<QList<QByteArray>> out;
        for (const auto& f : log)
            if (f.value(0) == id) out.push_back(f);
        return out;
    }
    market::BrokerContract resolve(const QString& code) {
        Instrument in;
        in.code = code;
        in.primary_exchange = "NYSE";
        std::optional<market::BrokerContract> got;
        router->resolve(in, [&](market::BrokerContract bc) { got = bc; });
        REQUIRE(wait_for([&] { return got.has_value(); }));
        return *got;
    }
    market::OrderOp place_op(const market::BrokerContract& bc, const QString& ref) {
        market::OrderOp op;
        op.kind = market::OrderOp::Place;
        op.request.broker = "ib";
        op.request.account = "DU0000001";
        op.request.instrument.code = "TESTA";
        op.request.instrument.primary_exchange = "NYSE";
        op.request.contract = bc;
        op.request.side = market::Side::Buy;
        op.request.quantity = 10;
        op.request.type = market::OrderType::Limit;
        op.request.limit_price = 1.5;
        op.request.order_ref = ref;
        op.connection_generation = router->connection_generation();
        return op;
    }
    market::DispatchResult dispatch(const market::OrderOp& op) {
        std::optional<market::DispatchResult> r;
        router->dispatch(op, [&](market::DispatchResult d) { r = d; });
        REQUIRE(wait_for([&] { return r.has_value(); }));
        return *r;
    }
    const market::OrderUpdate* last_update(const QString& ref) const {
        for (auto it = updates.rbegin(); it != updates.rend(); ++it)
            if (it->handle.order_ref == ref) return &*it;
        return nullptr;
    }
};

}  // namespace

TEST_CASE("the message bucket keeps to its rate and sends orders first", "[ib][orders]") {
    Millis now = 1000;
    QList<QByteArray> written;
    bool open = true;
    market::MessageBucket b(2, [&](const QByteArray& f) {
        if (!open) return false;
        written << f;
        return true;
    });
    b.set_clock([&] { return now; });
    b.push("n1");
    b.push("n2");
    b.push("n3");
    CHECK(written == QList<QByteArray>{"n1", "n2"});
    CHECK(b.queued(market::MessageBucket::Normal) == 1);
    std::optional<bool> order_written;
    b.push("o1", market::MessageBucket::Orders, [&](bool w) { order_written = w; });
    CHECK_FALSE(order_written);
    now += 500;  // one more message allowed
    REQUIRE(wait_for([&] { return order_written.has_value(); }, 2000));
    CHECK(*order_written);
    CHECK(written.value(2) == "o1");  // ahead of the waiting normal message
    CHECK(b.queued(market::MessageBucket::Normal) == 1);

    SECTION("a closed connection drops queued orders, never sending them later") {
        std::optional<bool> second;
        b.push("o2", market::MessageBucket::Orders, [&](bool w) { second = w; });
        b.clear();
        REQUIRE(second.has_value());
        CHECK_FALSE(*second);
        now += 5000;
        swa_test::spin(50);
        CHECK(written.size() == 3);
    }
    SECTION("a write the connection refuses reports not written") {
        open = false;
        std::optional<bool> w;
        now += 5000;
        b.push("o3", market::MessageBucket::Orders, [&](bool ok) { w = ok; });
        REQUIRE(wait_for([&] { return w.has_value(); }, 2000));
        CHECK_FALSE(*w);
    }
}

TEST_CASE("IB order states and capabilities map to the neutral types", "[ib][orders]") {
    using S = market::OrderState;
    CHECK(ib::IbOrderRouter::map_status("PendingSubmit", 0) == S::Submitting);
    CHECK(ib::IbOrderRouter::map_status("PreSubmitted", 0) == S::Working);
    CHECK(ib::IbOrderRouter::map_status("Submitted", 3) == S::PartiallyFilled);
    CHECK(ib::IbOrderRouter::map_status("PendingCancel", 0) == S::PendingCancel);
    CHECK(ib::IbOrderRouter::map_status("ApiCancelled", 0) == S::Cancelled);
    CHECK(ib::IbOrderRouter::map_status("Filled", 10) == S::Filled);
    CHECK(ib::IbOrderRouter::map_status("Inactive", 0) == S::Rejected);
    CHECK(ib::IbOrderRouter::map_status("Something", 0) == S::Unknown);

    ibproto::Contract c;
    c.symbol = "TESTA";
    c.multiplier = "100";
    CHECK(ib::IbOrderRouter::standard_option(c, "TESTA261218C00200000"));
    c.symbol = "TESTA1";  // an adjusted root
    CHECK_FALSE(ib::IbOrderRouter::standard_option(c, "TESTA261218C00200000"));
    c.symbol = "TESTA";
    c.multiplier = "50";
    CHECK_FALSE(ib::IbOrderRouter::standard_option(c, "TESTA261218C00200000"));

    ib::ResolvedContract rc;
    rc.market_rule_ids = "26,239";
    rc.valid_exchanges = "SMART,AMEX";
    CHECK(rc.market_rule_for("SMART") == 26);
    CHECK(rc.market_rule_for("AMEX") == 239);
    rc.valid_exchanges = "SMART";  // lists that don't line up: only a single shared rule is used
    CHECK(rc.market_rule_for("SMART") == 0);
    rc.market_rule_ids = "26,26";
    CHECK(rc.market_rule_for("SMART") == 26);
}

TEST_CASE("IB orders resolve, place, amend and cancel against TWS", "[ib][orders]") {
    OrderRig rig;
    const auto caps = rig.router->capabilities();
    CHECK(caps.modify_keeps_id);
    CHECK(caps.preview);
    CHECK_FALSE(caps.fractional_shares);
    CHECK(caps.tifs == QSet<market::Tif>{market::Tif::Day});
    CHECK(rig.router->trading_blocked().isEmpty());

    const auto bc = rig.resolve("TESTA");
    CHECK(bc.tradable);
    CHECK(bc.ref == "111");
    REQUIRE(bc.ladder.tiers.size() == 2);  // from reqMarketRule(4563), the SMART rule
    CHECK(rig.sent("91").value(0).value(1) == "4563");
    CHECK(bc.ladder.increment_at(0.5) == Catch::Approx(0.0001));
    CHECK(bc.ladder.increment_at(2) == Catch::Approx(0.01));

    const auto r = rig.dispatch(rig.place_op(bc, "ref-a"));
    REQUIRE(r.sent);
    const int id = r.broker_order_id.toInt();
    CHECK(id >= 100);  // the server's first valid id
    REQUIRE(rig.sent("3").size() == 1);
    const auto place = rig.sent("3").front();
    CHECK(place.value(1) == r.broker_order_id);
    CHECK(place.value(kPlaceRef) == "ref-a");
    CHECK(place.value(kPlaceAccount) == "DU0000001");
    CHECK(place.value(kWhatIf) == "0");

    rig.server.send_frame(status_frame(id, "Submitted", 4, rig.client_id));
    REQUIRE(wait_for([&] { return rig.last_update("ref-a") != nullptr; }));
    CHECK(rig.last_update("ref-a")->state == market::OrderState::PartiallyFilled);
    CHECK(rig.last_update("ref-a")->filled == Catch::Approx(4));
    CHECK(rig.last_update("ref-a")->perm_ref == "5551234");
    CHECK(rig.last_update("ref-a")->handle.broker_order_id == r.broker_order_id);

    SECTION("an amend re-sends the whole order under the same id") {
        auto op = rig.place_op(bc, "ref-a");
        op.kind = market::OrderOp::Amend;
        op.broker_order_id = r.broker_order_id;
        op.request.limit_price = 1.55;
        const auto a = rig.dispatch(op);
        CHECK(a.sent);
        CHECK(a.broker_order_id == r.broker_order_id);
        REQUIRE(rig.sent("3").size() == 2);
        CHECK(rig.sent("3").back().value(1) == r.broker_order_id);
        CHECK(rig.sent("3").back().value(19) == "1.55");
    }
    SECTION("a cancel, and TWS's answer") {
        auto op = rig.place_op(bc, "ref-a");
        op.kind = market::OrderOp::Cancel;
        op.broker_order_id = r.broker_order_id;
        CHECK(rig.dispatch(op).sent);
        REQUIRE(rig.sent("4").size() == 1);
        CHECK(rig.sent("4").front().value(2) == r.broker_order_id);
        rig.server.send_frame(error_frame(id, 202, "Order Canceled - reason:"));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->state == market::OrderState::Cancelled; }));
    }
    SECTION("a rejection, and a warning that leaves the order working") {
        rig.server.send_frame(error_frame(id, 399, "Order Message: warning"));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->source == "error"; }));
        CHECK(rig.last_update("ref-a")->warning_only);
        rig.server.send_frame(error_frame(id, 201, "Order rejected - reason: synthetic"));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->state == market::OrderState::Rejected; }));
        CHECK(rig.last_update("ref-a")->message.contains("201"));
    }
    SECTION("a confirmation from an earlier connection is refused, never sent") {
        auto op = rig.place_op(bc, "ref-b");
        op.connection_generation -= 1;
        const auto refused = rig.dispatch(op);
        CHECK_FALSE(refused.sent);
        CHECK(rig.sent("3").size() == 1);
    }
}

TEST_CASE("IB trading is blocked by Read-Only API and by TWS losing its link", "[ib][orders]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    const auto r = rig.dispatch(rig.place_op(bc, "ref-a"));
    REQUIRE(r.sent);

    SECTION("Read-Only API") {
        rig.server.send_frame(error_frame(r.broker_order_id.toInt(), 321,
                                          "Error validating request:-'bN' : cause - The API interface is currently in Read-Only mode."));
        REQUIRE(wait_for([&] { return !rig.router->trading_blocked().isEmpty(); }));
        CHECK(rig.router->trading_blocked().contains("Read-Only"));
        const auto refused = rig.dispatch(rig.place_op(bc, "ref-b"));
        CHECK_FALSE(refused.sent);
        CHECK(rig.sent("3").size() == 1);
    }
    SECTION("1100 blocks; 1102 restores with a new generation") {
        const quint64 gen = rig.router->connection_generation();
        rig.server.send_frame(error_frame(-1, 1100, "Connectivity between IB and TWS has been lost."));
        REQUIRE(wait_for([&] { return !rig.router->trading_blocked().isEmpty(); }));
        rig.server.send_frame(error_frame(-1, 1102, "Connectivity between IB and TWS has been restored - data maintained."));
        REQUIRE(wait_for([&] { return rig.router->trading_blocked().isEmpty(); }));
        CHECK(rig.router->connection_generation() != gen);
        auto stale = rig.place_op(bc, "ref-c");
        stale.connection_generation = gen;
        CHECK_FALSE(rig.dispatch(stale).sent);
    }
}

TEST_CASE("an IB preview uses whatIf and reads the margin answer", "[ib][orders]") {
    OrderRig rig;
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) != "3" || f.value(kWhatIf) != "1") return;
        const int id = f.value(1).toInt();
        if (f.value(kPlaceRef) == "bad") rig.server.send_frame(error_frame(id, 201, "Order rejected - reason: margin"));
        else rig.server.send_frame(open_order_frame(id, rig.client_id, f.value(kPlaceRef), "PreSubmitted", true));
    };
    const auto bc = rig.resolve("TESTA");
    std::optional<market::OrderPreview> p;
    rig.router->preview(rig.place_op(bc, "good").request, [&](market::OrderPreview pv) { p = pv; });
    REQUIRE(wait_for([&] { return p.has_value(); }));
    CHECK(p->ok);
    REQUIRE(p->commission_min);
    CHECK(*p->commission_min == Catch::Approx(1.0));
    CHECK(*p->commission_max == Catch::Approx(1.3));
    CHECK(rig.updates.isEmpty());  // a preview is not an order

    p.reset();
    rig.router->preview(rig.place_op(bc, "bad").request, [&](market::OrderPreview pv) { p = pv; });
    REQUIRE(wait_for([&] { return p.has_value(); }));
    CHECK_FALSE(p->ok);
    CHECK(p->message.contains("201"));
}

TEST_CASE("IB reconciliation reads open and completed orders and the executions", "[ib][orders]") {
    OrderRig rig;
    rig.script = [&](const QList<QByteArray>& f) {
        const QByteArray id = f.value(0);
        if (id == "16") {  // reqAllOpenOrders: ours (id 500) and one placed in TWS (client 0)
            rig.server.send_frame(open_order_frame(500, rig.client_id, "ref-old", "Submitted"));
            rig.server.send_frame(open_order_frame(0, 0, "", "Submitted", false, 7770001));
            rig.server.send_frame({"53", "1"});
        } else if (id == "99") {
            rig.server.send_frame({"102"});
        } else if (id == "7") {
            rig.server.send_frame({"55", "1", f.value(2)});
        }
    };
    std::optional<market::ReconcileResult> res;
    rig.router->reconcile([&](market::ReconcileResult r) { res = r; });
    REQUIRE(wait_for([&] { return res.has_value(); }));
    CHECK(res->ok);
    CHECK(res->sources.size() == 3);
    const auto* mine = rig.last_update("ref-old");
    REQUIRE(mine);
    CHECK(mine->app_owned);
    CHECK(mine->state == market::OrderState::Working);
    CHECK(mine->account == "DU0000001");
    REQUIRE(mine->details);
    CHECK(mine->details->quantity == Catch::Approx(10));
    const auto outside = std::find_if(rig.updates.begin(), rig.updates.end(), [](const auto& u) { return u.perm_ref == "7770001"; });
    REQUIRE(outside != rig.updates.end());
    CHECK_FALSE(outside->app_owned);
    CHECK(outside->handle.order_ref.isEmpty());

    // The next order id is above every id of ours TWS reported.
    const auto r = rig.dispatch(rig.place_op(rig.resolve("TESTA"), "ref-new"));
    REQUIRE(r.sent);
    CHECK(r.broker_order_id.toInt() > 500);
}

TEST_CASE("an IB reconciliation that TWS doesn't finish reports what it read", "[ib][orders]") {
    OrderRig rig;
    rig.router->set_timeouts_ms(10000, 300);
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) == "16") rig.server.send_frame({"53", "1"});
    };
    std::optional<market::ReconcileResult> res;
    rig.router->reconcile([&](market::ReconcileResult r) { res = r; });
    REQUIRE(wait_for([&] { return res.has_value(); }));
    CHECK_FALSE(res->ok);
    CHECK(res->sources.size() == 1);
}
