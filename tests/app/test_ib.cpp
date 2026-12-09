// SPDX-License-Identifier: Apache-2.0
// SWA tests: the IB adapters (docs/ib-alpaca-trading-plan.md, Phase 4). Synthetic only: a scripted FakeIbServer,
// a made-up account id, no recorded IB traffic.
#include "ib/ib.hpp"
#include "ib/ib_client.hpp"
#include "test_ib_support.hpp"
#include "test_support.hpp"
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

TEST_CASE("the IB registry entry declares its fields and no data features yet", "[ib]") {
    const auto e = ib::registry_entry();
    CHECK(e.id == "ib");
    CHECK(e.name == "Interactive Brokers");
    CHECK(e.features == 0);
    QStringList keys;
    for (const auto& f : e.fields) keys << f.key;
    CHECK(keys == QStringList{"host", "port", "client_id", "auto_connect", "allow_remote"});
    market::BrokerSettings s;
    s.values = {{"host", "127.0.0.1"}, {"port", 7497}};
    CHECK(e.configured(s));
    s.values["port"] = 0;
    CHECK_FALSE(e.configured(s));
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
