// SPDX-License-Identifier: Apache-2.0
// SWA tests: IB order routing (docs/ib-alpaca-trading-plan.md, Phase 8 item 3) against a scripted FakeIbServer, and
// the shared outgoing message limit (market::MessageBucket). Synthetic only: made-up accounts, contract ids, symbols
// and prices; no recorded IB traffic.
#include <QDateTime>
#include <QJsonObject>
#include <QUuid>

#include <array>
#include <atomic>
#include <QElapsedTimer>
#include <QNetworkInterface>

#include "ib/ib.hpp"
#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ib/ib_orders.hpp"
#include "market/message_bucket.hpp"
#include "market/symbology.hpp"
#include "store/stores.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"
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

QList<QByteArray> details_frame(int req_id, const QByteArray& symbol, qint64 con_id, const QByteArray& sec_type = "STK") {
    return {"10", num(req_id), symbol, sec_type, "", "0", "", "SMART", "USD", symbol, "MKT", symbol, num(con_id), "0.01", "", "LMT,MKT",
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
    int details_delay_ms{0};  // TWS is slow to describe a contract
    std::function<bool(const QList<QByteArray>&)> contract_script;  // answers a contract request itself (true: handled)

    // `remote`: reach the fake TWS on that (non-loopback) address of this computer, which the app treats as a remote host.
    explicit OrderRig(const QHostAddress& remote = {}) {
        REQUIRE((remote.isNull() ? server.listen() : server.listen_on(remote)));
        server.on_frame = [this](const QList<QByteArray>& f) {
            log.push_back(f);
            const QByteArray id = f.value(0);
            if (id == "9" && contract_script && contract_script(f)) {
                // answered by the test
            } else if (id == "9") {
                const int req = f.value(2).toInt();
                const QByteArray symbol = f.value(4);
                auto answer = [this, req, symbol] {
                    server.send_frame(details_frame(req, symbol, symbol == "COMBO" ? 222 : 111, symbol == "COMBO" ? "BAG" : "STK"));
                    server.send_frame({"52", "1", num(req)});
                };
                if (details_delay_ms > 0) QTimer::singleShot(details_delay_ms, &server, answer);
                else answer();
            } else if (id == "91") {  // the SMART rule: 0.0001 below $1, 0.01 above
                server.send_frame({"93", f.value(1), "2", "0", "0.0001", "1", "0.01"});
            }
            if (script) script(f);
        };
        ib::Config cfg = fast_config(server.port());
        if (!remote.isNull()) {
            cfg.host = remote.toString();
            cfg.allow_remote = true;  // the owner's opt-in: data over a remote link is allowed, trading never is
        }
        client = std::make_unique<ib::IbClient>(cfg, hub);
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
    SECTION("an order is checked again when it is taken from the queue, not only when it was queued") {
        bool valid = true;
        std::optional<bool> w;
        b.push("o4", market::MessageBucket::Orders, [&](bool ok) { w = ok; }, [&] { return valid; });
        CHECK_FALSE(w);  // no token yet: it waits in the queue
        valid = false;   // meanwhile its deadline passed, or trading was blocked
        now += 2000;
        REQUIRE(wait_for([&] { return w.has_value(); }, 2000));
        CHECK_FALSE(*w);
        CHECK_FALSE(written.contains("o4"));  // never written (the waiting normal message n3 may have gone)
        // A dropped order cost no token: the next message goes at once.
        const int before = written.size();
        b.push("n9");
        CHECK(written.size() == before + 1);
        CHECK(written.back() == "n9");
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
    CHECK(ib::IbOrderRouter::map_status("Inactive", 0) == S::Unknown);  // not final: TWS can make the order active again
    CHECK(ib::IbOrderRouter::map_status("Something", 0) == S::Unknown);
    // A completed order's status is text. A rejection says so and why; anything else that filled nothing was cancelled.
    QString reason;
    CHECK(ib::IbOrderRouter::map_completed("Rejected by System:\nCannot have open orders on both sides.", 0, &reason) == S::Rejected);
    CHECK(reason == "Cannot have open orders on both sides.");
    reason.clear();
    CHECK(ib::IbOrderRouter::map_completed("Cancelled by Trader", 0, &reason) == S::Cancelled);
    CHECK(ib::IbOrderRouter::map_completed("Filled Size: 10", 10, &reason) == S::Filled);
    CHECK(ib::IbOrderRouter::map_completed("Rejected by System:\nlate", 4, &reason) == S::Filled);  // fills count, as before
    CHECK(reason.isEmpty());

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
    CHECK(rig.last_update("ref-a")->client_id == QString::number(rig.client_id));  // the client IB says placed it
    CHECK(rig.router->client_id() == QString::number(rig.client_id));  // what the order service records with each op
    REQUIRE(rig.last_update("ref-a")->remaining);
    CHECK(*rig.last_update("ref-a")->remaining == Catch::Approx(6));  // IB's own figure, journaled for diagnosis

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
        // 201 after IB reported on the order is also how it refuses a modify: a refusal, not the order's end.
        rig.server.send_frame(error_frame(id, 201, "Order rejected - reason: synthetic"));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->message.contains("201"); }));
        CHECK(rig.last_update("ref-a")->warning_only);
        CHECK(rig.last_update("ref-a")->change_refused);
        CHECK(rig.last_update("ref-a")->state != market::OrderState::Rejected);
    }
    SECTION("a confirmation from an earlier connection is refused, never sent") {
        auto op = rig.place_op(bc, "ref-b");
        op.connection_generation -= 1;
        const auto refused = rig.dispatch(op);
        CHECK_FALSE(refused.sent);
        CHECK(rig.sent("3").size() == 1);
    }
}

TEST_CASE("IB stop and stop-limit orders go out as STP and STP LMT with the stop in auxPrice, and read back", "[ib][orders][stop]") {
    OrderRig rig;
    const auto caps = rig.router->capabilities();
    CHECK(caps.order_types.contains(market::OrderType::Stop));
    CHECK(caps.order_types.contains(market::OrderType::StopLimit));
    const auto bc = rig.resolve("TESTA");

    auto stop = rig.place_op(bc, "ref-s");
    stop.request.type = market::OrderType::Stop;
    stop.request.limit_price = kNaN;
    stop.request.stop_price = 1.45;
    REQUIRE(rig.dispatch(stop).sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 1; }));
    const auto p1 = rig.sent("3").back();
    CHECK(p1.value(18) == "STP");
    CHECK(p1.value(19).isEmpty());  // no limit price
    CHECK(p1.value(20) == "1.45");

    auto sl = rig.place_op(bc, "ref-t");
    sl.request.type = market::OrderType::StopLimit;
    sl.request.limit_price = 1.4;
    sl.request.stop_price = 1.45;
    const auto r = rig.dispatch(sl);
    REQUIRE(r.sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 2; }));  // the server reads it a moment later
    const auto p2 = rig.sent("3").back();
    CHECK(p2.value(18) == "STP LMT");
    CHECK(p2.value(19) == "1.4");
    CHECK(p2.value(20) == "1.45");

    // TWS's openOrder for it: the type and both prices come back in the details.
    auto f = open_order_frame(r.broker_order_id.toInt(), rig.client_id, "ref-t", "Submitted");
    f[15] = "STP LMT";
    f[16] = "1.4";
    f[17] = "1.45";
    rig.server.send_frame(f);
    REQUIRE(wait_for([&] { return rig.last_update("ref-t") && rig.last_update("ref-t")->details.has_value(); }));
    const auto& d = *rig.last_update("ref-t")->details;
    CHECK(d.type == market::OrderType::StopLimit);
    CHECK(d.limit_price == Catch::Approx(1.4));
    CHECK(d.stop_price == Catch::Approx(1.45));

    // A plain STP: the stop comes back, and whatever TWS puts in lmtPrice isn't read as a limit.
    auto g = open_order_frame(r.broker_order_id.toInt(), rig.client_id, "ref-s", "Submitted");
    g[15] = "STP";
    g[16] = "1.5";
    g[17] = "1.45";
    rig.server.send_frame(g);
    REQUIRE(wait_for([&] { return rig.last_update("ref-s") && rig.last_update("ref-s")->details.has_value(); }));
    const auto& sd = *rig.last_update("ref-s")->details;
    CHECK(sd.type == market::OrderType::Stop);
    CHECK(std::isnan(sd.limit_price));
    CHECK(sd.stop_price == Catch::Approx(1.45));

    // A MKT (an option bracket's market entry, working while it waits for an offer): TWS's 0 in lmtPrice isn't a limit.
    auto m = open_order_frame(r.broker_order_id.toInt(), rig.client_id, "ref-m", "Submitted");
    m[15] = "MKT";
    m[16] = "0";
    rig.server.send_frame(m);
    REQUIRE(wait_for([&] { return rig.last_update("ref-m") && rig.last_update("ref-m")->details.has_value(); }));
    const auto& md = *rig.last_update("ref-m")->details;
    CHECK(md.type == market::OrderType::Market);
    CHECK(std::isnan(md.limit_price));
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

TEST_CASE("a whatIf answer in two frames is answered with the margins of the second", "[ib][orders][preview]") {
    // IB's first frame of a whatIf answer: the status and any warning, with no margins and no commission currency.
    constexpr const char* kMargins[] = {"1033147.92", "115.03", "104.57", "114.01", "1033261.93"};
    auto without_margins = [&](QList<QByteArray> f) {
        for (auto& field : f)
            for (const char* m : kMargins)
                if (field == m) field = "";
        if (const int at = f.indexOf("1.3"); at >= 0) f[at + 1] = "";  // the commission currency follows the commissions
        return f;
    };
    OrderRig rig;
    rig.router->set_margin_wait_ms(300);
    bool second_frame = false;
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) != "3" || f.value(kWhatIf) != "1") return;
        const auto full = open_order_frame(f.value(1).toInt(), rig.client_id, f.value(kPlaceRef), "PreSubmitted", true);
        rig.server.send_frame(without_margins(full));
        if (second_frame) rig.server.send_frame(full);
    };
    const auto bc = rig.resolve("TESTA");

    SECTION("the frame with the margins that follows is the answer, given once") {
        second_frame = true;
        int answers = 0;
        std::optional<market::OrderPreview> p;
        rig.router->preview(rig.place_op(bc, "two").request, [&](market::OrderPreview x) {
            ++answers;
            p = x;
        });
        REQUIRE(wait_for([&] { return p.has_value(); }));
        CHECK(p->ok);
        CHECK(p->init_margin_change.has_value());
        REQUIRE(p->commission_min);
        CHECK(*p->commission_min == Catch::Approx(1.0));
        swa_test::spin(500);  // past the wait: no second answer
        CHECK(answers == 1);
    }

    SECTION("with no frame after the first, it is answered after the wait, without margins") {
        std::optional<market::OrderPreview> p;
        rig.router->preview(rig.place_op(bc, "one").request, [&](market::OrderPreview x) { p = x; });
        REQUIRE(wait_for([&] { return p.has_value(); }));
        CHECK(p->ok);
        CHECK_FALSE(p->init_margin_change.has_value());
        REQUIRE(p->commission_min);  // what TWS sent is kept
        CHECK(*p->commission_min == Catch::Approx(1.0));
    }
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

TEST_CASE("an error never ends an order IB has already reported on, unless IB says it was rejected", "[ib][orders][errors]") {
    using S = market::OrderState;
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    const auto a = rig.dispatch(rig.place_op(bc, "ref-a"));
    const auto b = rig.dispatch(rig.place_op(bc, "ref-b"));
    REQUIRE((a.sent && b.sent));
    const int ida = a.broker_order_id.toInt(), idb = b.broker_order_id.toInt();
    rig.server.send_frame(status_frame(ida, "Submitted", 0, rig.client_id));  // IB reports on a; nothing yet on b
    REQUIRE(wait_for([&] { return rig.last_update("ref-a") != nullptr; }));

    SECTION("a held order (404) is a warning on a working order") {
        rig.server.send_frame(error_frame(ida, 404, "Order held while securities are located."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->source == "error"; }));
        const auto* u = rig.last_update("ref-a");
        CHECK(u->warning_only);
        CHECK(u->change_refused);
        CHECK(u->state != S::Rejected);
    }
    SECTION("a refused cancel or modify is a refusal, not a rejection") {
        rig.server.send_frame(error_frame(ida, 161, "Cancel attempted when order is not in a cancellable state."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->source == "error"; }));
        CHECK(rig.last_update("ref-a")->warning_only);
        CHECK(rig.last_update("ref-a")->change_refused);
        rig.server.send_frame(error_frame(ida, 110, "The price does not conform to the minimum price variation."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->message.contains("110"); }));
        CHECK(rig.last_update("ref-a")->warning_only);
        CHECK(rig.last_update("ref-a")->state != S::Rejected);
    }
    SECTION("an attribute warning is only a warning") {
        rig.server.send_frame(error_frame(ida, 10349, "Order TIF was set to DAY."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->source == "error"; }));
        CHECK(rig.last_update("ref-a")->warning_only);
        CHECK_FALSE(rig.last_update("ref-a")->change_refused);
    }
    SECTION("201 after the acknowledgement only refuses a change; the order's status decides if it ended") {
        rig.server.send_frame(error_frame(ida, 201, "Order rejected - reason: synthetic"));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->source == "error"; }));
        CHECK(rig.last_update("ref-a")->warning_only);
        CHECK(rig.last_update("ref-a")->change_refused);
        CHECK(rig.last_update("ref-a")->state != S::Rejected);
    }
    SECTION("201 before IB reported on the order is a rejection") {
        rig.server.send_frame(error_frame(idb, 201, "Order rejected - reason: synthetic"));
        REQUIRE(wait_for([&] { return rig.last_update("ref-b") != nullptr; }));
        CHECK(rig.last_update("ref-b")->state == S::Rejected);
        CHECK_FALSE(rig.last_update("ref-b")->warning_only);
    }
    SECTION("only a known refusal is certain: 161 and a modify refusal are; 201 and an unclassified error are not") {
        rig.server.send_frame(error_frame(ida, 404, "Order held while securities are located."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->source == "error"; }));
        CHECK(rig.last_update("ref-a")->change_refused);
        CHECK_FALSE(rig.last_update("ref-a")->refusal_certain);
        // A 201 after the acknowledgement can come from a later check, not the modify: an amend may still land.
        rig.server.send_frame(error_frame(ida, 201, "Order rejected - reason: synthetic"));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->message.contains("201"); }));
        CHECK(rig.last_update("ref-a")->change_refused);
        CHECK_FALSE(rig.last_update("ref-a")->refusal_certain);
        rig.server.send_frame(error_frame(ida, 105, "Order being modified does not match original order."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->message.contains("105"); }));
        CHECK(rig.last_update("ref-a")->refusal_certain);
        rig.server.send_frame(error_frame(ida, 161, "Cancel attempted when order is not in a cancellable state."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->message.contains("161"); }));
        CHECK(rig.last_update("ref-a")->refusal_certain);
    }
    SECTION("a refused cancel names the cancel") {
        rig.server.send_frame(error_frame(ida, 161, "Cancel attempted when order is not in a cancellable state."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->source == "error"; }));
        CHECK(rig.last_update("ref-a")->refused == market::OrderUpdate::Refused::Cancel);
    }
    SECTION("an unclassified error before IB reported on the order is Unknown, not a rejection") {
        rig.server.send_frame(error_frame(idb, 404, "Order held while securities are located."));
        REQUIRE(wait_for([&] { return rig.last_update("ref-b") != nullptr; }));
        CHECK(rig.last_update("ref-b")->state == S::Unknown);  // it may be held or working: the app asks, the owner can't resubmit
        CHECK_FALSE(rig.last_update("ref-b")->warning_only);
        CHECK(rig.last_update("ref-b")->message.contains("404"));
    }
    SECTION("Inactive is Unknown, with the status kept") {
        rig.server.send_frame(status_frame(ida, "Inactive", 0, rig.client_id));
        REQUIRE(wait_for([&] { return rig.last_update("ref-a")->broker_status == "Inactive"; }));
        CHECK(rig.last_update("ref-a")->state == S::Unknown);
    }
}

TEST_CASE("order ids are forgotten when the connection is lost", "[ib][orders][errors]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    const auto a = rig.dispatch(rig.place_op(bc, "ref-a"));
    REQUIRE(a.sent);
    rig.server.send_frame(status_frame(a.broker_order_id.toInt(), "Submitted", 0, rig.client_id));
    REQUIRE(wait_for([&] { return rig.last_update("ref-a") != nullptr; }));
    const int connections = rig.server.connections;
    rig.server.drop();
    REQUIRE(wait_for([&] { return rig.server.connections == connections + 1 && rig.client->connected(); }));
    const int before = rig.updates.size();
    // The new connection's ids start again; an error about the old id is nobody's order now.
    rig.server.send_frame(error_frame(a.broker_order_id.toInt(), 201, "Order rejected - reason: synthetic"));
    swa_test::spin(200);
    CHECK(rig.updates.size() == before);
}

TEST_CASE("an order that waited too long for its contract is refused, not sent late", "[ib][orders]") {
    OrderRig rig;
    rig.router->set_dispatch_max_age_ms(100);
    rig.details_delay_ms = 400;  // IbContracts has no timeout: TWS is slow to describe the contract
    market::BrokerContract bc;   // not resolved by this router yet (an order from the journal after a restart)
    bc.ref = "111";
    bc.tradable = true;
    bc.standard = true;
    bc.multiplier = 1;
    const auto r = rig.dispatch(rig.place_op(bc, "ref-a"));
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("too long"));
    swa_test::spin(100);
    CHECK(rig.sent("3").isEmpty());  // nothing was written
}

TEST_CASE("an op carries its deadline: the router answers by then and never writes after it", "[ib][orders][deadline]") {
    OrderRig rig;
    market::BrokerContract uncached;  // an order from the journal after a restart: this router hasn't resolved it
    uncached.ref = "111";
    uncached.tradable = true;
    uncached.standard = true;
    uncached.multiplier = 1;
    const auto in_ms = [](int ms) { return QDateTime::currentMSecsSinceEpoch() + ms; };

    SECTION("a slow contract lookup is answered 'not sent' at the deadline, and its late answer writes nothing") {
        rig.details_delay_ms = 600;  // IbContracts has no timeout of its own
        auto op = rig.place_op(uncached, "ref-a");
        op.deadline = in_ms(150);
        QElapsedTimer t;
        t.start();
        const auto r = rig.dispatch(op);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("too long"));
        CHECK(t.elapsed() < 500);  // answered at the deadline, not when the lookup finally returns
        swa_test::spin(800);       // the lookup answers; the op is dead
        CHECK(rig.sent("3").isEmpty());
    }
    SECTION("a modify of an order from the journal waits for the lookup only until the deadline") {
        rig.details_delay_ms = 600;
        auto op = rig.place_op(uncached, "ref-a");
        op.kind = market::OrderOp::Amend;
        op.broker_order_id = "150";
        op.deadline = in_ms(150);
        const auto r = rig.dispatch(op);
        CHECK_FALSE(r.sent);
        swa_test::spin(800);
        CHECK(rig.sent("3").isEmpty());
    }
    SECTION("an op already past its deadline is not written, even with the contract cached") {
        const auto bc = rig.resolve("TESTA");
        auto op = rig.place_op(bc, "ref-a");
        op.deadline = in_ms(-5);
        const auto r = rig.dispatch(op);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("too long"));
        swa_test::spin(100);
        CHECK(rig.sent("3").isEmpty());
    }
    SECTION("an op inside its deadline is written") {
        const auto bc = rig.resolve("TESTA");
        auto op = rig.place_op(bc, "ref-a");
        op.deadline = in_ms(5000);
        CHECK(rig.dispatch(op).sent);
        CHECK(rig.sent("3").size() == 1);
    }
    SECTION("TWS losing its link to IB (1100) while the op waits for its contract blocks the write") {
        rig.details_delay_ms = 400;
        auto op = rig.place_op(uncached, "ref-a");
        op.deadline = in_ms(5000);
        std::optional<market::DispatchResult> r;
        rig.router->dispatch(op, [&](market::DispatchResult d) { r = d; });
        rig.server.send_frame(error_frame(-1, 1100, "Connectivity between IB and TWS has been lost."));  // no new generation
        REQUIRE(wait_for([&] { return r.has_value(); }));
        CHECK_FALSE(r->sent);
        CHECK(r->message.contains("lost its connection"));
        swa_test::spin(100);
        CHECK(rig.sent("3").isEmpty());
    }
    SECTION("a cancel needs no contract lookup, so a slow one can't delay it") {
        rig.details_delay_ms = 600;
        auto op = rig.place_op(uncached, "ref-a");
        op.kind = market::OrderOp::Cancel;
        op.broker_order_id = "150";
        op.deadline = in_ms(5000);
        QElapsedTimer t;
        t.start();
        const auto r = rig.dispatch(op);
        CHECK(r.sent);
        CHECK(t.elapsed() < 500);
        CHECK(rig.sent("9").isEmpty());  // no contract request
        REQUIRE(rig.sent("4").size() == 1);
        CHECK(rig.sent("4").front().value(2) == "150");
    }
}

TEST_CASE("a preview that can't be encoded still answers", "[ib][orders]") {
    OrderRig rig;
    market::BrokerContract bc;
    bc.ref = "222";  // the fake TWS describes "COMBO" as a BAG: no single-leg order can be encoded for it
    bc.tradable = true;
    bc.standard = true;
    bc.multiplier = 1;
    auto req = rig.place_op(bc, "ref-c").request;
    req.instrument.code = "COMBO";
    std::optional<market::OrderPreview> p;
    rig.router->preview(req, [&](market::OrderPreview pv) { p = pv; });
    REQUIRE(wait_for([&] { return p.has_value(); }));
    CHECK_FALSE(p->ok);
    CHECK_FALSE(p->message.isEmpty());
}

TEST_CASE("a heartbeat goes out ahead of a backlog of requests and its wait starts when it is written", "[ib][orders]") {
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    server.answer_heartbeat = true;
    hub::DataHub hub;
    ib::Config cfg = fast_config(server.port());
    cfg.heartbeat_ms = 150;
    cfg.heartbeat_timeout_ms = 400;
    cfg.messages_per_second = 2;  // a backlog of 40 requests is 20 s of waiting
    ib::IbClient client(cfg, hub);
    client.start();
    REQUIRE(wait_for([&] { return client.connected(); }));
    client.post([](ibproto::Connection& c) {
        for (int i = 0; i < 40; ++i) c.send(ibproto::encode_req_market_rule(i + 1));
    });
    REQUIRE(wait_for([&] { return server.heartbeats >= 2; }, 4000));
    CHECK(client.connections() == 1);  // a heartbeat that waited in the queue would have timed out and reconnected
    client.stop();
}

// ================================================================ Phase 8 item 9 gaps
namespace {

// Answers a reconciliation completely: the open orders it is given, then the ends of the three lists.
void answer_reconcile(OrderRig& rig, const QList<QByteArray>& f, const QList<QList<QByteArray>>& open_orders = {}) {
    const QByteArray id = f.value(0);
    if (id == "16") {
        for (const auto& o : open_orders) rig.server.send_frame(o);
        rig.server.send_frame({"53", "1"});
    } else if (id == "99") {
        rig.server.send_frame({"102"});
    } else if (id == "7") {
        rig.server.send_frame({"55", "1", f.value(2)});
    }
}

// An address of this computer that the app doesn't treat as this computer (the way to test a "remote" connection).
std::optional<QHostAddress> lan_address() {
    for (const auto& ni : QNetworkInterface::allInterfaces()) {
        const auto flags = ni.flags();
        if (!(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning) || (flags & QNetworkInterface::IsLoopBack)) continue;
        for (const auto& e : ni.addressEntries()) {
            const auto a = e.ip();
            if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLinkLocal() && !ib::is_loopback(a.toString())) return a;
        }
    }
    return std::nullopt;
}

// OrderRig with an OrderService over its router, on the rig's own user database. The fake TWS answers every
// reconciliation (nothing open) unless the test scripts something else.
struct SvcRig : OrderRig {
    std::unique_ptr<swa::orders::OrderJournal> journal;
    std::unique_ptr<swa::orders::OrderService> svc;
    QList<QList<QByteArray>> open_orders;  // what the fake TWS lists when a reconcile asks for the open orders

    // `seed` writes to the journal before the service loads it (an order from an earlier run of the app).
    // `open` is what TWS lists from the first reconcile on (the one the service starts with).
    explicit SvcRig(const QHostAddress& remote = {}, const std::function<void(swa::orders::OrderJournal&)>& seed = {},
                    QList<QList<QByteArray>> open = {})
        : OrderRig(remote), open_orders(std::move(open)) {
        script = [this](const QList<QByteArray>& f) { answer_reconcile(*this, f, open_orders); };
        journal = std::make_unique<swa::orders::OrderJournal>(*stores.user);
        if (seed) {
            seed(*journal);
            journal->flush();
        }
        svc = std::make_unique<swa::orders::OrderService>(hub, *journal, stores.user.get());
        svc->add_router(router.get());
        svc->set_account_enabled("ib", "DU0000001", true);
        REQUIRE(wait_for([this] { return svc->paper_of("ib", "DU0000001") == market::PaperFlag::Paper; }));
    }
    ~SvcRig() { svc.reset(); }
    // A limit buy of TESTA the ticket would hand to the service.
    swa::orders::Draft draft(const market::BrokerContract& bc, const QString& ref = {}) {
        swa::orders::Draft d;
        d.request = place_op(bc, ref).request;
        return d;
    }
    bool has_issue(const QVector<swa::orders::Issue>& list, const QString& code, swa::orders::Issue::Level level) const {
        for (const auto& i : list)
            if (i.code == code && i.level == level) return true;
        return false;
    }
};

QList<QByteArray> option_details_frame(int req_id, const QByteArray& local, qint64 con_id, qint64 under_con_id = 1000) {
    const auto occ = market::symbology::parse_occ(QString::fromLatin1(local));
    if (!occ) return {};  // the test then fails on the contract it expected
    const QByteArray root = occ->root.toLatin1();
    return {"10", num(req_id), root, "OPT", occ->expiry.toString("yyyyMMdd").toLatin1(), QByteArray::number(occ->strike, 'g', 12),
            QByteArray(1, occ->right.toLatin1()), "SMART", "USD", local, root, root, num(con_id), "0.01", "100", "LMT,MKT",
            "SMART,CBOE", "1", num(under_con_id), "Synthetic Inc", "", occ->expiry.toString("yyyyMM").toLatin1(), "", "", "", "US/Eastern",
            "tradinghours", "liquid", "", "0", "0", "0", root, "STK", "32,32", "", "", "1", "1", "1"};
}

}  // namespace

TEST_CASE("the order id floor is raised above every id seen again after a reconnect", "[ib][orders][errors]") {
    OrderRig rig;
    int open_id = 500;
    rig.script = [&](const QList<QByteArray>& f) {
        answer_reconcile(rig, f, {open_order_frame(open_id, rig.client_id, "ref-old", "Submitted")});
    };
    auto reconcile = [&] {
        std::optional<market::ReconcileResult> res;
        rig.router->reconcile([&](market::ReconcileResult r) { res = r; });
        REQUIRE(wait_for([&] { return res.has_value(); }));
        CHECK(res->ok);
    };
    const auto bc = rig.resolve("TESTA");
    reconcile();
    const auto first = rig.dispatch(rig.place_op(bc, "ref-a"));
    REQUIRE(first.sent);
    CHECK(first.broker_order_id.toInt() > 500);  // raised on the first connection (the existing single-connection rule)

    // TWS comes back and numbers from its own count again (nextValidId is 100): the floor must be built up again from
    // what this connection reports, or a new order would reuse an id that belongs to an order TWS still has.
    const int connections = rig.server.connections;
    rig.server.first_valid_id = 100;
    rig.server.drop();
    REQUIRE(wait_for([&] { return rig.server.connections == connections + 1 && rig.client->connected(); }));
    const quint64 connections_seen = rig.router->connection_generation() >> 16;  // IbClient: connections in the high bits
    CHECK(connections_seen >= 2);

    SECTION("from the open orders a reconciliation reads") {
        open_id = 510;
        reconcile();
        const auto r = rig.dispatch(rig.place_op(bc, "ref-b"));
        REQUIRE(r.sent);
        CHECK(r.broker_order_id.toInt() > 510);
    }
    SECTION("from an order status TWS sends") {
        const int before = rig.updates.size();
        rig.server.send_frame(status_frame(520, "Submitted", 0, rig.client_id));
        REQUIRE(wait_for([&] { return rig.updates.size() > before; }));
        const auto r = rig.dispatch(rig.place_op(bc, "ref-b"));
        REQUIRE(r.sent);
        CHECK(r.broker_order_id.toInt() > 520);
    }
    SECTION("another client's ids raise it too: a new id must exceed every id IB reports") {
        const int before = rig.updates.size();
        rig.server.send_frame(status_frame(900, "Submitted", 0, rig.client_id + 1));
        REQUIRE(wait_for([&] { return rig.updates.size() > before; }));
        const auto r = rig.dispatch(rig.place_op(bc, "ref-b"));
        REQUIRE(r.sent);
        CHECK(r.broker_order_id.toInt() > 900);
    }
}

TEST_CASE("a remote IB connection refuses every order, at the router and in the order service", "[ib][orders][remote]") {
    const auto lan = lan_address();
    if (!lan) SKIP("this computer has no address besides loopback to treat as a remote host");
    const QString ref = "ref-seed";
    // An order of the app's from an earlier run (placed when the connection was local), so amend and cancel can be tried too.
    auto seed = [&](swa::orders::OrderJournal& j) {
        market::OrderOp op;
        op.op_id = "op-seed";
        op.kind = market::OrderOp::Place;
        op.profile = "ib";
        op.account = "DU0000001";
        op.paper = market::PaperFlag::Paper;
        op.request.broker = "ib";
        op.request.account = "DU0000001";
        op.request.instrument.id = 1;  // a journal order always names its instrument (the store's id)
        op.request.instrument.code = "TESTA";
        op.request.contract.ref = "111";
        op.request.contract.tradable = true;
        op.request.contract.standard = true;
        op.request.contract.multiplier = 1;
        op.request.side = market::Side::Buy;
        op.request.quantity = 10;
        op.request.type = market::OrderType::Limit;
        op.request.limit_price = 1.5;
        op.request.order_ref = ref;
        REQUIRE(j.record_op(op, QDateTime::currentMSecsSinceEpoch()));
        j.mark_dispatched("op-seed", QDateTime::currentMSecsSinceEpoch(), "700");
    };
    SvcRig rig(*lan, seed);
    CHECK(rig.client->connected());
    CHECK_FALSE(rig.client->trading_allowed());
    const auto bc = rig.resolve("TESTA");  // data requests still work on a remote connection
    CHECK(bc.tradable);
    const QString why = rig.router->trading_blocked();
    CHECK(why.contains("remote connection"));

    SECTION("the router refuses to dispatch or preview anything") {
        for (auto kind : {market::OrderOp::Place, market::OrderOp::Amend, market::OrderOp::Cancel}) {
            auto op = rig.place_op(bc, "ref-x");
            op.kind = kind;
            op.broker_order_id = "700";
            const auto r = rig.dispatch(op);
            CHECK_FALSE(r.sent);
            CHECK(r.message.contains("remote connection"));
        }
        std::optional<market::OrderPreview> p;
        rig.router->preview(rig.place_op(bc, "ref-x").request, [&](market::OrderPreview x) { p = x; });
        REQUIRE(wait_for([&] { return p.has_value(); }));
        CHECK_FALSE(p->ok);
        CHECK(p->message.contains("remote connection"));
    }
    SECTION("the order service refuses a new order, a forged confirmation and a preview") {
        const auto d = rig.draft(bc, "ref-new");
        const auto list = rig.svc->validate(d);
        REQUIRE(rig.has_issue(list, "broker.blocked", swa::orders::Issue::Refusal));
        CHECK(swa::orders::blocks(list, {}));
        QVector<swa::orders::Issue> why_not;
        CHECK_FALSE(rig.svc->confirm(d, {}, &why_not));
        CHECK(rig.has_issue(why_not, "broker.blocked", swa::orders::Issue::Refusal));
        // A confirmation made some other way (say, before the link was classified) is stopped by the check at dispatch.
        swa::orders::Confirmation forged;
        forged.draft = d;
        forged.hash = swa::orders::payload_hash(d.kind, d.request, {});
        forged.generation = rig.router->connection_generation();
        forged.account = "DU0000001";
        forged.paper = market::PaperFlag::Paper;
        forged.expires_at = QDateTime::currentMSecsSinceEpoch() + 30000;
        const auto sent = rig.svc->submit(forged);
        CHECK_FALSE(sent.sent);
        CHECK(sent.message.contains("Nothing was transmitted"));
        std::optional<market::OrderPreview> p;
        rig.svc->preview(d.request, [&](market::OrderPreview x) { p = x; });
        REQUIRE(p);
        CHECK_FALSE(p->ok);
        CHECK(p->message.contains("remote connection"));
    }
    SECTION("the order service refuses to amend or cancel an order of the app's") {
        // The journal's order is Unknown after a restart; the broker's report makes it Working.
        market::OrderUpdate u;
        u.handle = {"ib", ref, "700"};
        u.state = market::OrderState::Working;
        u.account = "DU0000001";
        u.app_owned = true;
        u.source = "order_status";
        rig.hub.publish(market::OrdersTopic{"ib"}, u);
        REQUIRE(wait_for([&] {
            const auto* o = rig.svc->order(ref);
            return o && o->state == market::OrderState::Working;
        }));
        const auto amend = rig.svc->amend_draft(ref, 20, 1.55);
        REQUIRE(amend);
        CHECK(rig.has_issue(rig.svc->validate(*amend), "broker.blocked", swa::orders::Issue::Refusal));
        CHECK_FALSE(rig.svc->confirm(*amend, {}));
        const auto cancelled = rig.svc->cancel(ref);
        CHECK_FALSE(cancelled.sent);
        CHECK(rig.has_issue(cancelled.issues, "broker.blocked", swa::orders::Issue::Refusal));
        CHECK(rig.svc->cancel_all_working("ib", "DU0000001").isEmpty());
        CHECK(rig.svc->order(ref)->state == market::OrderState::Working);  // untouched
    }
    // Whatever the section, nothing order-shaped reached the socket.
    CHECK(rig.sent("3").isEmpty());
    CHECK(rig.sent("4").isEmpty());
}

TEST_CASE("TWS regaining its link to IB (1101, 1102) makes the order service reconcile; losing it (1100) doesn't", "[ib][orders][errors]") {
    SvcRig rig;
    // The reconciliation every connection gets once.
    REQUIRE(wait_for([&] { return rig.sent("16").size() >= 1 && rig.svc->last_reconcile("ib") > 0; }));
    int requests = rig.sent("16").size();
    Millis reconciled = rig.svc->last_reconcile("ib");
    const quint64 gen = rig.router->connection_generation();

    rig.server.send_frame(error_frame(-1, 1100, "Connectivity between IB and TWS has been lost."));
    REQUIRE(wait_for([&] { return !rig.router->trading_blocked().isEmpty(); }));
    CHECK(rig.router->connection_generation() == gen);
    // Nothing to wait for: the same connection generation has been reconciled already.
    swa_test::spin(150);
    CHECK(rig.sent("16").size() == requests);

    SECTION("1102: restored, data maintained") {
        rig.server.send_frame(error_frame(-1, 1102, "Connectivity between IB and TWS has been restored - data maintained."));
    }
    SECTION("1101: restored, data lost") {
        rig.server.send_frame(error_frame(-1, 1101, "Connectivity between IB and TWS has been restored - data lost."));
    }
    REQUIRE(wait_for([&] { return rig.sent("16").size() == requests + 1; }));
    CHECK(rig.router->connection_generation() != gen);
    CHECK(rig.router->trading_blocked().isEmpty());
    // ... and the service took the answer: that reconciliation completed, not just started.
    REQUIRE(wait_for([&] { return rig.svc->last_reconcile("ib") > reconciled; }));
    CHECK(rig.sent("16").size() == requests + 1);  // once, not once per republished status
}

TEST_CASE("an option contract from Alpaca resolves through IB's contract cache by its OCC local symbol", "[ib][orders][contracts]") {
    OrderRig rig;
    const QDate expiry(2027, 1, 15);
    const QString compact = market::symbology::occ_compact({"TESTA", expiry, 'C', 100.0});
    const QByteArray padded = market::symbology::occ_padded({"TESTA", expiry, 'C', 100.0}).toLatin1();
    rig.contract_script = [&](const QList<QByteArray>& f) {
        if (f.value(5) != "OPT") return false;  // stocks are answered by the rig
        const int req = f.value(2).toInt();
        rig.server.send_frame(option_details_frame(req, f.value(13), 7001));
        rig.server.send_frame({"52", "1", num(req)});
        return true;
    };
    // What Alpaca's contracts endpoint gives for this option (its own id, name and venue code), never seen by IB.
    auto from_alpaca = [&](const QString& code, InstrumentId id) {
        Instrument in;
        in.id = id;
        in.code = code;
        in.name = code + " Synthetic Call";
        in.kind = InstrumentKind::Option;
        in.exchange = "USOPT";
        in.expiry = expiry;
        in.strike = 100;
        in.right = QChar('C');
        in.multiplier = 100;
        in.option_root = "TESTA";
        return in;
    };
    auto resolve = [&](const Instrument& in) {
        std::optional<market::BrokerContract> got;
        rig.router->resolve(in, [&](market::BrokerContract bc) { got = bc; });
        REQUIRE(wait_for([&] { return got.has_value(); }));
        return *got;
    };

    const auto bc = resolve(from_alpaca(compact, 41));
    CHECK(bc.tradable);
    CHECK(bc.standard);
    CHECK(bc.ref == "7001");
    CHECK(bc.multiplier == 100);
    CHECK(bc.ladder.tiers.size() == 2);
    // IB was asked once, for an option, by the padded OCC symbol as its local symbol, on SMART.
    REQUIRE(rig.sent("9").size() == 1);
    const auto asked = rig.sent("9").front();
    CHECK(asked.value(5) == "OPT");
    CHECK(asked.value(13) == padded);
    CHECK(asked.value(10) == "SMART");
    const auto stored = rig.stores.user->broker_contract("ib", compact);
    REQUIRE(stored);
    CHECK(stored->detail.value("conId").toDouble() == 7001);

    SECTION("the same contract from another Alpaca row comes from the cache, with no request") {
        const auto again = resolve(from_alpaca(compact, 42));
        CHECK(again.ref == "7001");
        CHECK(again.tradable);
        CHECK(again.standard);
        CHECK(rig.sent("9").size() == 1);
    }
    SECTION("a contract IB's own chain already cached is found the same way") {
        const QString other = market::symbology::occ_compact({"TESTA", expiry, 'C', 105.0});
        ibproto::Contract c;
        c.con_id = 7002;
        c.symbol = "TESTA";
        c.sec_type = "OPT";
        c.last_trade_or_month = "20270115";
        c.strike = 105;
        c.right = "C";
        c.multiplier = "100";
        c.exchange = "SMART";
        c.currency = "USD";
        c.local_symbol = QString::fromLatin1(market::symbology::occ_padded({"TESTA", expiry, 'C', 105.0}).toLatin1());
        c.trading_class = "TESTA";
        ib::ResolvedContract rc;
        rc.contract = c;
        rc.min_tick = 0.01;
        rc.market_rule_ids = "32,32";
        rc.valid_exchanges = "SMART,CBOE";
        rc.under_con_id = 1000;
        auto in = from_alpaca(other, 43);
        in.strike = 105;
        rig.cache.put(ib::IbContracts::to_row(in, rc));
        const auto hit = resolve(in);
        CHECK(hit.ref == "7002");
        CHECK(hit.tradable);
        CHECK(hit.standard);
        CHECK(hit.multiplier == 100);
        CHECK(rig.sent("9").size() == 1);  // still only the first section's request
        // An Alpaca code IB can't be asked for is refused, not guessed.
        auto junk = from_alpaca("NOT-AN-OCC-CODE", 44);
        const auto none = resolve(junk);
        CHECK_FALSE(none.tradable);
        CHECK(none.ref.isEmpty());
        CHECK_FALSE(none.message.isEmpty());
    }
}

TEST_CASE("a whatIf answer with DBL_MAX fields has no margin or equity, and the preview still succeeds", "[ib][orders][preview]") {
    constexpr const char* kDblMax = "1.7976931348623157E308";
    SvcRig rig;
    int replaced = 0;
    rig.script = [&](const QList<QByteArray>& f) {
        answer_reconcile(rig, f);
        if (f.value(0) != "3" || f.value(kWhatIf) != "1") return;
        auto frame = open_order_frame(f.value(1).toInt(), rig.client_id, f.value(kPlaceRef), "PreSubmitted", true);
        // Outside hours TWS fills the margin figures with DBL_MAX: the before/change/after values of the whatIf frame.
        replaced = 0;
        for (auto& field : frame)
            if (field == "1033147.92" || field == "115.03" || field == "104.57" || field == "114.01" || field == "1033261.93") {
                field = kDblMax;
                ++replaced;
            }
        rig.server.send_frame(frame);
    };
    const auto bc = rig.resolve("TESTA");
    std::optional<market::OrderPreview> p;
    rig.router->preview(rig.place_op(bc, "pv").request, [&](market::OrderPreview x) { p = x; });
    REQUIRE(wait_for([&] { return p.has_value(); }));
    CHECK(replaced == 7);  // the margin figures of the layout this fixture was written against
    CHECK(p->ok);
    CHECK_FALSE(p->init_margin_change.has_value());
    CHECK_FALSE(p->maint_margin_change.has_value());
    CHECK_FALSE(p->equity_with_loan.has_value());
    REQUIRE(p->commission_min);  // what was real is kept
    CHECK(*p->commission_min == Catch::Approx(1.0));
    CHECK(*p->commission_max == Catch::Approx(1.3));

    // Through the order service as the ticket asks, and a preview is never an order.
    std::optional<market::OrderPreview> via;
    rig.svc->preview(rig.place_op(bc, "pv2").request, [&](market::OrderPreview x) { via = x; });
    REQUIRE(wait_for([&] { return via.has_value(); }));
    CHECK(via->ok);
    CHECK_FALSE(via->init_margin_change.has_value());
    CHECK_FALSE(via->equity_with_loan.has_value());
    CHECK(rig.svc->orders().empty());
    CHECK(rig.updates.isEmpty());
}

TEST_CASE("an IB instance released with a contract lookup pending drops the lookup's completion", "[ib][contracts][lifetime]") {
    // What ~IbInstance does while the event loop runs: stop the client (every pending lookup fails, the completions are
    // queued to the GUI thread), then free the contracts and the cache. The completions must not reach the freed cache.
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    int contract_requests = 0;
    server.on_frame = [&](const QList<QByteArray>& f) { contract_requests += f.value(0) == "9"; };  // never answered
    hub::DataHub hub;
    swa_test::TempStores stores;
    bool completed = false;
    {
        auto cache = std::make_unique<market::BrokerContractCache>(*stores.user);
        auto client = std::make_unique<ib::IbClient>(fast_config(server.port()), hub);
        auto contracts = std::make_unique<ib::IbContracts>(*client, *cache);
        client->start();
        REQUIRE(wait_for([&] { return client->connected(); }));
        Instrument in;
        in.code = "TESTA";
        in.primary_exchange = "NYSE";
        contracts->resolve(in, [&](std::optional<ib::ResolvedContract>) { completed = true; });
        REQUIRE(wait_for([&] { return contract_requests == 1; }));
        client->stop();
        contracts.reset();
        client.reset();
        cache.reset();
    }
    swa_test::spin(200);  // the queued completions run now, after the cache is gone
    CHECK_FALSE(completed);
}

// ================================================================ brackets (B3)

namespace {

constexpr int kPlaceQty = 17, kPlaceOca = 22, kPlaceTransmit = 27, kPlaceParent = 28, kPlaceOcaType = 46;
constexpr int kOpenSide = 13, kOpenType = 15, kOpenLmt = 16, kOpenAux = 17, kOpenOca = 19, kOpenParent = 57;

std::array<market::OrderOp, 3> bracket_ops(OrderRig& rig, const market::BrokerContract& bc) {
    const QString bid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    std::array<market::OrderOp, 3> ops{rig.place_op(bc, "b-entry"), rig.place_op(bc, "b-target"), rig.place_op(bc, "b-stop")};
    ops[0].request.bracket_role = market::BracketRole::Entry;
    ops[1].request.bracket_role = market::BracketRole::TakeProfit;
    ops[2].request.bracket_role = market::BracketRole::StopLoss;
    for (int k = 0; k < 3; ++k) {
        ops[k].op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ops[k].request.bracket_id = bid;
        if (k > 0) {
            ops[k].request.parent_ref = "b-entry";
            ops[k].request.side = market::Side::Sell;
        }
    }
    ops[1].request.limit_price = 2.0;
    ops[2].request.type = market::OrderType::Stop;
    ops[2].request.limit_price = kNaN;
    ops[2].request.stop_price = 1.2;
    return ops;
}

QVector<market::DispatchResult> dispatch_bracket(OrderRig& rig, const std::array<market::OrderOp, 3>& ops) {
    std::optional<QVector<market::DispatchResult>> r;
    rig.router->dispatch_bracket(ops[0], ops[1], ops[2], [&](QVector<market::DispatchResult> d) { r = d; });
    REQUIRE(wait_for([&] { return r.has_value(); }));
    REQUIRE(r->size() == 3);
    return *r;
}

// An openOrder for a child of `parent_id` in OCA group `oca`: a sell stop of 10 TESTA at 1.2.
QList<QByteArray> child_open_frame(int order_id, int client_id, const QByteArray& ref, int parent_id, const QByteArray& oca) {
    auto f = open_order_frame(order_id, client_id, ref, "PreSubmitted");
    f[kOpenSide] = "SELL";
    f[kOpenType] = "STP";
    f[kOpenLmt] = "";
    f[kOpenAux] = "1.2";
    f[kOpenOca] = oca;
    f[kOpenParent] = num(parent_id);
    return f;
}

}  // namespace

TEST_CASE("an IB bracket is a parent and two children written together, and only the last write transmits", "[ib][orders][bracket]") {
    OrderRig rig;
    CHECK(rig.router->capabilities().brackets);
    CHECK(rig.router->capabilities().bracket_leg_modify);
    const auto bc = rig.resolve("TESTA");
    const auto ops = bracket_ops(rig, bc);
    const int before = rig.log.size();
    const auto rs = dispatch_bracket(rig, ops);
    for (const auto& r : rs) REQUIRE(r.sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 3; }));
    // The three frames are adjacent: nothing else was written between them.
    QList<QList<QByteArray>> frames;
    for (int i = before; i < rig.log.size(); ++i)
        if (rig.log[i].value(0) == "3" || !frames.isEmpty()) frames.push_back(rig.log[i]);
    REQUIRE(frames.size() >= 3);
    for (int k = 0; k < 3; ++k) REQUIRE(frames[k].value(0) == "3");
    const QByteArray entry_id = rs[0].broker_order_id.toLatin1();
    CHECK(frames[0].value(1) == entry_id);
    CHECK(frames[0].value(kPlaceTransmit) == "0");
    CHECK(frames[0].value(kPlaceParent) == "0");
    CHECK(frames[0].value(kPlaceOca).isEmpty());
    for (int k = 1; k < 3; ++k) {
        CHECK(frames[k].value(1) == rs[k].broker_order_id.toLatin1());
        CHECK(frames[k].value(kPlaceParent) == entry_id);
        CHECK(frames[k].value(kPlaceOca) == ops[0].request.bracket_id.toLatin1());
        CHECK(frames[k].value(kPlaceOcaType) == "2");
        CHECK(frames[k].value(kPlaceRef) == ops[k].request.order_ref.toLatin1());
    }
    CHECK(frames[1].value(kPlaceTransmit) == "0");
    CHECK(frames[2].value(kPlaceTransmit) == "1");
    CHECK(frames[2].value(18) == "STP");

    SECTION("a child is modified with its parent and OCA group") {
        auto amend = ops[2];
        amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        amend.kind = market::OrderOp::Amend;
        amend.broker_order_id = rs[2].broker_order_id;
        amend.request.stop_price = 1.25;
        REQUIRE(rig.dispatch(amend).sent);
        REQUIRE(wait_for([&] { return rig.sent("3").size() == 4; }));
        const auto f = rig.sent("3").back();
        CHECK(f.value(1) == rs[2].broker_order_id.toLatin1());
        CHECK(f.value(kPlaceParent) == entry_id);
        CHECK(f.value(kPlaceOca) == ops[0].request.bracket_id.toLatin1());
        CHECK(f.value(kPlaceTransmit) == "1");
    }
}

TEST_CASE("an IB bracket is refused whole when one leg fails its checks, and nothing is written", "[ib][orders][bracket]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    auto ops = bracket_ops(rig, bc);
    SECTION("before the feed thread") { ops[1].connection_generation = rig.router->connection_generation() - 1; }
    SECTION("at the write: one leg's draft was discarded") {
        ops[2].still_valid = [] { return QString("changed while it waited (test)"); };
    }
    const auto rs = dispatch_bracket(rig, ops);
    for (const auto& r : rs) CHECK_FALSE(r.sent);
    CHECK(rs[0].message == rs[2].message);
    swa_test::spin(100);
    CHECK(rig.sent("3").isEmpty());
}

TEST_CASE("an IB bracket waits for room for all three writes in the outgoing limit", "[ib][orders][bracket]") {
    // The bucket on its own: a block never goes out in part because of the rate.
    Millis now = 1000;
    QList<QByteArray> written;
    market::MessageBucket b(3, [&](const QByteArray& f) {
        written << f;
        return true;
    });
    b.set_clock([&] { return now; });
    b.push("o1", market::MessageBucket::Orders, [](bool) {});  // 2 tokens left
    std::optional<int> n;
    b.push_block({"e", "t", "s"}, [&](int k) { n = k; });
    b.push("o2", market::MessageBucket::Orders, [](bool) {});  // behind the block: not ahead of it
    CHECK_FALSE(n);
    CHECK(written == QList<QByteArray>{"o1"});
    now += 200;  // 2.6 tokens: still not three
    swa_test::spin(20);
    CHECK_FALSE(n);
    CHECK(written.size() == 1);
    now += 300;  // three
    REQUIRE(wait_for([&] { return n.has_value(); }, 2000));
    CHECK(*n == 3);
    CHECK(written.mid(1, 3) == QList<QByteArray>{"e", "t", "s"});
    now += 1000;
    REQUIRE(wait_for([&] { return written.size() == 5; }, 2000));
    CHECK(written.back() == "o2");  // after the block

    SECTION("a block whose check fails is dropped whole and costs nothing") {
        std::optional<int> m;
        now += 5000;
        b.push_block({"e2", "t2", "s2"}, [&](int k) { m = k; }, [] { return false; });
        REQUIRE(m.has_value());
        CHECK(*m == 0);
        CHECK_FALSE(written.contains("e2"));
    }
    SECTION("a connection that fails part way reports how many went") {
        int left = 1;
        market::MessageBucket c(10, [&](const QByteArray&) { return left-- > 0; });
        std::optional<int> m;
        c.push_block({"e", "t", "s"}, [&](int k) { m = k; });
        REQUIRE(m.has_value());
        CHECK(*m == 1);
    }
    SECTION("clear() drops a waiting block") {
        std::optional<int> m3, m4;
        b.push_block({"e3", "t3", "s3"}, [&](int k) { m3 = k; });
        b.push_block({"e4", "t4", "s4"}, [&](int k) { m4 = k; });
        CHECK_FALSE(m3);  // no room yet: both wait
        b.clear();
        REQUIRE(m3.has_value());
        REQUIRE(m4.has_value());
        CHECK(*m3 == 0);
        CHECK(*m4 == 0);
        now += 5000;
        swa_test::spin(50);
        for (const char* f : {"e3", "t3", "s3", "e4", "t4", "s4"}) CHECK_FALSE(written.contains(f));
    }
}

TEST_CASE("an IB bracket whose writes stop part way leaves untransmitted orders, cancelled on the next connection", "[ib][orders][bracket]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    const auto ops = bracket_ops(rig, bc);
    std::atomic<int> places{0};
    int fail_at = 0;
    SECTION("after the entry") { fail_at = 2; }
    SECTION("after the take profit") { fail_at = 3; }
    rig.client->set_write_fault([&](const QByteArray& f) {
        // After the 4-byte length, the frame's first field is the message id; a place is "3".
        if (f.size() > 4 && f.mid(4, 2) == QByteArray("3\0", 2)) ++places;
        return places < fail_at;  // that write fails, and every one after it
    });
    const auto rs = dispatch_bracket(rig, ops);
    const int written = fail_at - 1;
    for (int k = 0; k < 3; ++k) CHECK(rs[k].sent == (k < written));
    CHECK(rs[0].message.contains("untransmitted"));
    rig.client->set_write_fault({});
    // The connection drops (the write failing is how it starts) and comes back.
    rig.server.drop();
    REQUIRE(wait_for([&] { return rig.server.connections >= 2 && rig.client->connected(); }));
    REQUIRE(wait_for([&] { return rig.sent("4").size() >= written; }));
    QSet<QByteArray> cancelled;
    for (const auto& f : rig.sent("4")) cancelled.insert(f.value(2));
    for (int k = 0; k < written; ++k) CHECK(cancelled.contains(rs[k].broker_order_id.toLatin1()));
    CHECK(cancelled.size() == written);
    // TWS's answer to the cleanup names the order; an error about one it no longer has is only a notice.
    rig.server.send_frame(error_frame(rs[0].broker_order_id.toInt(), 202, "Order Canceled - reason:"));
    REQUIRE(wait_for([&] {
        const auto* u = rig.last_update("b-entry");
        return u && u->state == market::OrderState::Cancelled;
    }));
    if (written == 2) {
        rig.server.send_frame(error_frame(rs[1].broker_order_id.toInt(), 10147, "OrderId that needs to be cancelled is not found."));
        swa_test::spin(100);
        const auto* u = rig.last_update("b-target");
        CHECK((u == nullptr || u->warning_only || u->state != market::OrderState::Rejected));
    }
}

TEST_CASE("an IB bracket child is read back with its parent and OCA group, and modified as TWS has it", "[ib][orders][bracket]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    // A child TWS reports (after a restart, say): the router hasn't written it on this run.
    rig.server.send_frame(child_open_frame(300, rig.client_id, "b-stop", 298, "grp-1"));
    REQUIRE(wait_for([&] { return rig.last_update("b-stop") != nullptr; }));
    const auto* u = rig.last_update("b-stop");
    REQUIRE(u->details);
    CHECK(u->details->parent_broker_id == "298");
    CHECK(u->details->oca_group == "grp-1");
    CHECK(u->state == market::OrderState::Working);  // PreSubmitted: held until its parent fills
    auto ops = bracket_ops(rig, bc);
    auto amend = ops[2];
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id = "300";
    amend.request.stop_price = 1.25;
    REQUIRE(rig.dispatch(amend).sent);
    REQUIRE(wait_for([&] { return !rig.sent("3").isEmpty(); }));
    CHECK(rig.sent("3").back().value(kPlaceParent) == "298");
    CHECK(rig.sent("3").back().value(kPlaceOca) == "grp-1");

    SECTION("a child TWS hasn't reported is refused, not sent unattached") {
        amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        amend.broker_order_id = "777";
        const auto r = rig.dispatch(amend);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("hasn't reported"));
    }
}

TEST_CASE("a bracket whose stop TWS never reported, on a lost connection, has its entry and target cancelled on the next one", "[ib][orders][bracket]") {
    // The socket can take the entry and lose the rest when the connection dies: TWS would hold the entry untransmitted.
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    const auto rs = dispatch_bracket(rig, bracket_ops(rig, bc));
    for (const auto& r : rs) REQUIRE(r.sent);
    bool stop_reported = false;
    SECTION("the stop was never reported") {}
    SECTION("TWS reported the stop: the bracket is whole") {
        stop_reported = true;
        rig.server.send_frame(status_frame(rs[2].broker_order_id.toInt(), "PreSubmitted", 0, rig.client_id));
        REQUIRE(wait_for([&] { return rig.last_update("b-stop") != nullptr; }));
    }
    SECTION("an amend is refused until TWS has confirmed the bracket") {
        auto amend = bracket_ops(rig, bc)[1];
        amend.kind = market::OrderOp::Amend;
        amend.broker_order_id = rs[1].broker_order_id;
        const auto r = rig.dispatch(amend);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("hasn't confirmed"));
        amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        amend.broker_order_id = rs[0].broker_order_id;  // the entry too: its modify would transmit it
        amend.request.bracket_role = market::BracketRole::Entry;
        CHECK_FALSE(rig.dispatch(amend).sent);
        return;
    }
    const int cancels_before = rig.sent("4").size();
    rig.server.drop();
    REQUIRE(wait_for([&] { return rig.server.connections >= 2 && rig.client->connected(); }));
    swa_test::spin(200);
    QSet<QByteArray> cancelled;
    for (int i = cancels_before; i < rig.sent("4").size(); ++i) cancelled.insert(rig.sent("4")[i].value(2));
    if (stop_reported) {
        CHECK(cancelled.isEmpty());
    } else {
        CHECK(cancelled == QSet<QByteArray>{rs[0].broker_order_id.toLatin1(), rs[1].broker_order_id.toLatin1()});
    }
}

TEST_CASE("the IB router sends no bracket that isn't one", "[ib][orders][bracket]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    SECTION("an option whose exits don't wait for a price (they would sell as soon as the entry fills)") {
        auto ops = bracket_ops(rig, bc);
        for (auto& op : ops) op.request.instrument.kind = InstrumentKind::Option;
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    SECTION("an exit on the entry's side") {
        auto ops = bracket_ops(rig, bc);
        ops[2].request.side = market::Side::Buy;
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    SECTION("another quantity") {
        auto ops = bracket_ops(rig, bc);
        ops[1].request.quantity = 5;
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    swa_test::spin(50);
    CHECK(rig.sent("3").isEmpty());
}

// ---------------------------------------------------------------- B9: price conditions

namespace {

constexpr int kPlaceConditions = 89;  // the condition count in a place frame (with the message id first)

market::PriceTrigger test_trigger() {
    market::PriceTrigger t;
    t.instrument = 42;
    t.symbol = "TESTU";
    t.contract_ref = "900001";
    t.at_or_above = false;
    t.price = 582.5;
    t.method = market::TriggerMethod::Midpoint;
    t.regular_hours_only = true;
    return t;
}

// An openOrder frame for `ref` with these fields in place of its condition count (the count first).
QList<QByteArray> with_conditions(QList<QByteArray> f, const QList<QByteArray>& conds) {
    const int at = int(f.size()) - 25;
    REQUIRE(f.value(at) == "0");
    f.removeAt(at);
    for (int i = 0; i < conds.size(); ++i) f.insert(at + i, conds[i]);
    return f;
}

}  // namespace

// ---------------------------------------------------------------- B10: option brackets

TEST_CASE("the IB router sends an option bracket: the option's contract, a condition on each exit, none on the entry", "[ib][orders][bracket][trigger]") {
    OrderRig rig;
    rig.contract_script = [&](const QList<QByteArray>& f) {
        if (f.value(5) != "OPT") return false;
        const int req = f.value(2).toInt();
        rig.server.send_frame(option_details_frame(req, f.value(13), 111, 900001));  // on TESTU, the conId the exits watch
        rig.server.send_frame({"52", "1", num(req)});
        return true;
    };
    const QDate expiry(2026, 12, 28);
    Instrument option;
    option.id = 2;
    option.code = market::symbology::occ_compact({"TESTU", expiry, 'C', 500.0});
    option.kind = InstrumentKind::Option;
    option.exchange = "USOPT";
    option.expiry = expiry;
    option.strike = 500;
    option.right = QChar('C');
    option.multiplier = 100;
    option.option_root = "TESTU";
    std::optional<market::BrokerContract> oc;
    rig.router->resolve(option, [&](market::BrokerContract c) { oc = c; });
    REQUIRE(wait_for([&] { return oc.has_value(); }));
    REQUIRE(oc->ref == "111");
    auto ops = bracket_ops(rig, *oc);
    for (auto& op : ops) {
        op.request.instrument = option;
        op.request.contract = *oc;
        op.request.quantity = 2;
    }
    // Market exits, each waiting for the underlying: the target at or above 600, the stop at or below 582.50.
    for (int k = 1; k < 3; ++k) {
        ops[k].request.type = market::OrderType::Market;
        ops[k].request.limit_price = ops[k].request.stop_price = kNaN;
    }
    auto up = test_trigger();
    up.at_or_above = true;
    up.price = 600;
    ops[1].request.trigger = up;
    ops[2].request.trigger = test_trigger();
    for (auto& op : ops) op.request.exit_basis = market::ExitBasis::Underlying;

    SECTION("sent as one group") {
        const auto rs = dispatch_bracket(rig, ops);
        for (const auto& r : rs) CHECK(r.sent);
        REQUIRE(wait_for([&] { return rig.sent("3").size() == 3; }));
        const auto place = rig.sent("3");
        for (const auto& f : place) CHECK(f.value(2) == "111");  // the option's conId on every leg
        CHECK(place[0].value(kPlaceConditions) == "0");           // the entry buys at once: no condition
        CHECK(place[1].mid(kPlaceConditions, 10) == QList<QByteArray>{"1", "1", "a", "1", "600.0", "900001", "SMART", "8", "0", "0"});
        CHECK(place[2].mid(kPlaceConditions, 10) == QList<QByteArray>{"1", "1", "a", "0", "582.5", "900001", "SMART", "8", "0", "0"});
        CHECK(place[1].value(kPlaceParent) == place[0].value(1));
        CHECK(place[2].value(kPlaceParent) == place[0].value(1));
        CHECK(place[1].value(kPlaceOca) == place[2].value(kPlaceOca));
        CHECK(place[2].value(kPlaceTransmit) == "1");
    }
    SECTION("an exit without its condition is refused, all three unsent") {
        ops[2].request.trigger.reset();
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    SECTION("an entry that waits for a price is refused") {
        ops[0].request.trigger = up;
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    SECTION("exits that watch another stock than the option's underlying are refused, all three unsent") {
        for (int k = 1; k < 3; ++k) ops[k].request.trigger->contract_ref = "900002";
        const auto rs = dispatch_bracket(rig, ops);
        for (const auto& r : rs) CHECK_FALSE(r.sent);
        CHECK(rs[0].message.contains("isn't the stock"));
    }
    SECTION("a modify of an exit that watches another stock is refused too") {
        auto op = ops[1];
        op.kind = market::OrderOp::Amend;
        op.broker_order_id = "4242";
        op.request.trigger->contract_ref = "900002";
        const auto r = rig.dispatch(op);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("isn't the stock"));
    }
    SECTION("an option bracket on a stock's contract is refused at the contract") {
        const auto stock = rig.resolve("TESTA");
        for (auto& op : ops) op.request.contract = stock;
        const auto rs = dispatch_bracket(rig, ops);
        for (const auto& r : rs) CHECK_FALSE(r.sent);
        CHECK(rs[0].message.contains("isn't the kind"));
    }
    swa_test::spin(50);
    if (rig.sent("3").size() != 3) CHECK(rig.sent("3").isEmpty());
}

// ---------------------------------------------------------------- QB2: option brackets on the option's own price

TEST_CASE("the IB router sends an option bracket on the option's own price only with its switch on", "[ib][orders][bracket][option]") {
    OrderRig rig;
    rig.contract_script = [&](const QList<QByteArray>& f) {
        if (f.value(5) != "OPT") return false;
        const int req = f.value(2).toInt();
        rig.server.send_frame(option_details_frame(req, f.value(13), 111, 900001));
        rig.server.send_frame({"52", "1", num(req)});
        return true;
    };
    const QDate expiry(2026, 12, 28);
    Instrument option;
    option.id = 2;
    option.code = market::symbology::occ_compact({"TESTU", expiry, 'C', 500.0});
    option.kind = InstrumentKind::Option;
    option.exchange = "USOPT";
    option.expiry = expiry;
    option.strike = 500;
    option.right = QChar('C');
    option.multiplier = 100;
    option.option_root = "TESTU";
    std::optional<market::BrokerContract> oc;
    rig.router->resolve(option, [&](market::BrokerContract c) { oc = c; });
    REQUIRE(wait_for([&] { return oc.has_value(); }));
    // Bought at 1.50; a limit take profit at 2.00 and a stop at 1.20, both on the option's own price, no condition.
    auto ops = bracket_ops(rig, *oc);
    for (auto& op : ops) {
        op.request.instrument = option;
        op.request.contract = *oc;
        op.request.quantity = 2;
        op.request.exit_basis = market::ExitBasis::Premium;
    }
    REQUIRE(market::bracket_shape_problem(ops[0].request, ops[1].request, ops[2].request).isEmpty());

    SECTION("off, as it ships until QB1: not offered, and refused unsent") {
        const auto caps = rig.router->capabilities();
        CHECK(caps.option_bracket_modes.contains(market::OptionBracketMode::Underlying));
        CHECK_FALSE(caps.option_bracket_modes.contains(market::OptionBracketMode::Premium));
        const auto rs = dispatch_bracket(rig, ops);
        for (const auto& r : rs) CHECK_FALSE(r.sent);
        CHECK(rs[0].message.contains("own price"));
    }
    SECTION("on: offered, and written as a parent and two children, the stop a plain stop on the option") {
        rig.router->set_premium_option_brackets(true);
        CHECK(rig.router->capabilities().option_bracket_modes.contains(market::OptionBracketMode::Premium));
        const auto rs = dispatch_bracket(rig, ops);
        for (const auto& r : rs) CHECK(r.sent);
        REQUIRE(wait_for([&] { return rig.sent("3").size() == 3; }));
        const auto place = rig.sent("3");
        for (const auto& f : place) {
            CHECK(f.value(2) == "111");                // the option's conId on every leg
            CHECK(f.value(kPlaceConditions) == "0");   // no leg waits for another price
        }
        CHECK(place[1].value(18) == "LMT");
        CHECK(place[1].value(19).toDouble() == Catch::Approx(2.0));
        CHECK(place[2].value(18) == "STP");
        CHECK(place[2].value(20) == "1.2");
        CHECK(place[1].value(kPlaceParent) == place[0].value(1));
        CHECK(place[2].value(kPlaceParent) == place[0].value(1));
        CHECK(place[1].value(kPlaceOca) == place[2].value(kPlaceOca));
        CHECK(place[0].value(kPlaceTransmit) == "0");
        CHECK(place[2].value(kPlaceTransmit) == "1");
    }
    SECTION("on: a stop-limit stop is written as one") {
        rig.router->set_premium_option_brackets(true);
        ops[2].request.type = market::OrderType::StopLimit;
        ops[2].request.limit_price = 1.15;
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK(r.sent);
        REQUIRE(wait_for([&] { return rig.sent("3").size() == 3; }));
        CHECK(rig.sent("3")[2].value(18) == "STP LMT");
        CHECK(rig.sent("3")[2].value(19) == "1.15");
        CHECK(rig.sent("3")[2].value(20) == "1.2");
    }
    SECTION("on: an exit that waits for the underlying is refused, all three unsent") {
        rig.router->set_premium_option_brackets(true);
        ops[2].request.trigger = test_trigger();
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    SECTION("on: legs that disagree on what the exits are on are refused, all three unsent") {
        rig.router->set_premium_option_brackets(true);
        ops[1].request.exit_basis = market::ExitBasis::Underlying;
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    SECTION("on: a basis this build doesn't know is refused, all three unsent") {
        rig.router->set_premium_option_brackets(true);
        for (auto& op : ops) op.request.exit_basis = market::ExitBasis::Unknown;
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    SECTION("on: the entry's check refuses at the write (the group guard), and nothing is written") {
        rig.router->set_premium_option_brackets(true);
        ops[0].still_valid = [] { return QString("the option's quote went stale (test)"); };
        const auto rs = dispatch_bracket(rig, ops);
        for (const auto& r : rs) CHECK_FALSE(r.sent);
        CHECK(rs[0].message.contains("went stale"));
    }
    SECTION("on: a market take profit is refused, all three unsent") {
        rig.router->set_premium_option_brackets(true);
        ops[1].request.type = market::OrderType::Market;
        ops[1].request.limit_price = kNaN;
        for (const auto& r : dispatch_bracket(rig, ops)) CHECK_FALSE(r.sent);
    }
    swa_test::spin(50);
    if (rig.sent("3").size() != 3) CHECK(rig.sent("3").isEmpty());
}

TEST_CASE("the IB router sends an ETF's bracket as a stock's", "[ib][orders][bracket]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    auto ops = bracket_ops(rig, bc);
    for (auto& op : ops) op.request.instrument.kind = InstrumentKind::Etf;
    for (const auto& r : dispatch_bracket(rig, ops)) CHECK(r.sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 3; }));
    for (const auto& f : rig.sent("3")) CHECK(f.value(kPlaceConditions) == "0");
}

TEST_CASE("an IB order's trigger goes out as a price condition and is re-sent with every modify", "[ib][orders][trigger]") {
    OrderRig rig;
    CHECK(rig.router->capabilities().conditional_exits);
    const auto bc = rig.resolve("TESTA");
    auto op = rig.place_op(bc, "ref-c");
    op.request.trigger = test_trigger();
    const auto r = rig.dispatch(op);
    REQUIRE(r.sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 1; }));
    CHECK(rig.sent("3").back().mid(kPlaceConditions, 10) ==
          QList<QByteArray>{"1", "1", "a", "0", "582.5", "900001", "SMART", "8", "0", "0"});  // midpoint, regular hours only

    // A modify re-sends the whole order: the condition with it, at its new level (without it, IB would drop it).
    auto amend = op;
    amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id = r.broker_order_id;
    amend.request.trigger->price = 580;
    amend.request.trigger->method = market::TriggerMethod::Last;
    amend.request.trigger->regular_hours_only = false;
    REQUIRE(rig.dispatch(amend).sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 2; }));
    CHECK(rig.sent("3").back().value(1) == r.broker_order_id.toLatin1());
    CHECK(rig.sent("3").back().mid(kPlaceConditions, 10) ==
          QList<QByteArray>{"1", "1", "a", "0", "580.0", "900001", "SMART", "2", "1", "0"});  // last, outside hours too

    // An order without one has none, as before.
    REQUIRE(rig.dispatch(rig.place_op(bc, "ref-plain")).sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 3; }));
    CHECK(rig.sent("3").back().value(kPlaceConditions) == "0");
    CHECK(rig.sent("3").back().size() == 114);
}

TEST_CASE("an IB order whose trigger can't be written is refused, never sent without it", "[ib][orders][trigger]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    auto op = rig.place_op(bc, "ref-bad");
    op.request.trigger = test_trigger();
    SECTION("no IB contract id") {
        op.request.trigger->contract_ref = "TESTU";
        const auto r = rig.dispatch(op);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("contract id"));
        std::optional<market::OrderPreview> p;
        rig.router->preview(op.request, [&](market::OrderPreview x) { p = x; });
        REQUIRE(wait_for([&] { return p.has_value(); }));
        CHECK_FALSE(p->ok);
        CHECK(p->message.contains("contract id"));
    }
    SECTION("an IB contract id not written as IB writes it") {
        for (const QString ref : {QStringLiteral("+900001"), QStringLiteral("0900001"), QStringLiteral(" 900001")}) {
            op.request.trigger->contract_ref = ref;  // it would read back as another contract: changed outside the app
            const auto r = rig.dispatch(op);
            CHECK_FALSE(r.sent);
            CHECK(r.message.contains("contract id"));
        }
    }
    SECTION("no contract") {
        op.request.trigger->contract_ref.clear();
        const auto r = rig.dispatch(op);
        CHECK_FALSE(r.sent);
        CHECK(r.message.contains("incomplete"));
    }
    SECTION("no level") {
        op.request.trigger->price = kNaN;
        CHECK_FALSE(rig.dispatch(op).sent);
    }
    SECTION("a bracket with one such exit is refused whole") {
        auto ops = bracket_ops(rig, bc);
        ops[2].request.trigger = test_trigger();
        ops[2].request.trigger->contract_ref = "TESTU";
        for (const auto& x : dispatch_bracket(rig, ops)) CHECK_FALSE(x.sent);
    }
    swa_test::spin(50);
    CHECK(rig.sent("3").isEmpty());
}

TEST_CASE("an IB order's own kind of condition reads back as its trigger; any other is unread", "[ib][orders][trigger]") {
    OrderRig rig;
    const auto base = open_order_frame(41, rig.client_id, "ref-r", "PreSubmitted");
    auto report = [&](const QList<QByteArray>& conds) -> const market::OrderUpdate* {
        const int before = rig.updates.size();
        rig.server.send_frame(with_conditions(base, conds));
        REQUIRE(wait_for([&] { return rig.updates.size() > before; }));
        const auto* u = rig.last_update("ref-r");
        REQUIRE(u);
        REQUIRE(u->details);
        return u;
    };
    SECTION("one price condition, on SMART, by the last price or the midpoint") {
        const auto* u = report({"1", "1", "a", "1", "585.5", "900001", "SMART", "2", "0", "0"});
        REQUIRE(u->details->trigger);
        CHECK_FALSE(u->details->conditions_unread);
        const auto& t = *u->details->trigger;
        CHECK(t.contract_ref == "900001");
        CHECK(t.at_or_above);
        CHECK(t.price == Catch::Approx(585.5));
        CHECK(t.method == market::TriggerMethod::Last);
        CHECK(t.regular_hours_only);
        CHECK(u->message.isEmpty());
        const auto* m = report({"1", "1", "a", "0", "582.0", "900001", "SMART", "8", "1", "0"});
        REQUIRE(m->details->trigger);
        CHECK(m->details->trigger->method == market::TriggerMethod::Midpoint);
        CHECK_FALSE(m->details->trigger->regular_hours_only);
    }
    auto unread = [&](const QList<QByteArray>& conds) {
        const auto* u = report(conds);
        CHECK(u->details->conditions_unread);
        CHECK_FALSE(u->details->trigger);
        CHECK(u->message.contains("doesn't read"));
    };
    SECTION("two conditions") {
        unread({"2", "1", "a", "1", "585.5", "900001", "SMART", "2", "1", "o", "0", "582.0", "900001", "SMART", "2", "0", "0"});
    }
    SECTION("IB's default trigger method") { unread({"1", "1", "a", "1", "585.5", "900001", "SMART", "0", "0", "0"}); }
    SECTION("another exchange") { unread({"1", "1", "a", "1", "585.5", "900001", "ARCA", "2", "0", "0"}); }
    SECTION("a condition that cancels the order") { unread({"1", "1", "a", "1", "585.5", "900001", "SMART", "2", "0", "1"}); }
    SECTION("a condition of another kind") { unread({"1", "3", "a", "1", "20261221 10:00:00"}); }
    SECTION("a level the app would never send") { unread({"1", "1", "a", "1", "0", "900001", "SMART", "2", "0", "0"}); }
    SECTION("no conditions: no trigger, nothing unread") {
        const auto* u = report({"0"});
        CHECK_FALSE(u->details->trigger);
        CHECK_FALSE(u->details->conditions_unread);
    }
}

TEST_CASE("an IB modify is refused at the write when TWS reports other conditions than it would re-send", "[ib][orders][trigger]") {
    OrderRig rig;
    const auto bc = rig.resolve("TESTA");
    auto op = rig.place_op(bc, "ref-g");
    op.request.trigger = test_trigger();
    const auto placed = rig.dispatch(op);
    REQUIRE(placed.sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 1; }));
    const int id = placed.broker_order_id.toInt();
    const auto base = open_order_frame(id, rig.client_id, "ref-g", "PreSubmitted");
    auto report = [&](const QList<QByteArray>& conds) {
        const int before = rig.updates.size();
        rig.server.send_frame(with_conditions(base, conds));
        REQUIRE(wait_for([&] { return rig.updates.size() > before; }));
    };
    auto amend = op;
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id = placed.broker_order_id;
    amend.request.trigger->price = 580;  // the app moves its level: the same shape
    auto modify = [&] {
        amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        return rig.dispatch(amend);
    };
    // TWS reports the condition as the app sent it: a modify goes, with the condition.
    report({"1", "1", "a", "0", "582.5", "900001", "SMART", "8", "0", "0"});
    REQUIRE(modify().sent);
    REQUIRE(wait_for([&] { return rig.sent("3").size() == 2; }));
    SECTION("turned the other way in TWS") { report({"1", "1", "a", "1", "580.0", "900001", "SMART", "8", "0", "0"}); }
    SECTION("removed in TWS") { report({"0"}); }
    SECTION("conditions the app can't read") { report({"1", "3", "a", "1", "20261221 10:00:00"}); }
    const auto r = modify();
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("changed in TWS"));
    swa_test::spin(50);
    CHECK(rig.sent("3").size() == 2);  // nothing re-sent the order over what TWS holds
    // Cancelled, the order is forgotten; a cancel is never refused for its conditions.
    auto cancel = op;
    cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    cancel.kind = market::OrderOp::Cancel;
    cancel.broker_order_id = placed.broker_order_id;
    CHECK(rig.dispatch(cancel).sent);
}

namespace {

// An order of the app's from an earlier run, dispatched as `broker_id`: a limit buy of 10 TESTA at 1.5, with `trigger`.
void seed_order(swa::orders::OrderJournal& j, const QString& ref, const QString& broker_id, std::optional<market::PriceTrigger> trigger) {
    market::OrderOp op;
    op.op_id = "op-" + ref;
    op.kind = market::OrderOp::Place;
    op.profile = "ib";
    op.account = "DU0000001";
    op.paper = market::PaperFlag::Paper;
    op.request.broker = "ib";
    op.request.account = "DU0000001";
    op.request.instrument.id = 1;
    op.request.instrument.code = "TESTA";
    op.request.contract.ref = "111";
    op.request.contract.tradable = true;
    op.request.contract.standard = true;
    op.request.contract.multiplier = 1;
    op.request.side = market::Side::Buy;
    op.request.quantity = 10;
    op.request.type = market::OrderType::Limit;
    op.request.limit_price = 1.5;
    op.request.order_ref = ref;
    op.request.trigger = trigger;
    REQUIRE(j.record_op(op, QDateTime::currentMSecsSinceEpoch()));
    j.mark_dispatched(op.op_id, QDateTime::currentMSecsSinceEpoch(), broker_id);
}

// The broker's report of that order, working, with these conditions.
market::OrderUpdate report_of(const QString& ref, const QString& broker_id, std::optional<market::PriceTrigger> trigger, bool unread = false) {
    market::OrderUpdate u;
    u.handle = {"ib", ref, broker_id};
    u.state = market::OrderState::Working;
    u.account = "DU0000001";
    u.app_owned = true;
    u.source = "open_order";
    market::OrderDetails d;
    d.symbol = "TESTA";
    d.side = market::Side::Buy;
    d.quantity = 10;
    d.type = market::OrderType::Limit;
    d.limit_price = 1.5;
    d.trigger = trigger;
    d.conditions_unread = unread;
    u.details = d;
    return u;
}

}  // namespace

TEST_CASE("the order service takes a trigger only on an option bracket's exit, and an amend may move only its level", "[trading][trigger][ib]") {
    SvcRig rig({}, [](swa::orders::OrderJournal& j) { seed_order(j, "ref-t", "700", test_trigger()); });
    const auto bc = rig.resolve("TESTA");

    SECTION("a trigger on a single order is refused") {
        auto d = rig.draft(bc, "ref-new");
        d.request.trigger = test_trigger();
        CHECK(rig.has_issue(rig.svc->validate(d), "trigger.where", swa::orders::Issue::Refusal));
        d.request.trigger.reset();
        CHECK_FALSE(rig.has_issue(rig.svc->validate(d), "trigger.where", swa::orders::Issue::Refusal));
    }
    SECTION("an amend") {
        rig.hub.publish(market::OrdersTopic{"ib"}, report_of("ref-t", "700", test_trigger()));
        REQUIRE(wait_for([&] {
            const auto* o = rig.svc->order("ref-t");
            return o && o->state == market::OrderState::Working;
        }));
        CHECK_FALSE(rig.svc->order("ref-t")->changed_outside);
        REQUIRE(rig.svc->order("ref-t")->request.trigger);
        const auto amend = rig.svc->amend_draft("ref-t", 10, 1.5);
        REQUIRE(amend);
        REQUIRE(amend->request.trigger);  // the order's trigger goes with every amend
        CHECK(rig.has_issue(rig.svc->validate(*amend), "amend.nochange", swa::orders::Issue::Refusal));
        auto moved = *amend;
        moved.request.trigger->price = 581;
        CHECK_FALSE(rig.has_issue(rig.svc->validate(moved), "amend.nochange", swa::orders::Issue::Refusal));
        CHECK_FALSE(rig.has_issue(rig.svc->validate(moved), "amend.trigger", swa::orders::Issue::Refusal));
        auto dropped = *amend;
        dropped.request.trigger.reset();
        CHECK(rig.has_issue(rig.svc->validate(dropped), "amend.trigger", swa::orders::Issue::Refusal));
        auto flipped = moved;
        flipped.request.trigger->at_or_above = true;
        CHECK(rig.has_issue(rig.svc->validate(flipped), "amend.trigger", swa::orders::Issue::Refusal));
        auto other = moved;
        other.request.trigger->contract_ref = "900002";
        CHECK(rig.has_issue(rig.svc->validate(other), "amend.trigger", swa::orders::Issue::Refusal));
        auto method = moved;
        method.request.trigger->method = market::TriggerMethod::Last;
        CHECK(rig.has_issue(rig.svc->validate(method), "amend.trigger", swa::orders::Issue::Refusal));
        auto hours = moved;
        hours.request.trigger->regular_hours_only = false;
        CHECK(rig.has_issue(rig.svc->validate(hours), "amend.trigger", swa::orders::Issue::Refusal));
    }
}

TEST_CASE("an app order whose conditions were changed in TWS is no longer amended by the app", "[trading][trigger][ib]") {
    std::optional<market::PriceTrigger> sent;                     // the trigger the app placed the order with
    std::optional<market::PriceTrigger> reported = test_trigger();  // what TWS reports it holds
    bool unread = false;
    SECTION("a condition added to an order that had none") {}
    SECTION("the trigger watching the other way") {
        sent = test_trigger();
        reported->at_or_above = !sent->at_or_above;
    }
    SECTION("the trigger watching another contract") {
        sent = test_trigger();
        reported->contract_ref = "900002";
    }
    SECTION("the trigger removed") {
        sent = test_trigger();
        reported.reset();
    }
    SECTION("conditions the app can't read") {
        sent = test_trigger();
        reported.reset();
        unread = true;
    }
    SvcRig rig({}, [&](swa::orders::OrderJournal& j) { seed_order(j, "ref-o", "700", sent); });
    rig.hub.publish(market::OrdersTopic{"ib"}, report_of("ref-o", "700", reported, unread));
    REQUIRE(wait_for([&] {
        const auto* o = rig.svc->order("ref-o");
        return o && o->changed_outside;
    }));
    const auto* o = rig.svc->order("ref-o");
    CHECK(o->conditions_outside);
    CHECK(market::same_trigger(o->request.trigger, reported));  // it shows the broker's (none, if unread)
    CHECK(o->message.contains("conditions were changed outside"));
    const auto amend = rig.svc->amend_draft("ref-o", 10, 1.55);
    REQUIRE(amend);
    const auto issues = rig.svc->validate(*amend);
    REQUIRE(rig.has_issue(issues, "order.changed_outside", swa::orders::Issue::Refusal));
    bool says_conditions = false;
    for (const auto& i : issues) says_conditions = says_conditions || (i.code == "order.changed_outside" && i.text.contains("conditions"));
    CHECK(says_conditions);
    // A cancel still goes.
    CHECK(rig.svc->cancel("ref-o").sent);
    REQUIRE(wait_for([&] { return !rig.sent("4").isEmpty(); }));
    CHECK(rig.sent("4").back().value(2) == "700");
}

TEST_CASE("a trigger whose level alone differs at the broker takes the broker's level, as a limit price does", "[trading][trigger][ib]") {
    SvcRig rig({}, [](swa::orders::OrderJournal& j) { seed_order(j, "ref-l", "700", test_trigger()); });
    auto reported = test_trigger();
    reported.price = 575;
    rig.hub.publish(market::OrdersTopic{"ib"}, report_of("ref-l", "700", reported));
    REQUIRE(wait_for([&] {
        const auto* o = rig.svc->order("ref-l");
        return o && o->state == market::OrderState::Working;
    }));
    const auto* o = rig.svc->order("ref-l");
    CHECK_FALSE(o->changed_outside);
    REQUIRE(o->request.trigger);
    CHECK(o->request.trigger->price == Catch::Approx(575));
    // The next amend starts from the broker's level.
    const auto amend = rig.svc->amend_draft("ref-l", 10, 1.55);
    REQUIRE(amend);
    REQUIRE(amend->request.trigger);
    CHECK(amend->request.trigger->price == Catch::Approx(575));
}

TEST_CASE("conditions changed in TWS on a working order are seen, not taken for a repeat of its last report", "[trading][trigger][ib]") {
    std::optional<market::PriceTrigger> sent = test_trigger();  // what the app placed the order with
    std::optional<market::PriceTrigger> later = test_trigger();  // what TWS reports next, with nothing else changed
    bool unread = false, outside = true;
    SECTION("the level moved in TWS: taken, as a limit price is") {
        later->price = 575;
        outside = false;
    }
    SECTION("turned the other way") { later->at_or_above = !sent->at_or_above; }
    SECTION("removed") { later.reset(); }
    SECTION("conditions the app can't read") {
        later.reset();
        unread = true;
    }
    SECTION("added to an order that had none") { sent.reset(); }
    SECTION("conditions the app can't read, added to an order that had none") {
        sent.reset();
        later.reset();
        unread = true;
    }
    SvcRig rig({}, [&](swa::orders::OrderJournal& j) { seed_order(j, "ref-e", "700", sent); });
    rig.hub.publish(market::OrdersTopic{"ib"}, report_of("ref-e", "700", sent));
    REQUIRE(wait_for([&] {
        const auto* o = rig.svc->order("ref-e");
        return o && o->state == market::OrderState::Working;
    }));
    REQUIRE_FALSE(rig.svc->order("ref-e")->changed_outside);
    // The same status, ids, fills and prices: only the conditions differ.
    rig.hub.publish(market::OrdersTopic{"ib"}, report_of("ref-e", "700", later, unread));
    if (outside) {
        REQUIRE(wait_for([&] { return rig.svc->order("ref-e")->conditions_outside; }));
        CHECK(rig.svc->order("ref-e")->changed_outside);
        const auto amend = rig.svc->amend_draft("ref-e", 10, 1.55);
        REQUIRE(amend);
        CHECK(rig.has_issue(rig.svc->validate(*amend), "order.changed_outside", swa::orders::Issue::Refusal));
    } else {
        REQUIRE(wait_for([&] {
            const auto& t = rig.svc->order("ref-e")->request.trigger;
            return t && t->price == Catch::Approx(575);
        }));
        CHECK_FALSE(rig.svc->order("ref-e")->changed_outside);
        CHECK(rig.svc->order("ref-e")->request.trigger->symbol == "TESTU");  // the app's names for the contract stay
    }
}

namespace {

// An option bracket of the app's from an earlier run, as B10 will place it: an entry (a limit buy of 10 at 1.5, "700"),
// a take profit (a sell limit at 2.0, "701") and a stop (a sell stop at 1.2, "702"), each exit waiting for `stop_trigger`'s
// contract (the target above 600, the stop at `stop_trigger`). Prices as child_open_frame's.
// `exits_with_trigger`: how many exits carry their condition (2 both; 1 the target only; 0 neither), as B10 wrote them.
void seed_option_bracket(swa::orders::OrderJournal& j, const market::PriceTrigger& stop_trigger, int exits_with_trigger = 2) {
    auto target_trigger = stop_trigger;
    target_trigger.at_or_above = true;
    target_trigger.price = 600;
    const QString refs[3] = {"o-entry", "o-target", "o-stop"};
    const QString ids[3] = {"700", "701", "702"};
    for (int k = 0; k < 3; ++k) {
        market::OrderOp op;
        op.op_id = "op-" + refs[k];
        op.kind = market::OrderOp::Place;
        op.profile = "ib";
        op.account = "DU0000001";
        op.paper = market::PaperFlag::Paper;
        op.request.broker = "ib";
        op.request.account = "DU0000001";
        op.request.instrument.id = 2;
        op.request.instrument.code = "TESTU 28 Dec 26 500 C";
        op.request.instrument.kind = InstrumentKind::Option;
        op.request.contract.ref = "111";
        op.request.contract.tradable = true;
        op.request.contract.standard = true;
        op.request.contract.multiplier = 100;
        op.request.quantity = 10;
        op.request.order_ref = refs[k];
        op.request.bracket_id = "ob-1";
        op.request.bracket_role = k == 0 ? market::BracketRole::Entry : k == 1 ? market::BracketRole::TakeProfit : market::BracketRole::StopLoss;
        op.request.side = k == 0 ? market::Side::Buy : market::Side::Sell;
        op.request.type = k == 2 ? market::OrderType::Market : market::OrderType::Limit;  // B10's shape: a market stop loss
        op.request.limit_price = k == 0 ? 1.5 : k == 1 ? 2.0 : kNaN;
        op.request.stop_price = kNaN;
        if (k > 0) {
            op.request.parent_ref = refs[0];
            if (k <= exits_with_trigger) op.request.trigger = k == 1 ? target_trigger : stop_trigger;
        }
        REQUIRE(j.record_op(op, QDateTime::currentMSecsSinceEpoch()));
        j.mark_dispatched(op.op_id, QDateTime::currentMSecsSinceEpoch(), ids[k]);
    }
}

// The router knows the option's contract, as in the app (it resolved it again for the order ticket or the chart).
void resolve_test_option(SvcRig& rig) {
    rig.contract_script = [&rig](const QList<QByteArray>& f) {
        if (f.value(5) != "OPT") return false;
        const int req = f.value(2).toInt();
        rig.server.send_frame(option_details_frame(req, f.value(13), 111, 900001));
        rig.server.send_frame({"52", "1", num(req)});
        return true;
    };
    const QDate expiry(2026, 12, 28);
    Instrument option;
    option.id = 2;
    option.code = market::symbology::occ_compact({"TESTU", expiry, 'C', 500.0});
    option.kind = InstrumentKind::Option;
    option.expiry = expiry;
    option.strike = 500;
    option.right = QChar('C');
    option.multiplier = 100;
    option.option_root = "TESTU";
    std::optional<market::BrokerContract> known;
    rig.router->resolve(option, [&](market::BrokerContract bc) { known = bc; });
    REQUIRE(wait_for([&] { return known.has_value(); }));
    REQUIRE(known->ref == "111");
}

// QB2: the same bracket with its exits on the option's own price: a limit take profit at 2.0, a stop at 1.2, no condition.
void seed_premium_bracket(swa::orders::OrderJournal& j) {
    const QString refs[3] = {"o-entry", "o-target", "o-stop"};
    const QString ids[3] = {"700", "701", "702"};
    for (int k = 0; k < 3; ++k) {
        market::OrderOp op;
        op.op_id = "op-" + refs[k];
        op.kind = market::OrderOp::Place;
        op.profile = "ib";
        op.account = "DU0000001";
        op.paper = market::PaperFlag::Paper;
        op.request.broker = "ib";
        op.request.account = "DU0000001";
        op.request.instrument.id = 2;
        op.request.instrument.code = "TESTU 28 Dec 26 500 C";
        op.request.instrument.kind = InstrumentKind::Option;
        op.request.contract.ref = "111";
        op.request.contract.tradable = true;
        op.request.contract.standard = true;
        op.request.contract.multiplier = 100;
        op.request.quantity = 10;
        op.request.order_ref = refs[k];
        op.request.bracket_id = "ob-1";
        op.request.bracket_role = k == 0 ? market::BracketRole::Entry : k == 1 ? market::BracketRole::TakeProfit : market::BracketRole::StopLoss;
        op.request.exit_basis = market::ExitBasis::Premium;
        op.request.side = k == 0 ? market::Side::Buy : market::Side::Sell;
        op.request.type = k == 2 ? market::OrderType::Stop : market::OrderType::Limit;
        op.request.limit_price = k == 0 ? 1.5 : k == 1 ? 2.0 : kNaN;
        op.request.stop_price = k == 2 ? 1.2 : kNaN;
        if (k > 0) op.request.parent_ref = refs[0];
        REQUIRE(j.record_op(op, QDateTime::currentMSecsSinceEpoch()));
        j.mark_dispatched(op.op_id, QDateTime::currentMSecsSinceEpoch(), ids[k]);
    }
}

// The broker's report of that bracket's stop, held under its entry, with these conditions.
market::OrderUpdate stop_report(std::optional<market::PriceTrigger> trigger, bool unread = false) {
    auto u = report_of("o-stop", "702", trigger, unread);
    u.details->side = market::Side::Sell;
    u.details->type = market::OrderType::Market;
    u.details->limit_price = kNaN;
    u.details->stop_price = kNaN;
    u.details->parent_broker_id = "700";
    u.perm_ref = "5551702";
    return u;
}

}  // namespace

TEST_CASE("an amend of a trigger's level lands only when the broker reports that level", "[trading][trigger][ib]") {
    // TWS lists the bracket from the first reconcile on: the entry working, its exits held under it in one OCA group, with
    // their conditions.
    constexpr int kClient = 17;    // OrderRig's client id
    constexpr int kOpenPerm = 25;  // each leg its own permanent id, as IB gives them
    auto target_frame = child_open_frame(701, kClient, "o-target", 700, "77");
    target_frame[kOpenType] = "LMT";
    target_frame[kOpenLmt] = "2.0";
    target_frame[kOpenAux] = "";
    target_frame[kOpenPerm] = "5551701";
    auto stop_frame = child_open_frame(702, kClient, "o-stop", 700, "77");
    stop_frame[kOpenType] = "MKT";  // B10's shape: a market exit that waits for the underlying
    stop_frame[kOpenAux] = "";
    stop_frame[kOpenPerm] = "5551702";
    const QList<QList<QByteArray>> open{
        open_order_frame(700, kClient, "o-entry", "Submitted", false, 5551700),
        with_conditions(target_frame, {"1", "1", "a", "1", "600.0", "900001", "SMART", "8", "0", "0"}),
        with_conditions(stop_frame, {"1", "1", "a", "0", "582.5", "900001", "SMART", "8", "0", "0"})};
    SvcRig rig({}, [](swa::orders::OrderJournal& j) { seed_option_bracket(j, test_trigger()); }, open);
    REQUIRE(rig.client_id == kClient);
    const bool all_working = wait_for([&] {
        for (const char* ref : {"o-entry", "o-target", "o-stop"}) {
            const auto* o = rig.svc->order(ref);
            if (!o || o->state != market::OrderState::Working) return false;
        }
        return true;
    });
    REQUIRE(all_working);
    REQUIRE_FALSE(rig.svc->order("o-stop")->changed_outside);
    // The router knows the option's contract (in the app, it resolved it again for the order ticket or the chart).
    rig.contract_script = [&](const QList<QByteArray>& f) {
        if (f.value(5) != "OPT") return false;
        const int req = f.value(2).toInt();
        rig.server.send_frame(option_details_frame(req, f.value(13), 111, 900001));  // on TESTU, the conId the exits watch
        rig.server.send_frame({"52", "1", num(req)});
        return true;
    };
    const QDate expiry(2026, 12, 28);
    Instrument option;
    option.id = 2;
    option.code = market::symbology::occ_compact({"TESTU", expiry, 'C', 500.0});
    option.kind = InstrumentKind::Option;
    option.expiry = expiry;
    option.strike = 500;
    option.right = QChar('C');
    option.multiplier = 100;
    option.option_root = "TESTU";
    std::optional<market::BrokerContract> known;
    rig.router->resolve(option, [&](market::BrokerContract bc) { known = bc; });
    REQUIRE(wait_for([&] { return known.has_value(); }));
    REQUIRE(known->ref == "111");
    // B10: a level moves only while the app sees the underlying live from the broker that watches it.
    hub::QuoteSnapshot und;
    und.instrument = 42;
    und.bid = 583.00;
    und.ask = 583.04;
    und.last = 583.02;
    und.quote_time = und.time = QDateTime::currentMSecsSinceEpoch();
    und.quote_origin = und.last_origin = hub::FieldOrigin::Stream;
    und.live = true;
    und.provider = "ib";
    und.quote_provider = "ib";
    rig.hub.publish(hub::SnapshotTopic{42}, und);

    auto amend = rig.svc->amend_draft("o-stop", 10, kNaN, kNaN);
    REQUIRE(amend);
    REQUIRE(amend->request.trigger);
    amend->request.trigger->price = 581;
    amend->request.contract.ladder.tiers = {{0, 0.01}};  // the journal doesn't keep the contract's tick rule
    QSet<QString> acks;
    for (const auto& i : rig.svc->validate(*amend)) {
        UNSCOPED_INFO(i.code.toStdString() << ": " << i.text.toStdString());
        if (i.level == swa::orders::Issue::Warning) acks.insert(i.code);
    }
    QVector<swa::orders::Issue> why_not;
    const auto c = rig.svc->confirm(*amend, acks, &why_not);
    for (const auto& i : why_not) UNSCOPED_INFO("confirm: " << int(i.level) << " " << i.code.toStdString() << ": " << i.text.toStdString());
    REQUIRE(c);
    REQUIRE(rig.svc->submit(*c).sent);
    const bool written = wait_for([&] { return !rig.sent("3").isEmpty(); });
    UNSCOPED_INFO("stop: " << int(rig.svc->order("o-stop")->state) << " " << rig.svc->order("o-stop")->message.toStdString());
    REQUIRE(written);
    const auto modify = rig.sent("3").back();
    CHECK(modify.value(1) == "702");
    CHECK(modify.value(kPlaceParent) == "700");
    CHECK(modify.mid(kPlaceConditions, 5) == QList<QByteArray>{"1", "1", "a", "0", "581.0"});
    REQUIRE(wait_for([&] { return rig.svc->order("o-stop")->state == market::OrderState::PendingReplace; }));
    auto pending = [&] {
        const auto* o = rig.svc->order("o-stop");
        return o->state == market::OrderState::PendingReplace && o->pending_amend.has_value();
    };
    // A report from before the modify (the old level) says nothing about it.
    rig.hub.publish(market::OrdersTopic{"ib"}, stop_report(test_trigger()));
    swa_test::spin(100);
    CHECK(pending());
    CHECK(rig.svc->order("o-stop")->request.trigger->price == Catch::Approx(582.5));
    auto moved = test_trigger();
    moved.price = 581;
    SECTION("conditions the app can't read beside the new level: not the amend") {
        rig.hub.publish(market::OrdersTopic{"ib"}, stop_report(moved, true));
        swa_test::spin(100);
        CHECK(pending());
    }
    SECTION("the new level: the amend landed") {
        rig.hub.publish(market::OrdersTopic{"ib"}, stop_report(moved));
        REQUIRE(wait_for([&] { return !pending(); }));
        const auto* o = rig.svc->order("o-stop");
        CHECK(o->state == market::OrderState::Working);
        CHECK(o->request.trigger->price == Catch::Approx(581));
        CHECK(o->request.trigger->symbol == "TESTU");
        CHECK_FALSE(o->changed_outside);
    }
}

TEST_CASE("conditions changed outside the app are known again after a restart, from the journal and from a reconcile", "[trading][trigger][ib]") {
    SECTION("the journal recorded the broker's report") {
        SvcRig rig({}, [](swa::orders::OrderJournal& j) {
            seed_order(j, "ref-j", "700", std::nullopt);
            j.append_update("ref-j", report_of("ref-j", "700", test_trigger()), "op-ref-j");
        });
        REQUIRE(wait_for([&] { return rig.svc->order("ref-j") != nullptr; }));
        CHECK(rig.svc->order("ref-j")->changed_outside);
        CHECK(rig.svc->order("ref-j")->conditions_outside);
    }
    SECTION("the journal recorded conditions the app can't read") {
        SvcRig rig({}, [](swa::orders::OrderJournal& j) {
            seed_order(j, "ref-u", "700", test_trigger());
            j.append_update("ref-u", report_of("ref-u", "700", std::nullopt, true), "op-ref-u");
        });
        REQUIRE(wait_for([&] { return rig.svc->order("ref-u") != nullptr; }));
        CHECK(rig.svc->order("ref-u")->conditions_outside);
    }
    SECTION("the journal recorded the app's own trigger") {
        SvcRig rig({}, [](swa::orders::OrderJournal& j) {
            seed_order(j, "ref-k", "700", test_trigger());
            j.append_update("ref-k", report_of("ref-k", "700", test_trigger()), "op-ref-k");
        });
        REQUIRE(wait_for([&] { return rig.svc->order("ref-k") != nullptr; }));
        CHECK_FALSE(rig.svc->order("ref-k")->changed_outside);
        REQUIRE(rig.svc->order("ref-k")->request.trigger);
    }
    SECTION("a reconcile reads TWS's open order with a condition added there") {
        SvcRig rig({}, [](swa::orders::OrderJournal& j) { seed_order(j, "ref-r", "700", std::nullopt); });
        rig.open_orders = {with_conditions(open_order_frame(700, rig.client_id, "ref-r", "Submitted"),
                                           {"1", "1", "a", "0", "582.5", "900001", "SMART", "8", "0", "0"})};
        rig.svc->reconcile("ib");
        REQUIRE(wait_for([&] {
            const auto* o = rig.svc->order("ref-r");
            return o && o->changed_outside;
        }));
        CHECK(rig.svc->order("ref-r")->conditions_outside);
        CHECK(market::same_trigger(rig.svc->order("ref-r")->request.trigger, test_trigger()));
    }
}

TEST_CASE("a trigger is journaled with its order, bound by the confirmation's hash, and read back whole or not at all", "[trading][trigger]") {
    market::OrderRequest r;
    r.broker = "ib";
    r.account = "DU0000001";
    r.instrument.code = "TESTA";
    r.quantity = 1;
    r.limit_price = 1.5;
    const QJsonObject plain = swa::orders::request_to_json(r);
    CHECK_FALSE(plain.contains("trigger"));  // an order without one: the payload, and its hash, are as before
    const QByteArray plain_hash = swa::orders::payload_hash(market::OrderOp::Place, r, {});

    r.trigger = test_trigger();
    const QJsonObject with = swa::orders::request_to_json(r);
    REQUIRE(with.contains("trigger"));
    const auto back = swa::orders::request_from_json(with);
    REQUIRE(back.trigger);
    CHECK(market::same_trigger(back.trigger, r.trigger));
    CHECK(back.trigger->instrument == 42);
    CHECK(back.trigger->symbol == "TESTU");
    const QByteArray hash = swa::orders::payload_hash(market::OrderOp::Place, r, {});
    CHECK(hash != plain_hash);
    auto moved = r;
    moved.trigger->price = 581;
    CHECK(swa::orders::payload_hash(market::OrderOp::Place, moved, {}) != hash);  // the confirmed level is bound
    auto midpoint = r;
    midpoint.trigger->method = market::TriggerMethod::Last;
    CHECK(swa::orders::payload_hash(market::OrderOp::Place, midpoint, {}) != hash);

    SECTION("a trigger that can't be read in full is kept, incomplete, so nothing sends the order without it") {
        QJsonObject broken = with;
        QJsonObject t = broken["trigger"].toObject();
        SECTION("its level is missing") { t.remove("price"); }
        SECTION("its contract isn't text") { t["ref"] = 900001; }
        SECTION("its method is unknown") { t["method"] = "bid"; }
        broken["trigger"] = t;
        const auto b = swa::orders::request_from_json(broken);
        REQUIRE(b.trigger);
        CHECK(b.trigger->contract_ref.isEmpty());
        CHECK_FALSE(market::valid_price(b.trigger->price));
        market::OrderOp op;
        op.kind = market::OrderOp::Amend;
        op.request = b;
        CHECK(market::op_problem(op, 0, {}, 0, 0, {}, true).contains("incomplete"));
    }
}

TEST_CASE("an IB option bracket on the option's own price is read back as TWS holds it, and its stop modified as one", "[trading][bracket][option][ib]") {
    constexpr int kClient = 17;
    constexpr int kOpenPerm = 25;
    auto target_frame = child_open_frame(701, kClient, "o-target", 700, "77");
    target_frame[kOpenType] = "LMT";
    target_frame[kOpenLmt] = "2.0";
    target_frame[kOpenAux] = "";
    target_frame[kOpenPerm] = "5551701";
    auto stop_frame = child_open_frame(702, kClient, "o-stop", 700, "77");  // a plain STP at 1.2, no condition
    stop_frame[kOpenPerm] = "5551702";
    const QList<QList<QByteArray>> open{open_order_frame(700, kClient, "o-entry", "Submitted", false, 5551700), target_frame, stop_frame};
    SvcRig rig({}, [](swa::orders::OrderJournal& j) { seed_premium_bracket(j); }, open);
    REQUIRE(rig.client_id == kClient);
    const bool all_working = wait_for([&] {
        for (const char* ref : {"o-entry", "o-target", "o-stop"}) {
            const auto* o = rig.svc->order(ref);
            if (!o || o->state != market::OrderState::Working) return false;
        }
        return true;
    });
    REQUIRE(all_working);
    for (const char* ref : {"o-entry", "o-target", "o-stop"}) {
        const auto* o = rig.svc->order(ref);
        CHECK(o->request.exit_basis == market::ExitBasis::Premium);
        CHECK_FALSE(o->request.trigger);
        CHECK_FALSE(o->changed_outside);
    }
    CHECK(rig.svc->bracket_problem("ob-1").isEmpty());
    resolve_test_option(rig);
    auto amend = rig.svc->amend_draft("o-stop", 10, kNaN, 1.25);
    REQUIRE(amend);
    amend->request.contract.ladder.tiers = {{0, 0.01}};  // the journal doesn't keep the contract's tick rule
    QSet<QString> acks;
    for (const auto& i : rig.svc->validate(*amend)) {
        UNSCOPED_INFO(i.code.toStdString() << ": " << i.text.toStdString());
        if (i.level == swa::orders::Issue::Warning) acks.insert(i.code);
    }
    QVector<swa::orders::Issue> why_not;
    const auto c = rig.svc->confirm(*amend, acks, &why_not);
    for (const auto& i : why_not) UNSCOPED_INFO("confirm: " << int(i.level) << " " << i.code.toStdString() << ": " << i.text.toStdString());
    REQUIRE(c);
    REQUIRE(rig.svc->submit(*c).sent);
    const bool written = wait_for([&] { return !rig.sent("3").isEmpty(); });
    UNSCOPED_INFO("stop: " << int(rig.svc->order("o-stop")->state) << " " << rig.svc->order("o-stop")->message.toStdString());
    REQUIRE(written);
    const auto modify = rig.sent("3").back();
    CHECK(modify.value(1) == "702");
    CHECK(modify.value(18) == "STP");
    CHECK(modify.value(20) == "1.25");
    CHECK(modify.value(kPlaceParent) == "700");
    CHECK(modify.value(kPlaceConditions) == "0");  // still no condition
    // TWS reports the stop at its new price: the amend landed.
    auto u = report_of("o-stop", "702", std::nullopt);
    u.details->side = market::Side::Sell;
    u.details->type = market::OrderType::Stop;
    u.details->limit_price = kNaN;
    u.details->stop_price = 1.25;
    u.details->parent_broker_id = "700";
    u.perm_ref = "5551702";
    rig.hub.publish(market::OrdersTopic{"ib"}, u);
    REQUIRE(wait_for([&] {
        const auto* o = rig.svc->order("o-stop");
        return o->state == market::OrderState::Working && !o->pending_amend && o->request.stop_price == Catch::Approx(1.25);
    }));
}

TEST_CASE("an IB option bracket whose exit TWS holds without its condition is never changed, and can still be cancelled", "[trading][bracket][option][ib]") {
    constexpr int kClient = 17;
    constexpr int kOpenPerm = 25;
    auto target_frame = child_open_frame(701, kClient, "o-target", 700, "77");
    target_frame[kOpenType] = "LMT";
    target_frame[kOpenLmt] = "2.0";
    target_frame[kOpenAux] = "";
    target_frame[kOpenPerm] = "5551701";
    auto stop_frame = child_open_frame(702, kClient, "o-stop", 700, "77");
    stop_frame[kOpenType] = "MKT";
    stop_frame[kOpenAux] = "";
    stop_frame[kOpenPerm] = "5551702";
    int with_trigger = 2;
    SECTION("its stop alone") { with_trigger = 1; }
    SECTION("both exits") { with_trigger = 0; }
    if (with_trigger == 1) target_frame = with_conditions(target_frame, {"1", "1", "a", "1", "600.0", "900001", "SMART", "8", "0", "0"});
    const QList<QList<QByteArray>> open{open_order_frame(700, kClient, "o-entry", "Submitted", false, 5551700), target_frame, stop_frame};
    SvcRig rig({}, [with_trigger](swa::orders::OrderJournal& j) { seed_option_bracket(j, test_trigger(), with_trigger); }, open);
    REQUIRE(rig.client_id == kClient);
    const bool all_working = wait_for([&] {
        for (const char* ref : {"o-entry", "o-target", "o-stop"}) {
            const auto* o = rig.svc->order(ref);
            if (!o || o->state != market::OrderState::Working) return false;
        }
        return true;
    });
    REQUIRE(all_working);
    // TWS holds what the journal says: nothing changed outside the app, but the group isn't one the app places.
    CHECK_FALSE(rig.svc->order("o-stop")->changed_outside);
    CHECK_FALSE(rig.svc->order("o-stop")->request.trigger);
    CHECK(rig.svc->order("o-stop")->request.exit_basis == market::ExitBasis::Underlying);  // written before the key
    CHECK_FALSE(rig.svc->bracket_problem("ob-1").isEmpty());
    resolve_test_option(rig);
    const auto entry = rig.svc->amend_draft("o-entry", 10, 1.45);
    REQUIRE(entry);
    const auto list = rig.svc->validate(*entry);
    CHECK(std::any_of(list.cbegin(), list.cend(), [](const swa::orders::Issue& i) {
        return i.code == "bracket.amend.shape" && i.level == swa::orders::Issue::Refusal;
    }));
    swa::orders::Draft cancel;
    cancel.kind = market::OrderOp::Cancel;
    cancel.target_ref = "o-entry";
    for (const auto& i : rig.svc->validate(cancel)) CHECK(i.level != swa::orders::Issue::Refusal);
    REQUIRE(rig.svc->cancel("o-entry").sent);
    REQUIRE(wait_for([&] { return !rig.sent("4").isEmpty(); }));
    CHECK(rig.sent("4").back().value(2) == "700");
}

TEST_CASE("an IB reconcile asked for while one runs gets its own, not the earlier answer", "[ib][orders][bracket]") {
    OrderRig rig;
    QList<QByteArray> held;  // the first reconcile's executions request, answered later
    rig.script = [&](const QList<QByteArray>& f) {
        const QByteArray id = f.value(0);
        if (id == "16") rig.server.send_frame({"53", "1"});
        else if (id == "99") rig.server.send_frame({"102"});
        else if (id == "7") held.push_back(f.value(2));
    };
    std::optional<market::ReconcileResult> a, b;
    rig.router->reconcile([&](market::ReconcileResult r) { a = r; });
    REQUIRE(wait_for([&] { return rig.sent("16").size() == 1 && held.size() == 1; }));
    rig.router->reconcile([&](market::ReconcileResult r) { b = r; });
    swa_test::spin(50);
    CHECK(rig.sent("16").size() == 1);  // nothing new while the first runs
    rig.server.send_frame({"55", "1", held[0]});
    REQUIRE(wait_for([&] { return a.has_value(); }));
    CHECK_FALSE(b.has_value());  // not the first one's answer
    REQUIRE(wait_for([&] { return rig.sent("16").size() == 2 && held.size() == 2; }));
    rig.server.send_frame({"55", "1", held[1]});
    REQUIRE(wait_for([&] { return b.has_value(); }));
    CHECK(b->ok);
}
