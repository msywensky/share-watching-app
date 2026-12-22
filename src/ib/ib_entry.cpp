// SPDX-License-Identifier: Apache-2.0
// The Interactive Brokers registry entry: settings fields, factory and Test connection. The instance keeps the
// connection (status, accounts, heartbeat) and, from Phase 5, stock history, live data, symbol search and the
// calendar; the option chain (Phase 6) and the account (Phase 7); orders come in Phase 8.
#include <QDebug>
#include <QTimer>

#include <utility>

#include "base/base.hpp"
#include "ib/ib.hpp"
#include "ib/ib_account.hpp"
#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ib/ib_history.hpp"
#include "ib/ib_live.hpp"
#include "ib/ib_options.hpp"
#include "ib/ib_orders.hpp"
#include "ib/ib_symbols.hpp"
#include "store/stores.hpp"

namespace swa::ib {

Config config_from(const QHash<QString, QVariant>& v) {
    Config c;
    const QString host = v.value("host").toString().trimmed();
    if (!host.isEmpty()) c.host = host;
    const int port = v.value("port").toInt();
    if (port > 0 && port < 65536) c.port = quint16(port);
    if (v.contains("client_id") && v.value("client_id").toInt() >= 0) c.client_id = v.value("client_id").toInt();
    c.allow_remote = v.value("allow_remote").toBool();
    const int lines = v.value("market_data_lines").toInt();
    if (lines > 0) c.market_data_lines = lines;
    if (v.contains("delayed_data")) c.delayed_data = v.value("delayed_data").toBool();
    return c;
}

namespace {

class IbInstance final : public market::BrokerInstance {
public:
    IbInstance(const Config& cfg, const market::BrokerContext& ctx) : client_(cfg, *ctx.hub) {
        account_ = std::make_unique<IbAccount>(client_, *ctx.hub);  // started by the portfolio service
        if (!ctx.user || !ctx.calendar) return;  // the connection only (status and accounts)
        cache_ = std::make_unique<market::BrokerContractCache>(*ctx.user);
        contracts_ = std::make_unique<IbContracts>(client_, *cache_);
        history_ = std::make_unique<IbHistoryProvider>(client_, *contracts_, *ctx.calendar, ctx.market);
        IbLiveProvider::Options lo;
        lo.lines = cfg.market_data_lines;
        lo.delayed_fallback = cfg.delayed_data;
        live_ = std::make_unique<IbLiveProvider>(client_, *contracts_, *ctx.hub, *ctx.calendar, lo, &history_->pacer(), ctx.user);
        symbols_ = std::make_unique<IbSymbolProvider>(client_, std::make_unique<market::QtHttpTransport>(ctx.parent));
        chain_ = std::make_unique<IbOptionChainProvider>(client_, *contracts_, *cache_, *ctx.calendar);
        router_ = std::make_unique<IbOrderRouter>(client_, *contracts_, *ctx.hub);
        // Decision 0020: option brackets on the option's own price, on at the owner's request (2026-12-22) for one paper
        // session that runs QB1's spike and checks Quick Trade's Option price and Stock price together. Paper accounts only
        // until QB1's answers are recorded in 0020 and accepted (a live sign-off doesn't cover this unverified shape).
        router_->set_premium_option_brackets(true);
        router_->set_premium_option_brackets_paper_only(true);
        // A calendar asked for before the connection is ready is fetched once it is.
        client_.on_ready([this](ibproto::Connection&) {
            QMetaObject::invokeMethod(history_.get(), [this] {
                auto pending = std::exchange(calendar_waiting_, {});
                for (auto& p : pending) fetch_calendar(p.from, p.to, std::move(p.done));
            }, Qt::QueuedConnection);
        });
    }
    ~IbInstance() override {
        if (account_) account_->stop();
        client_.stop();
    }
    void start() override { client_.start(); }
    void stop() override { client_.stop(); }
    market::IHistoryProvider* history() override { return history_.get(); }
    market::ILiveProvider* live() override { return live_.get(); }
    market::ISymbolProvider* symbols() override { return symbols_.get(); }
    market::IOptionChainProvider* chain() override { return chain_.get(); }
    market::IBrokerAccount* account() override { return account_.get(); }
    market::IOrderRouter* router() override { return router_.get(); }
    QString feed() const override { return {}; }
    IbClient& client() { return client_; }

    // IB's trading days: liquidHours of SPY, from a contract resolved at most twelve hours ago.
    void fetch_calendar(const QDate& from, const QDate& to, std::function<void(QVector<store::CalendarDay>)> done) override {
        if (!contracts_) {
            done({});
            return;
        }
        if (!client_.connected()) {
            calendar_waiting_.push_back({from, to, std::move(done)});
            return;
        }
        Instrument spy;
        spy.code = "SPY";
        spy.primary_exchange = "NYSE Arca";
        contracts_->resolve(spy, [from, to, done](std::optional<ResolvedContract> rc) {
            if (!rc) {
                done({});
                return;
            }
            if (!is_new_york_zone(rc->time_zone_id)) {
                qWarning().noquote() << "IB calendar: SPY trading hours are in" << rc->time_zone_id << "- not used";
                done({});
                return;
            }
            QVector<store::CalendarDay> days;
            for (const auto& d : parse_liquid_hours(rc->liquid_hours))
                if (d.date >= from && d.date <= to) days.push_back(d);
            qInfo().noquote() << "IB calendar:" << days.size() << "trading days from SPY liquid hours";
            done(days);
        }, 12LL * 3600 * 1000);
    }

private:
    struct CalendarRequest {
        QDate from, to;
        std::function<void(QVector<store::CalendarDay>)> done;
    };
    IbClient client_;
    std::unique_ptr<market::BrokerContractCache> cache_;
    std::unique_ptr<IbContracts> contracts_;
    std::unique_ptr<IbHistoryProvider> history_;
    std::unique_ptr<IbLiveProvider> live_;
    std::unique_ptr<IbSymbolProvider> symbols_;
    std::unique_ptr<IbOptionChainProvider> chain_;
    std::unique_ptr<IbAccount> account_;
    std::unique_ptr<IbOrderRouter> router_;
    QVector<CalendarRequest> calendar_waiting_;  // GUI thread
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
        finish(true, QString("Connected to %1:%2, server version %3, %4 account %5. To place orders, untick Read-Only API in "
                             "TWS or IB Gateway (API → Settings).")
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
    e.features = market::History | market::Live | market::OptionChain | market::Account | market::Orders;
    e.default_rank = 0;  // wins over Alpaca when configured
    e.reports_commission = true;
    e.market_db_file = store::kIbMarketDbFile;
    e.connect_hint = QObject::tr("Interactive Brokers: turn on “Connect at start” in Settings → Brokers, with TWS or IB Gateway running.");
    e.fields = {
        {"host", "Host", "127.0.0.1",
         "TWS or IB Gateway on this computer. In TWS: Edit → Global Configuration → API → Settings: Enable ActiveX and Socket Clients on, "
         "Read-Only API off (only needed for trading), 127.0.0.1 in Trusted IPs.",
         BrokerField::Kind::Text, false, {}, "127.0.0.1"},
        {"port", "Port", "", "TWS paper 7497, TWS live 7496, Gateway paper 4002, Gateway live 4001.", BrokerField::Kind::Number, false, {}, 7497},
        {"client_id", "Client ID", "", "Each app instance needs its own. Test connection uses 9999 (9998 if this is 9999).", BrokerField::Kind::Number, false, {}, 17},
        {"auto_connect", "Connect at start", "",
         "Connect to IB when the app starts, and use it for stock history and live data unless another broker is chosen below "
         "(--ib does it for one run).",
         BrokerField::Kind::Bool, false, {}, false},
        {"market_data_lines", "Market data lines", "",
         "How many symbols IB streams at once: 100 for most accounts, more with Quote Booster packs. Symbols beyond it are "
         "refreshed by snapshots.",
         BrokerField::Kind::Number, false, {}, 100},
        {"delayed_data", "Delayed data where not subscribed", "",
         "Show IB's delayed data (labelled delayed) for symbols without a real-time market data subscription. "
         "Real-time data is used wherever there is one.",
         BrokerField::Kind::Bool, false, {}, true},
        {"allow_remote", "Allow a remote host", "",
         "The IB API is not encrypted. Allow a host other than this computer only through a protected connection (an SSH tunnel). "
         "A remote connection is data only: trading stays disabled.",
         BrokerField::Kind::Bool, false, {}, false},
    };
    // The defaults (127.0.0.1, 7497) are always filled in, so a complete address alone does not mean the owner uses
    // IB: it counts as configured once it connects at start.
    e.configured = [](const market::BrokerSettings& s) {
        return !s.text("host").isEmpty() && s.value("port").toInt() > 0 && s.value("auto_connect").toBool();
    };
    e.create = [](const market::BrokerSettings& s, const market::BrokerContext& ctx) -> std::unique_ptr<market::BrokerInstance> {
        return std::make_unique<IbInstance>(config_from(s.values), ctx);
    };
    e.test = test_connection;
    return e;
}

}  // namespace swa::ib
