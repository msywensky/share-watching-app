// SPDX-License-Identifier: Apache-2.0
// The Interactive Brokers registry entry: settings fields, factory and Test connection. In Phase 4 the
// instance only keeps the connection (status, accounts, heartbeat); history, live data, the chain, the
// account and orders are added by Phases 5 to 8.
#include <QDebug>
#include <QTimer>

#include "base/base.hpp"
#include "ib/ib.hpp"
#include "ib/ib_client.hpp"

namespace swa::ib {

Config config_from(const QHash<QString, QVariant>& v) {
    Config c;
    const QString host = v.value("host").toString().trimmed();
    if (!host.isEmpty()) c.host = host;
    const int port = v.value("port").toInt();
    if (port > 0 && port < 65536) c.port = quint16(port);
    if (v.contains("client_id") && v.value("client_id").toInt() >= 0) c.client_id = v.value("client_id").toInt();
    c.allow_remote = v.value("allow_remote").toBool();
    return c;
}

namespace {

class IbInstance final : public market::BrokerInstance {
public:
    IbInstance(const Config& cfg, const market::BrokerContext& ctx) : client_(cfg, *ctx.hub) {}
    ~IbInstance() override { client_.stop(); }
    void start() override { client_.start(); }
    void stop() override { client_.stop(); }
    IbClient& client() { return client_; }

private:
    IbClient client_;
};

// One handshake: connects, negotiates the version, starts the API, reads the accounts, disconnects.
void test_connection(const market::BrokerSettings& s, std::function<void(bool, QString)> done) {
    const Config cfg = config_from(s.values);
    if (cfg.is_remote() && !cfg.allow_remote) {
        done(false, cfg.host + " is not this computer. Allow a remote host in these settings first, and use a protected connection (an SSH tunnel).");
        return;
    }
    auto* owner = new QObject();
    auto* conn = new ibproto::Connection(owner);
    auto finished = std::make_shared<bool>(false);
    auto finish = [owner, conn, done, finished](bool ok, const QString& msg) {
        if (*finished) return;
        *finished = true;
        conn->disconnect();
        conn->close();
        owner->deleteLater();
        done(ok, msg);
    };
    QObject::connect(conn, &ibproto::Connection::ready, owner, [conn, cfg, finish] {
        QStringList parts;
        bool paper = false, live = false;
        for (const QString& a : conn->accounts()) {
            const auto kind = classify_account(a);
            paper = paper || kind == hub::BrokerPaper::Paper;
            live = live || kind == hub::BrokerPaper::Live;
            parts << base::mask_account(a);
        }
        finish(true, QString("Connected to %1:%2, server version %3, %4 account %5.")
                         .arg(cfg.host).arg(cfg.port).arg(conn->server_version())
                         .arg(paper && !live ? "paper" : live && !paper ? "live" : "unrecognised")
                         .arg(parts.join(", ")));
    });
    QObject::connect(conn, &ibproto::Connection::closed, owner, [cfg, finish](const QString& why, bool protocol) {
        finish(false, protocol ? "Connected, but " + why
                               : QString("Cannot connect to %1:%2 (%3). Is TWS or IB Gateway running with Enable ActiveX and Socket Clients on, "
                                         "and 127.0.0.1 trusted?").arg(cfg.host).arg(cfg.port).arg(why));
    });
    QTimer::singleShot(10000, owner, [finish] { finish(false, "No answer within 10 s. Check the port and that the API socket is enabled."); });
    ibproto::Connection::Options o;
    o.client_id = test_client_id(cfg.client_id);  // never the app's own id (see kTestClientId)
    conn->open(cfg.host, cfg.port, o);
}

}  // namespace

market::BrokerEntry registry_entry() {
    using market::BrokerField;
    market::BrokerEntry e;
    e.id = kId;
    e.name = "Interactive Brokers";
    e.features = 0;      // History, Live, OptionChain, Account and Orders are added by Phases 5 to 8
    e.default_rank = 0;  // wins over Alpaca once it provides a feature
    e.fields = {
        {"host", "Host", "127.0.0.1",
         "TWS or IB Gateway on this computer. In TWS: Edit → Global Configuration → API → Settings: Enable ActiveX and Socket Clients on, "
         "Read-Only API off (only needed for trading), 127.0.0.1 in Trusted IPs.",
         BrokerField::Kind::Text, false, {}, "127.0.0.1"},
        {"port", "Port", "", "TWS paper 7497, TWS live 7496, Gateway paper 4002, Gateway live 4001.", BrokerField::Kind::Number, false, {}, 7497},
        {"client_id", "Client ID", "", "Each app instance needs its own. Test connection uses 9999 (9998 if this is 9999).", BrokerField::Kind::Number, false, {}, 17},
        {"auto_connect", "Connect at start", "", "Connect to IB when the app starts (--ib does it for one run).", BrokerField::Kind::Bool, false, {}, false},
        {"allow_remote", "Allow a remote host", "",
         "The IB API is not encrypted. Allow a host other than this computer only through a protected connection (an SSH tunnel). "
         "A remote connection is data only: trading stays disabled.",
         BrokerField::Kind::Bool, false, {}, false},
    };
    e.configured = [](const market::BrokerSettings& s) { return !s.text("host").isEmpty() && s.value("port").toInt() > 0; };
    e.create = [](const market::BrokerSettings& s, const market::BrokerContext& ctx) -> std::unique_ptr<market::BrokerInstance> {
        return std::make_unique<IbInstance>(config_from(s.values), ctx);
    };
    e.test = test_connection;
    return e;
}

}  // namespace swa::ib
