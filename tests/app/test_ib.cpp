// SPDX-License-Identifier: Apache-2.0
// SWA tests: the IB adapters (docs/ib-alpaca-trading-plan.md, Phase 4). Synthetic only: a scripted FakeIbServer,
// a made-up account id, no recorded IB traffic.
#include "ib/ib.hpp"
#include "ib/ib_client.hpp"
#include "ib/ib_pacer.hpp"
#include "test_ib_support.hpp"
#include "test_support.hpp"
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>

#include "ui/app_context.hpp"
#include "ui/dialogs.hpp"
#include "ui/main_window.hpp"

using namespace swa;

namespace {

ib::Config fast_config(quint16 port) {
    ib::Config c;
    c.port = port;
    c.heartbeat_ms = 100000;  // off unless a test turns it on
    c.reconnect = {50, 200, 2.0, 0, 400};
    return c;
}

QString state_of(hub::DataHub& hub) {
    const auto st = hub.last(hub::BrokerStatusTopic{ib::kId});
    return st ? st->state : QString();
}

bool wait_for(const std::function<bool()>& cond, int ms = 3000) {
    for (int waited = 0; waited < ms && !cond(); waited += 20) swa_test::spin(20);
    return cond();
}

}  // namespace

TEST_CASE("account numbers are classified as paper, live or unknown", "[ib]") {
    CHECK(ib::classify_account("DU0000001") == hub::BrokerPaper::Paper);
    CHECK(ib::classify_account("DUR000001") == hub::BrokerPaper::Paper);
    CHECK(ib::classify_account("U0000001") == hub::BrokerPaper::Live);
    CHECK(ib::classify_account("F0000001") == hub::BrokerPaper::Unknown);
    CHECK(ib::classify_account("") == hub::BrokerPaper::Unknown);
    CHECK(ib::classify_account("U") == hub::BrokerPaper::Unknown);
}

TEST_CASE("only this computer is a loopback host", "[ib]") {
    CHECK(ib::is_loopback("127.0.0.1"));
    CHECK(ib::is_loopback("localhost"));
    CHECK(ib::is_loopback("::1"));
    CHECK_FALSE(ib::is_loopback("192.168.1.20"));
    CHECK_FALSE(ib::is_loopback("tws.example.com"));
    ib::Config c;
    CHECK(c.trading_allowed());
    c.host = "192.168.1.20";
    CHECK_FALSE(c.trading_allowed());
}

TEST_CASE("the IB settings become a connection config", "[ib]") {
    const ib::Config c = ib::config_from({{"host", " 127.0.0.1 "}, {"port", 4002}, {"client_id", 31}, {"allow_remote", true}});
    CHECK(c.host == "127.0.0.1");
    CHECK(c.port == 4002);
    CHECK(c.client_id == 31);
    CHECK(c.allow_remote);
    const ib::Config d = ib::config_from({});
    CHECK(d.port == 7497);
    CHECK(d.client_id == 17);
    CHECK_FALSE(d.allow_remote);
    CHECK(ib::config_from({{"port", 99999}}).port == 7497);  // out of range: the default
}

TEST_CASE("the IB registry entry declares its fields and provides stock history, live data, the option chain and the account", "[ib]") {
    const auto e = ib::registry_entry();
    CHECK(e.id == "ib");
    CHECK(e.name == "Interactive Brokers");
    CHECK(e.features == (market::History | market::Live | market::OptionChain | market::Account | market::Orders));
    CHECK(e.default_rank == 0);
    QStringList keys;
    for (const auto& f : e.fields) keys << f.key;
    CHECK(keys == QStringList{"host", "port", "client_id", "auto_connect", "market_data_lines", "delayed_data", "allow_remote"});
    // The defaults always fill in an address, so IB counts as configured only once it connects at start.
    market::BrokerSettings s;
    s.values = {{"host", "127.0.0.1"}, {"port", 7497}, {"auto_connect", false}};
    CHECK_FALSE(e.configured(s));
    s.values["auto_connect"] = true;
    CHECK(e.configured(s));
    s.values["port"] = 0;
    CHECK_FALSE(e.configured(s));
    // Lines and delayed data reach the config.
    const auto cfg = ib::config_from({{"market_data_lines", 300}, {"delayed_data", false}});
    CHECK(cfg.market_data_lines == 300);
    CHECK_FALSE(cfg.delayed_data);
    CHECK(ib::config_from({}).market_data_lines == 100);
    CHECK(ib::config_from({}).delayed_data);
}

TEST_CASE("the client connects, publishes its status and masks nothing it was not asked to", "[ib]") {
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    hub::DataHub hub;
    ib::IbClient client(fast_config(server.port()), hub);
    client.start();
    REQUIRE(wait_for([&] { return state_of(hub) == "connected"; }));
    CHECK(client.state() == ib::IbClient::State::Connected);
    CHECK(client.server_version() == 178);
    CHECK(client.accounts() == QStringList{"DU0000001"});
    CHECK(client.trading_allowed());
    const auto st = *hub.last(hub::BrokerStatusTopic{ib::kId});
    CHECK(st.server_version == "178");
    REQUIRE(st.accounts.size() == 1);
    CHECK(st.accounts[0].paper == hub::BrokerPaper::Paper);
    CHECK(ui::MainWindow::broker_status_text("Interactive Brokers", st) == QString::fromUtf8("Interactive Brokers: connected · paper DU•••001"));
    client.stop();
    CHECK(state_of(hub) == "off");
    CHECK(client.state() == ib::IbClient::State::Off);
}

TEST_CASE("the client reconnects after the server drops it", "[ib]") {
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    hub::DataHub hub;
    ib::IbClient client(fast_config(server.port()), hub);
    client.start();
    REQUIRE(wait_for([&] { return client.connections() == 1; }));
    server.drop();
    REQUIRE(wait_for([&] { return client.connections() == 2; }));
    CHECK(state_of(hub) == "connected");
    CHECK(server.connections == 2);
    client.stop();
}

TEST_CASE("a heartbeat that gets no answer makes the client reconnect", "[ib]") {
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    server.answer_heartbeat = false;
    hub::DataHub hub;
    ib::Config cfg = fast_config(server.port());
    cfg.heartbeat_ms = 100;
    cfg.heartbeat_timeout_ms = 100;
    ib::IbClient client(cfg, hub);
    client.start();
    REQUIRE(wait_for([&] { return client.connections() >= 2; }, 5000));
    CHECK(server.heartbeats >= 1);
    client.stop();
}

TEST_CASE("a heartbeat that is answered keeps the connection", "[ib]") {
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    server.answer_heartbeat = true;
    hub::DataHub hub;
    ib::Config cfg = fast_config(server.port());
    cfg.heartbeat_ms = 100;
    cfg.heartbeat_timeout_ms = 200;
    ib::IbClient client(cfg, hub);
    client.start();
    REQUIRE(wait_for([&] { return client.connections() == 1; }));
    REQUIRE(wait_for([&] { return server.heartbeats >= 3; }, 5000));
    CHECK(client.connections() == 1);
    CHECK(state_of(hub) == "connected");
    client.stop();
}

TEST_CASE("a server version we do not speak is refused and retried slowly", "[ib]") {
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    server.reply_version = 179;
    hub::DataHub hub;
    ib::IbClient client(fast_config(server.port()), hub);
    client.start();
    REQUIRE(wait_for([&] { return state_of(hub) == "refused"; }));
    const auto st = *hub.last(hub::BrokerStatusTopic{ib::kId});
    CHECK(st.message.contains("179"));
    CHECK(client.state() == ib::IbClient::State::Refused);
    CHECK(client.connections() == 0);
    // The refusal retry is 400 ms in this config: it tries again, still refused, and keeps going.
    REQUIRE(wait_for([&] { return server.connections >= 2; }, 3000));
    client.stop();
}

TEST_CASE("a remote host is refused unless the owner opted in", "[ib]") {
    hub::DataHub hub;
    ib::Config cfg;
    cfg.host = "192.0.2.10";  // a documentation address
    ib::IbClient client(cfg, hub);
    client.start();
    CHECK_FALSE(client.running());
    CHECK(state_of(hub) == "refused");
    CHECK(hub.last(hub::BrokerStatusTopic{ib::kId})->message.contains("not this computer"));
    CHECK_FALSE(client.trading_allowed());
}

TEST_CASE("Test connection reports the version and the account kind, or why it cannot connect", "[ib]") {
    const auto e = ib::registry_entry();
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    market::BrokerSettings s;
    s.values = {{"host", "127.0.0.1"}, {"port", int(server.port())}, {"client_id", 40}};
    QString msg;
    bool ok = false, finished = false;
    e.test(s, [&](bool o, QString m) {
        ok = o;
        msg = m;
        finished = true;
    });
    REQUIRE(wait_for([&] { return finished; }));
    CHECK(ok);
    CHECK(msg.contains("server version 178"));
    CHECK(msg.contains("paper"));
    CHECK_FALSE(msg.contains("DU0000001"));  // masked
    // Not the configured client id: IB would drop the app's own session on that id.
    bool saw_start = false;
    for (const auto& f : server.received)
        if (f.value(0) == "71") {
            saw_start = true;
            CHECK(f.value(2).toInt() == ib::kTestClientId);
        }
    CHECK(saw_start);
    CHECK(ib::test_client_id(40) == ib::kTestClientId);
    CHECK(ib::test_client_id(ib::kTestClientId) != ib::kTestClientId);

    // Nothing listens here.
    quint16 dead = 0;
    {
        QTcpServer probe;
        REQUIRE(probe.listen(QHostAddress::LocalHost, 0));
        dead = probe.serverPort();
    }
    s.values["port"] = int(dead);
    finished = false;
    e.test(s, [&](bool o, QString m) {
        ok = o;
        msg = m;
        finished = true;
    });
    REQUIRE(wait_for([&] { return finished; }, 8000));
    CHECK_FALSE(ok);
    CHECK(msg.contains("Cannot connect"));

    s.values["host"] = "192.0.2.10";
    finished = false;
    e.test(s, [&](bool o, QString m) {
        ok = o;
        msg = m;
        finished = true;
    });
    REQUIRE(finished);  // refused at once, without a connection attempt
    CHECK_FALSE(ok);
}

// ---------------------------------------------------------------- pacing

namespace {

market::RequestScheduler::Request paced(const QString& key, const QString& contract) {
    market::RequestScheduler::Request r;
    r.dedupe = key;
    r.group = contract;
    r.kind = ib::kPacedHistorical;
    return r;
}

}  // namespace

TEST_CASE("the IB scheduler rules are 45 messages a second and 40 open requests", "[ib]") {
    const auto r = ib::IbPacer::scheduler_rules();
    CHECK(r.rate_per_minute == 2700);
    CHECK(r.burst == Catch::Approx(45));
    CHECK(r.max_in_flight == 40);
    CHECK(r.default_pause_s == 60);
}

TEST_CASE("an identical historical request waits 15 seconds", "[ib]") {
    qint64 clock = 1'000'000;
    ib::IbPacer pacer({}, [&clock] { return clock; });
    const auto a = paced("AAPL|1h|2d", "AAPL");
    CHECK(pacer.admission(a) == 0);
    pacer.on_sent(a);
    CHECK(pacer.admission(a) == 15000);
    clock += 14000;
    CHECK(pacer.admission(a) == 1000);
    clock += 1000;
    CHECK(pacer.admission(a) == 0);
    CHECK(pacer.admission(paced("AAPL|1h|3d", "AAPL")) == 0);  // a different request is not identical
}

TEST_CASE("no more than five requests for one contract in two seconds", "[ib]") {
    qint64 clock = 1'000'000;
    ib::IbPacer pacer({}, [&clock] { return clock; });
    for (int i = 0; i < 5; ++i) {
        const auto r = paced(QString("AAPL|%1").arg(i), "AAPL");
        REQUIRE(pacer.admission(r) == 0);
        pacer.on_sent(r);
        clock += 100;
    }
    const auto sixth = paced("AAPL|5", "AAPL");
    CHECK(pacer.admission(sixth) == 1500);  // the first of the five was 500 ms ago: wait out its two seconds
    CHECK(pacer.admission(paced("MSFT|0", "MSFT")) == 0);  // another contract is free
    clock += 1500;
    CHECK(pacer.admission(sixth) == 0);
}

TEST_CASE("no more than sixty historical requests in ten minutes", "[ib]") {
    qint64 clock = 1'000'000;
    ib::IbPacer::Limits lim;
    ib::IbPacer pacer(lim, [&clock] { return clock; });
    for (int i = 0; i < 60; ++i) {
        const auto r = paced(QString("S%1|x").arg(i), QString("S%1").arg(i));  // all different, so only the rolling rule counts
        REQUIRE(pacer.admission(r) == 0);
        pacer.on_sent(r);
        clock += 1000;
    }
    const auto next = paced("S60|x", "S60");
    CHECK(pacer.admission(next) == 600000 - 60000);  // the first request is 60 s old
    clock += 540000;
    CHECK(pacer.admission(next) == 0);
}

TEST_CASE("background requests use at most 40 of the 60, and a chart's still go", "[ib]") {
    qint64 clock = 1'000'000;
    ib::IbPacer pacer({}, [&clock] { return clock; });
    auto request = [](int i, int priority) {
        auto r = paced(QString("S%1|x").arg(i), QString("S%1").arg(i));
        r.priority = priority;
        return r;
    };
    for (int i = 0; i < 40; ++i) {
        const auto r = request(i, market::PanelRefresh);
        REQUIRE(pacer.admission(r) == 0);
        pacer.on_sent(r);
        clock += 1000;
    }
    CHECK(pacer.admission(request(40, market::PanelRefresh)) == 600000 - 40000);  // until the first is ten minutes old
    CHECK(pacer.admission(request(40, market::Background)) == 600000 - 40000);
    for (const int p : {int(market::Interactive), int(market::VisibleBackfill), int(market::Conversion)})
        CHECK(pacer.admission(request(40, p)) == 0);
    for (int i = 40; i < 60; ++i) {  // the charts' share
        const auto r = request(i, market::Interactive);
        REQUIRE(pacer.admission(r) == 0);
        pacer.on_sent(r);
        clock += 1000;
    }
    CHECK(pacer.admission(request(60, market::Interactive)) == 600000 - 60000);  // the whole limit holds for charts too
    CHECK(pacer.admission(request(60, market::PanelRefresh)) == 600000 - 40000);  // twenty more have to expire
    clock += 600000 - 40000;
    CHECK(pacer.admission(request(60, market::PanelRefresh)) == 0);
}

namespace {
// IB's scheduler and pacer over a fake transport, with the background share down to one request.
struct PacedQueue {
    std::shared_ptr<swa_test::FakeHttp::Shared> http;
    ib::IbPacer pacer;
    std::unique_ptr<market::RequestScheduler> queue;
    int done = 0;
    PacedQueue() {
        ib::IbPacer::Limits l;
        l.background_max = 1;
        l.contract_window_ms = 300;
        l.identical_ms = 20;
        pacer.set_limits(l);
        auto t = std::make_unique<swa_test::FakeHttp>();
        http = t->shared;
        http->handler = [](const market::HttpRequest&) { return swa_test::http(200, "{}"); };
        auto rules = ib::IbPacer::scheduler_rules();
        rules.default_pause_s = 0;
        queue = std::make_unique<market::RequestScheduler>(std::move(t), rules);
        pacer.attach(*queue);
    }
    void submit(const QString& key, const QString& contract, int priority) {
        auto r = paced(key, contract);
        r.priority = priority;
        r.build = [key](const market::RequestScheduler::Request&) { return market::HttpRequest{QUrl("https://ib.test/" + key)}; };
        queue->submit(std::move(r), [this](const market::HttpResponse&) { ++done; });
    }
    int sent(const QString& key) { return http->count_path("/" + key); }
    // Uses up the background share, and leaves one background request waiting for the rolling ten minutes.
    void hold_one_background() {
        submit("bg0", "B0", market::PanelRefresh);
        submit("bg1", "B1", market::PanelRefresh);
        REQUIRE(swa_test::wait_until([&] { return done == 1; }));
        swa_test::spin(50);
        REQUIRE(queue->queued() == 1);
    }
};
}  // namespace

TEST_CASE("a held background request doesn't delay the rest of a chart's requests", "[ib][scheduler]") {
    PacedQueue q;
    q.hold_one_background();
    // More than five for one contract: the others wait for the contract's own short window, not for the background one's.
    for (int i = 0; i < 8; ++i) q.submit(QString("chart%1").arg(i), "C", market::Interactive);
    CHECK(swa_test::wait_until([&] { return q.done == 9; }, 4000));
    CHECK(q.sent("bg1") == 0);
}

TEST_CASE("a chart that asks for what a background request already waits for takes it along", "[ib][scheduler]") {
    PacedQueue q;
    q.hold_one_background();
    q.submit("bg1", "B1", market::Interactive);  // the same request, e.g. the symbol's head timestamp
    CHECK(swa_test::wait_until([&] { return q.done == 3; }, 4000));  // one answer for both
    CHECK(q.sent("bg1") == 1);
}

TEST_CASE("a request raised while it was under way keeps its new priority when it has to be sent again", "[ib][scheduler]") {
    PacedQueue q;
    int refused = 0;
    q.http->delay = [](const market::HttpRequest&) { return 100; };
    q.http->handler = [&](const market::HttpRequest&) { return swa_test::http(refused++ == 0 ? 429 : 200, "{}"); };
    q.submit("bars", "C", market::PanelRefresh);
    REQUIRE(swa_test::wait_until([&] { return q.sent("bars") == 1; }));
    SECTION("by its contract") { q.queue->raise("C", market::Interactive); }
    SECTION("by a chart asking for the same") { q.submit("bars", "C", market::Interactive); }
    CHECK(swa_test::wait_until([&] { return q.sent("bars") == 2 && q.done >= 1; }, 4000));
}

TEST_CASE("requests that are not paced historical requests are never held", "[ib]") {
    ib::IbPacer pacer;
    market::RequestScheduler::Request r;
    r.dedupe = "x";
    for (int i = 0; i < 100; ++i) {
        CHECK(pacer.admission(r) == 0);
        pacer.on_sent(r);
    }
}

// ---------------------------------------------------------------- contract resolution

#include "ib/ib_contracts.hpp"
#include "market/symbology.hpp"

namespace {

// A contractDetails frame (the layout seen at v178), synthetic values.
QList<QByteArray> details_frame(int req_id, const QString& symbol, const QString& sec_type, const QString& local,
                                qint64 con_id, const QString& last_times = {}, const QString& strike = "0",
                                const QString& right = {}, const QString& multiplier = {}) {
    auto b = [](const QString& s) { return s.toLatin1(); };
    return {"10", b(QString::number(req_id)), b(symbol), b(sec_type), b(last_times), b(strike), b(right), "SMART", "USD", b(local),
            "MKT", b(symbol), b(QString::number(con_id)), "0.01", b(multiplier), "LMT,MKT", "SMART,NYSE", "1", "0", "Synthetic Inc",
            sec_type == "STK" ? "NYSE" : "", "", "", "", "", "US/Eastern", "tradinghours", "20261210:0930-20261210:1600", "", "",
            "0", "0", symbol.toLatin1(), "STK", "4563,4563", "", "COMMON", "0.0001", "0.0001", "1"};
}

struct ContractRig {
    swa_test::FakeIbServer server;
    hub::DataHub hub;
    swa_test::TempStores stores;
    market::BrokerContractCache cache{*stores.user};
    ib::IbClient client;
    std::unique_ptr<ib::IbContracts> contracts;
    QList<QList<QByteArray>> requests;
    ContractRig() : client(fast_config(listen_port()), hub) {
        contracts = std::make_unique<ib::IbContracts>(client, cache);
        server.on_frame = [this](const QList<QByteArray>& f) {
            if (f.value(0) == "9") requests.push_back(f);
        };
        client.start();
        REQUIRE(wait_for([&] { return client.state() == ib::IbClient::State::Connected; }));
    }
    quint16 listen_port() {
        REQUIRE(server.listen());
        return server.port();
    }
    ~ContractRig() { client.stop(); }
};

Instrument stock_instrument(const QString& code, const QString& venue = "NASDAQ") {
    Instrument in;
    in.id = 1;
    in.code = code;
    in.primary_exchange = venue;
    return in;
}

}  // namespace

TEST_CASE("an instrument becomes the contract IB is asked for", "[ib]") {
    const auto s = ib::IbContracts::request_for(stock_instrument("AAPL"));
    REQUIRE(s);
    CHECK(s->sec_type == "STK");
    CHECK(s->symbol == "AAPL");
    CHECK(s->exchange == "SMART");
    CHECK(s->currency == "USD");
    CHECK(s->primary_exchange == "NASDAQ");
    CHECK(ib::IbContracts::request_for(stock_instrument("BRK.B", "NYSE"))->symbol == "BRK B");  // IB writes a share class with a space
    CHECK(ib::IbContracts::request_for(stock_instrument("AAPL", "SOMEWHERE"))->primary_exchange.isEmpty());
    CHECK(ib::IbContracts::request_for(stock_instrument("ABC-P")) == std::nullopt);  // a form we do not convert
    Instrument opt = stock_instrument("AAPL261218C00250000");
    opt.kind = InstrumentKind::Option;
    const auto o = ib::IbContracts::request_for(opt);
    REQUIRE(o);
    CHECK(o->sec_type == "OPT");
    CHECK(o->local_symbol == "AAPL  261218C00250000");
    opt.code = "not an option";
    CHECK(ib::IbContracts::request_for(opt) == std::nullopt);
}

TEST_CASE("a contract is resolved once, cached for the day, and concurrent callers share the request", "[ib]") {
    ContractRig rig;
    rig.server.on_frame = [&rig](const QList<QByteArray>& f) {
        if (f.value(0) != "9") return;
        rig.requests.push_back(f);
        const int id = f.value(2).toInt();
        rig.server.send_frame(details_frame(id, "TESTA", "STK", "TESTA", 7771));
        rig.server.send_frame({"52", "1", QByteArray::number(id)});
    };
    std::optional<ib::ResolvedContract> a, b;
    bool a_done = false, b_done = false;
    const Instrument in = stock_instrument("TESTA", "NYSE");
    rig.contracts->resolve(in, [&](auto rc) { a = rc; a_done = true; });
    rig.contracts->resolve(in, [&](auto rc) { b = rc; b_done = true; });
    REQUIRE(wait_for([&] { return a_done && b_done; }));
    REQUIRE(a);
    REQUIRE(b);
    CHECK(rig.requests.size() == 1);  // merged
    CHECK(a->contract.con_id == 7771);
    CHECK(a->contract.exchange == "SMART");
    CHECK(a->min_tick == Catch::Approx(0.01));
    CHECK(a->market_rule_ids == "4563,4563");
    CHECK(a->time_zone_id == "US/Eastern");
    CHECK(a->liquid_hours.startsWith("20261210"));
    // The request carried the symbol, SMART, USD and the primary exchange.
    const auto& f = rig.requests[0];
    CHECK(f.value(4) == "TESTA");
    CHECK(f.value(5) == "STK");
    CHECK(f.value(10) == "SMART");
    CHECK(f.value(11) == "NYSE");
    CHECK(f.value(12) == "USD");

    // Stored in broker_contract.
    const auto row = rig.stores.user->broker_contract("ib", "TESTA");
    REQUIRE(row);
    CHECK(row->ref == "7771");
    CHECK(row->tradable);

    // Asked again: served from the cache, nothing is sent.
    std::optional<ib::ResolvedContract> c;
    bool c_done = false;
    rig.contracts->resolve(in, [&](auto rc) { c = rc; c_done = true; });
    CHECK_FALSE(c_done);  // a cache hit is delivered later on the GUI thread too, like an answer from IB
    REQUIRE(wait_for([&] { return c_done; }));
    REQUIRE(c);
    CHECK(c->contract.con_id == 7771);
    CHECK(rig.requests.size() == 1);
}

TEST_CASE("an option is asked for by its padded OCC symbol and the exact local symbol picks the answer", "[ib]") {
    ContractRig rig;
    rig.server.on_frame = [&rig](const QList<QByteArray>& f) {
        if (f.value(0) != "9") return;
        rig.requests.push_back(f);
        const int id = f.value(2).toInt();
        // Two answers; only one has the local symbol that was asked for.
        rig.server.send_frame(details_frame(id, "TESTA", "OPT", "TESTA 261218C00250000", 9001, "20261218 16:15:00 US/Eastern", "250", "C", "100"));
        rig.server.send_frame(details_frame(id, "TESTA", "OPT", "TESTA1261218C00250000", 9002, "20261218 16:15:00 US/Eastern", "250", "C", "10"));
        rig.server.send_frame({"52", "1", QByteArray::number(id)});
    };
    Instrument opt = stock_instrument("TESTA261218C00250000");
    opt.kind = InstrumentKind::Option;
    std::optional<ib::ResolvedContract> rc;
    bool done = false;
    rig.contracts->resolve(opt, [&](auto r) { rc = r; done = true; });
    REQUIRE(wait_for([&] { return done; }));
    REQUIRE(rc);
    CHECK(rc->contract.con_id == 9001);
    CHECK(rc->contract.multiplier == "100");
    CHECK(rc->contract.local_symbol == "TESTA 261218C00250000");
    REQUIRE(rig.requests.size() == 1);
    CHECK(rig.requests[0].value(5) == "OPT");
    CHECK(rig.requests[0].value(13) == "TESTA 261218C00250000");  // localSymbol
}

TEST_CASE("an unknown contract, an ambiguous one and a lost connection resolve to nothing and are not cached", "[ib]") {
    ContractRig rig;
    SECTION("no security definition") {
        rig.server.on_frame = [&rig](const QList<QByteArray>& f) {
            if (f.value(0) == "9") rig.server.send_frame({"4", "2", f.value(2), "200", "No security definition has been found for the request", ""});
        };
        std::optional<ib::ResolvedContract> rc = ib::ResolvedContract{};
        bool done = false;
        rig.contracts->resolve(stock_instrument("NOPE"), [&](auto r) { rc = r; done = true; });
        REQUIRE(wait_for([&] { return done; }));
        CHECK_FALSE(rc);
        CHECK_FALSE(rig.stores.user->broker_contract("ib", "NOPE"));
    }
    SECTION("two answers that cannot be told apart") {
        rig.server.on_frame = [&rig](const QList<QByteArray>& f) {
            if (f.value(0) != "9") return;
            const int id = f.value(2).toInt();
            rig.server.send_frame(details_frame(id, "TWIN", "STK", "TWIN", 1));
            rig.server.send_frame(details_frame(id, "TWIN", "STK", "TWIN", 2));
            rig.server.send_frame({"52", "1", QByteArray::number(id)});
        };
        std::optional<ib::ResolvedContract> rc = ib::ResolvedContract{};
        bool done = false;
        rig.contracts->resolve(stock_instrument("TWIN"), [&](auto r) { rc = r; done = true; });
        REQUIRE(wait_for([&] { return done; }));
        CHECK_FALSE(rc);
        CHECK_FALSE(rig.stores.user->broker_contract("ib", "TWIN"));
    }
    SECTION("the connection drops while waiting") {
        rig.server.on_frame = [&rig](const QList<QByteArray>& f) {
            if (f.value(0) == "9") rig.server.drop();
        };
        std::optional<ib::ResolvedContract> rc = ib::ResolvedContract{};
        bool done = false;
        rig.contracts->resolve(stock_instrument("GONE"), [&](auto r) { rc = r; done = true; });
        REQUIRE(wait_for([&] { return done; }));
        CHECK_FALSE(rc);
    }
}

TEST_CASE("resolving without a connection answers nothing at once", "[ib]") {
    hub::DataHub hub;
    swa_test::TempStores stores;
    market::BrokerContractCache cache(*stores.user);
    ib::IbClient client(fast_config(1), hub);  // never started
    ib::IbContracts contracts(client, cache);
    std::optional<ib::ResolvedContract> rc = ib::ResolvedContract{};
    bool done = false;
    contracts.resolve(stock_instrument("AAPL"), [&](auto r) { rc = r; done = true; });
    REQUIRE(wait_for([&] { return done; }));
    CHECK_FALSE(rc);
    CHECK(contracts.requests_sent() == 0);
}

TEST_CASE("an instrument IB cannot be asked for resolves to nothing without a request", "[ib]") {
    ContractRig rig;
    bool done = false;
    std::optional<ib::ResolvedContract> rc = ib::ResolvedContract{};
    rig.contracts->resolve(stock_instrument("ABC-P"), [&](auto r) { rc = r; done = true; });
    CHECK_FALSE(done);  // never completes inside resolve()
    REQUIRE(wait_for([&] { return done; }));
    CHECK_FALSE(rc);
    CHECK(rig.contracts->requests_sent() == 0);
}

// Hidden: resolve real contracts through IbContracts on a paper TWS. Needs SWA_IB_LIVE_PORT; read-only.
TEST_CASE("a real paper TWS resolves a stock and an option", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    hub::DataHub hub;
    swa_test::TempStores stores;
    market::BrokerContractCache cache(*stores.user);
    ib::Config cfg;
    cfg.port = quint16(port);
    cfg.client_id = 99;
    ib::IbClient client(cfg, hub);
    ib::IbContracts contracts(client, cache);
    client.start();
    REQUIRE(wait_for([&] { return client.state() == ib::IbClient::State::Connected; }, 10000));
    for (const QString& a : client.accounts()) REQUIRE(a.startsWith("DU"));

    std::optional<ib::ResolvedContract> aapl;
    bool done = false;
    contracts.resolve(stock_instrument("AAPL"), [&](auto r) { aapl = r; done = true; });
    REQUIRE(wait_for([&] { return done; }, 15000));
    REQUIRE(aapl);
    CHECK(aapl->contract.con_id > 0);
    CHECK(aapl->contract.sec_type == "STK");
    CHECK(aapl->min_tick > 0);
    CHECK_FALSE(aapl->liquid_hours.isEmpty());
    CHECK_FALSE(aapl->time_zone_id.isEmpty());

    // An option by its padded OCC symbol: the first Friday more than a week out, at a strike near the money
    // is unknown here, so ask for a round strike and accept "no such contract" without failing.
    Instrument opt = stock_instrument("AAPL261211C00200000");
    opt.kind = InstrumentKind::Option;
    std::optional<ib::ResolvedContract> o;
    done = false;
    contracts.resolve(opt, [&](auto r) { o = r; done = true; });
    REQUIRE(wait_for([&] { return done; }, 15000));
    if (o) {
        CHECK(o->contract.sec_type == "OPT");
        CHECK(o->contract.local_symbol == "AAPL  261211C00200000");
        CHECK(o->contract.multiplier == "100");
    } else {
        WARN("the option contract AAPL 261211 200 C is not available now (expired or not listed)");
    }
    client.stop();
}

TEST_CASE("Settings → Brokers offers the IB fields and saves them", "[ib][ui][brokers]") {
    swa_test::TempStores ts;
    market::BrokerRegistry reg;
    reg.add(ib::registry_entry());
    ui::AppContext ctx;
    ctx.user = ts.user.get();
    ctx.brokers = &reg;
    ctx.history_provider = ctx.live_provider = "demo";
    ctx.brokers_changed = [] { return QString(); };
    ui::BrokersPage page(ctx);
    auto* host = qobject_cast<QLineEdit*>(page.field("ib", "host"));
    REQUIRE(host);
    REQUIRE(page.field("ib", "port"));
    REQUIRE(page.field("ib", "client_id"));
    auto* auto_connect = qobject_cast<QCheckBox*>(page.field("ib", "auto_connect"));
    auto* allow_remote = qobject_cast<QCheckBox*>(page.field("ib", "allow_remote"));
    REQUIRE(auto_connect);
    REQUIRE(allow_remote);
    CHECK_FALSE(auto_connect->isChecked());
    CHECK_FALSE(allow_remote->isChecked());
    CHECK(page.test_button("ib"));
    CHECK(host->text() == "127.0.0.1");
    if (auto* port = qobject_cast<QSpinBox*>(page.field("ib", "port"))) port->setValue(4002);
    auto_connect->setChecked(true);
    page.save();
    const auto s = reg.settings("ib", *ts.user);
    CHECK(s.value("port").toInt() == 4002);
    CHECK(s.value("auto_connect").toBool());
    CHECK(ib::config_from(s.values).port == 4002);
    CHECK(reg.configured("ib", *ts.user));
}
