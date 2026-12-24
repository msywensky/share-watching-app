// SPDX-License-Identifier: Apache-2.0
// SWA tests: the broker conformance suite (broker_conformance.hpp) over every order router: the demo broker in both
// amend models, and IbOrderRouter with IbAccount over a scripted FakeIbServer. Synthetic only.
#include "broker_conformance.hpp"

#include "demo/demo_broker.hpp"
#include "ib/ib.hpp"
#include "ib/ib_account.hpp"
#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ib/ib_orders.hpp"
#include "market/symbology.hpp"
#include "restart_equivalence.hpp"
#include "store/stores.hpp"
#include "test_ib_support.hpp"

using namespace swa;

namespace {

using Suite = void (*)(swa_test::BrokerTarget&);

void run_demo(bool replace_mode, bool premium_option_brackets = true, bool exit_cancel_cancels_other = false,
              Suite suite = swa_test::broker_conformance) {
    hub::DataHub hub;
    demo::DemoBroker::Options o;
    o.replace_mode = replace_mode;
    o.premium_option_brackets = premium_option_brackets;
    o.exit_cancel_cancels_other = exit_cancel_cancels_other;
    o.fill_interval_ms = 0;
    demo::DemoBroker broker(hub, o);
    broker.set_quote_fn([](const Instrument&) -> std::optional<std::pair<double, double>> { return std::pair{10.00, 10.05}; });
    broker.start();
    swa_test::spin(20);
    swa_test::BrokerTarget t;
    t.hub = &hub;
    t.router = &broker;
    t.account = o.account;
    t.stock.code = "AAA";
    t.stock.id = 1;
    t.working_price = 9.50;
    t.stop_working_price = 11.00;
    t.option.code = "AAA260116C00010000";
    t.option.id = 2;
    t.option.kind = InstrumentKind::Option;
    t.option.exchange = "USOPT";
    t.option.multiplier = 100;
    t.option_working_price = 9.50;
    t.fill = [&broker](const QString& id, const QString&, double qty, double price) { broker.fill(id, qty, price); };
    t.correct = [&broker](const QString& exec_id, double qty) { broker.correct_execution(exec_id, qty); };
    suite(t);
    broker.stop();
}

QByteArray num(qint64 v) { return QByteArray::number(v); }

// A synthetic option's contract details, as TWS answers a request by its OCC local symbol (test_ib_orders.cpp).
QList<QByteArray> option_details_frame(int req_id, const QByteArray& local, qint64 con_id) {
    const auto occ = market::symbology::parse_occ(QString::fromLatin1(local));
    if (!occ) return {};
    const QByteArray root = occ->root.toLatin1();
    return {"10", num(req_id), root, "OPT", occ->expiry.toString("yyyyMMdd").toLatin1(), QByteArray::number(occ->strike, 'g', 12),
            QByteArray(1, occ->right.toLatin1()), "SMART", "USD", local, root, root, num(con_id), "0.01", "100", "LMT,MKT",
            "SMART,CBOE", "1", "1000", "Synthetic Inc", "", occ->expiry.toString("yyyyMM").toLatin1(), "", "", "", "US/Eastern",
            "tradinghours", "liquid", "", "0", "0", "0", root, "STK", "32,32", "", "", "1", "1", "1"};
}

QList<QByteArray> details_frame(int req_id) {
    return {"10", num(req_id), "TESTA", "STK", "", "0", "", "SMART", "USD", "TESTA", "MKT", "TESTA", "111", "0.01", "", "LMT,MKT",
            "SMART,NYSE", "1", "0", "Synthetic Inc", "NYSE", "", "", "", "", "US/Eastern", "tradinghours", "liquid", "", "", "0", "0",
            "TESTA", "STK", "4563,4564", "", "COMMON", "0.0001", "0.0001", "1"};
}
QList<QByteArray> exec_frame(int order_id, int client_id, const QByteArray& ref, const QByteArray& exec_id, double qty, double price) {
    return {"11", "-1", num(order_id), "111", "TESTA", "STK", "", "0", "", "", "SMART", "USD", "TESTA", "NMS",
            exec_id, "20261209  10:15:00", "DU0000001", "NASDAQ", "BOT", QByteArray::number(qty), QByteArray::number(price),
            num(5551234 + order_id), num(client_id), "0", QByteArray::number(qty), QByteArray::number(price), ref, "", "", "", "1", ""};
}

// A fake TWS that acknowledges orders, cancels them, fills them on request and answers the reconciliation.
struct IbTarget {
    swa_test::FakeIbServer server;
    hub::DataHub hub;
    swa_test::TempStores stores;
    market::BrokerContractCache cache{*stores.user};
    std::unique_ptr<ib::IbClient> client;
    std::unique_ptr<ib::IbContracts> contracts;
    std::unique_ptr<ib::IbAccount> account;
    std::unique_ptr<ib::IbOrderRouter> router;
    QHash<int, QByteArray> refs;
    QHash<int, double> qty, filled;
    QHash<int, QByteArray> limit;
    // Brackets (B3), as TWS does them: an order written with transmit false waits until an order of its group transmits;
    // a child (parentId) is PreSubmitted until its parent fills; the parent's cancel takes its children; a child's full
    // fill or its cancel cancels its siblings (the OCA group).
    QHash<int, int> parent;
    QList<int> untransmitted;
    QSet<int> done;
    int execs{0};
    void status(int oid, const QByteArray& st) {
        server.send_frame({"3", num(oid), st, QByteArray::number(filled.value(oid)), QByteArray::number(qty.value(oid) - filled.value(oid)),
                           "0", num(5551234 + oid), num(parent.value(oid)), "0", num(client_id), "", "0.0"});
    }
    // What TWS says about a stock order in a reconcile, and after a modify it took (the exits of a bracket aren't listed).
    void open_order(int oid) {
        auto o = swa_test::open_order_frame(oid, client_id, refs.value(oid), "Submitted", false, 5551234 + oid);
        o[14] = QByteArray::number(qty.value(oid));
        o[16] = limit.value(oid);
        server.send_frame(o);
    }
    void cancelled(int oid) {
        if (done.contains(oid)) return;
        done.insert(oid);
        server.send_frame({"4", "2", num(oid), "202", "Order Canceled - reason:", ""});
    }
    void filled_fully(int oid) {
        done.insert(oid);
        if (const int p = parent.value(oid); p > 0) {
            for (auto it = parent.cbegin(); it != parent.cend(); ++it)
                if (it.value() == p && it.key() != oid) cancelled(it.key());
        } else {
            for (auto it = parent.cbegin(); it != parent.cend(); ++it)
                if (it.value() == oid && !done.contains(it.key())) status(it.key(), "Submitted");  // released
        }
    }
    int client_id{17};
    bool confirm_modify{false};  // an openOrder after a modify: it is what confirms an amend to the order service

    IbTarget() {
        REQUIRE(server.listen());
        server.on_frame = [this](const QList<QByteArray>& f) {
            const QByteArray id = f.value(0);
            if (id == "9") {
                const int req = f.value(2).toInt();
                if (f.value(5) == "OPT") server.send_frame(option_details_frame(req, f.value(13), 7001));
                else server.send_frame(details_frame(req));
                server.send_frame({"52", "1", num(req)});
            } else if (id == "91") {
                server.send_frame({"93", f.value(1), "2", "0", "0.0001", "1", "0.01"});
            } else if (id == "3" && f.value(84) == "0") {
                const int oid = f.value(1).toInt();
                const bool modify = refs.contains(oid);
                refs.insert(oid, f.value(26));
                qty.insert(oid, f.value(17).toDouble());
                limit.insert(oid, f.value(19));
                if (modify && confirm_modify) open_order(oid);
                if (const int p = f.value(28).toInt(); p > 0) parent.insert(oid, p);
                if (f.value(27) == "0") {  // transmit false: held in TWS
                    untransmitted.push_back(oid);
                    return;
                }
                QList<int> group = untransmitted;
                untransmitted.clear();
                if (!modify) group.push_back(oid);
                else group = {oid};
                for (int g : group) {
                    const int p = parent.value(g);
                    status(g, p > 0 && !done.contains(p) && filled.value(p) < qty.value(p) ? "PreSubmitted" : "Submitted");
                }
            } else if (id == "4") {
                const int oid = f.value(2).toInt();
                if (done.contains(oid)) {  // already cancelled or filled: TWS says it can't be cancelled
                    server.send_frame({"4", "2", num(oid), "10148",
                                       "OrderId " + num(oid) + " that needs to be cancelled cannot be cancelled, state: Cancelled.", ""});
                    return;
                }
                // A child's cancel takes its siblings first (the exits are one OCA group), as TWS did on paper with the
                // parent filled. With the parent unfilled it is expected, not yet seen: the fake doesn't assume it.
                if (const int p = parent.value(oid); p > 0 && filled.value(p) > 0)
                    for (auto it = parent.cbegin(); it != parent.cend(); ++it)
                        if (it.value() == p && it.key() != oid) cancelled(it.key());
                cancelled(oid);
                for (auto it = parent.cbegin(); it != parent.cend(); ++it)
                    if (it.value() == oid && filled.value(oid) <= 0) cancelled(it.key());
            } else if (id == "16") {
                for (auto it = refs.cbegin(); it != refs.cend(); ++it) {
                    if (done.contains(it.key()) || parent.contains(it.key())) continue;
                    open_order(it.key());
                    status(it.key(), "Submitted");
                }
                server.send_frame({"53", "1"});
            } else if (id == "99") {
                server.send_frame({"102"});
            } else if (id == "7") {
                server.send_frame({"55", "1", f.value(2)});
            }
        };
        ib::Config c;
        c.port = server.port();
        c.heartbeat_ms = 100000;
        c.reconnect = {50, 200, 2.0, 0, 400};
        client = std::make_unique<ib::IbClient>(c, hub);
        contracts = std::make_unique<ib::IbContracts>(*client, cache);
        account = std::make_unique<ib::IbAccount>(*client, hub);
        router = std::make_unique<ib::IbOrderRouter>(*client, *contracts, hub);
        client->start();
        account->start();
        for (int waited = 0; waited < 4000 && !client->connected(); waited += 20) swa_test::spin(20);
        REQUIRE(client->connected());
    }
    ~IbTarget() {
        account->stop();
        client->stop();
    }
};

}  // namespace

TEST_CASE("the demo broker conforms (amend keeps the id)", "[trading][conformance]") { run_demo(false); }

TEST_CASE("the demo broker conforms (amend replaces the order)", "[trading][conformance]") { run_demo(true); }

TEST_CASE("the demo broker conforms without option brackets on the option's own price", "[trading][conformance]") { run_demo(false, false); }

TEST_CASE("the demo broker conforms when one exit's cancel takes the other (as IB)", "[trading][conformance]") { run_demo(false, true, true); }

namespace {

void run_ib(bool premium_option_brackets, Suite suite = swa_test::broker_conformance) {
    IbTarget ib;
    ib.confirm_modify = suite != swa_test::broker_conformance;
    ib.router->set_premium_option_brackets(premium_option_brackets);
    swa_test::BrokerTarget t;
    t.hub = &ib.hub;
    t.router = ib.router.get();
    t.account = "DU0000001";
    t.stock.code = "TESTA";
    t.stock.primary_exchange = "NYSE";
    t.working_price = 1.5;
    t.stop_working_price = 2.5;
    const QDate expiry(2027, 1, 15);
    t.option.code = market::symbology::occ_compact({"TESTA", expiry, 'C', 100.0});
    t.option.id = 41;
    t.option.kind = InstrumentKind::Option;
    t.option.exchange = "USOPT";
    t.option.expiry = expiry;
    t.option.strike = 100;
    t.option.right = QChar('C');
    t.option.multiplier = 100;
    t.option.option_root = "TESTA";
    t.option_working_price = 1.5;
    t.fill = [&ib](const QString& id, const QString& ref, double qty, double price) {
        const int oid = id.toInt();
        const QByteArray exec_id = QByteArray("0000e") + num(++ib.execs) + ".0001.01";
        const double done = ib.filled[oid] += qty;
        const double left = ib.qty.value(oid) - done;
        ib.server.send_frame(exec_frame(oid, ib.client_id, ref.toLatin1(), exec_id, qty, price));
        ib.server.send_frame({"59", "1", exec_id, "1.0", "USD", "1.7976931348623157E308", "1.7976931348623157E308", "0"});
        ib.server.send_frame({"3", num(oid), left > 0 ? "Submitted" : "Filled", QByteArray::number(done), QByteArray::number(left),
                              QByteArray::number(price), num(5551234 + oid), num(ib.parent.value(oid)), QByteArray::number(price),
                              num(ib.client_id), "", "0.0"});
        if (left <= 0) ib.filled_fully(oid);
    };
    t.correct = [&ib](const QString& exec_id, double qty) {
        // IB's correction: the same id up to the last period, a higher suffix.
        const QByteArray next = exec_id.left(exec_id.lastIndexOf('.') + 1).toLatin1() + "02";
        const int oid = ib.refs.isEmpty() ? 0 : ib.refs.keys().front();
        ib.server.send_frame(exec_frame(oid, ib.client_id, ib.refs.value(oid), next, qty, 1.5));
    };
    // TWS cancels the other exit with one (the exits are one OCA group; IB paper, 2026-12-22): the router says so.
    CHECK(ib.router->capabilities().exit_cancel_cancels_other);
    CHECK_FALSE(ib.router->capabilities().cancel_cancels_bracket);  // the entry is never in the group
    suite(t);
}

}  // namespace

TEST_CASE("the IB router conforms over a scripted TWS", "[trading][conformance][ib]") { run_ib(false); }

// Decision 0020: option brackets on the option's own price are off on IB until the QB1 paper spike confirms them; with the
// switch on, the router passes the same suite, the premium section included.
TEST_CASE("the IB router conforms over a scripted TWS with option brackets on the option's own price", "[trading][conformance][ib]") {
    run_ib(true);
}

// The same routers under OrderService: what the journal gives after a restart is what the running app held (DE9).
TEST_CASE("the demo broker's orders are the same after a restart (amend keeps the id)", "[trading][conformance][equivalence]") {
    run_demo(false, true, false, swa_test::restart_equivalence);
}

TEST_CASE("the demo broker's orders are the same after a restart (amend replaces the order)", "[trading][conformance][equivalence]") {
    run_demo(true, true, false, swa_test::restart_equivalence);
}

TEST_CASE("IB orders are the same after a restart, over a scripted TWS", "[trading][conformance][ib][equivalence]") {
    run_ib(false, swa_test::restart_equivalence);
}
