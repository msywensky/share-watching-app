// SPDX-License-Identifier: Apache-2.0
// The Alpaca registry entry: settings fields, factory and Test connection.
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>
#include <QWebSocket>

#include "alpaca/alpaca_providers.hpp"
#include "alpaca/alpaca_trading.hpp"
#include "base/base.hpp"
#include "market/registry.hpp"

namespace swa::alpaca {
namespace {

class AlpacaInstance final : public market::BrokerInstance {
public:
    AlpacaInstance(const Config& cfg, const market::BrokerContext& ctx, std::unique_ptr<market::HttpTransport> transport,
                   std::unique_ptr<market::HttpTransport> order_transport)
        : rest_(cfg, std::move(transport)),  // members: no QObject parent (the instance owns them)
          history_(rest_, *ctx.calendar),
          live_(rest_, *ctx.hub, *ctx.calendar),
          chain_(rest_, *ctx.calendar, ctx.user),
          hub_(*ctx.hub),
          user_(ctx.user),
          account_(rest_, *ctx.hub),
          router_(account_, rest_, *ctx.hub, user_, std::move(order_transport)) {
        base::add_secret(cfg.key_id);
        base::add_secret(cfg.secret);
        // The account's paper flag, from the trading host, goes to BrokerStatusTopic through the live provider (the one
        // publisher of that topic), so OrderService can tell paper from live.
        account_.set_on_account([this](const trading::AccountInfo& info) {
            const hub::BrokerAccountStatus status{info.account_number, trading::paper_of_host(rest_.config().trading_host())};
            live_.set_accounts(QVector<hub::BrokerAccountStatus>{status});
        });
        account_.set_generation_source([this] { return router_.connection_generation(); });
        QObject::connect(&rest_, &AlpacaRest::entitlement_changed, &rest_, [this](const QString& feed, const QString& message) {
            hub::BrokerStatus st;
            st.broker = kId;
            st.state = "refused";
            st.feed = feed;
            st.message = "feed " + feed + " not entitled: " + message;
            hub_.publish(hub::BrokerStatusTopic{kId}, st);
        });
    }
    ~AlpacaInstance() override { live_.stop(); }
    market::IHistoryProvider* history() override { return &history_; }
    market::ILiveProvider* live() override { return &live_; }
    market::IOptionChainProvider* chain() override { return &chain_; }
    market::IBrokerAccount* account() override { return &account_; }
    market::IOrderRouter* router() override { return &router_; }
    void start() override {
        qInfo().noquote() << "Alpaca:" << (rest_.config().paper() ? "paper" : "live") << "keys, plan" << rest_.config().plan << "feed"
                          << rest_.config().effective_feed() << "rate" << rest_.config().rate_per_minute << "/min";
        live_.start();
        refresh_assets();
    }
    void stop() override { live_.stop(); }
    void fetch_calendar(const QDate& from, const QDate& to, std::function<void(QVector<store::CalendarDay>)> done) override {
        rest_.calendar(from, to, std::move(done));
    }
    void fetch_symbols(std::function<void(QVector<Instrument>)> done) override {
        rest_.assets([done](QVector<Asset> assets, market::FetchError) {
            QVector<Instrument> out;
            out.reserve(assets.size());
            for (const auto& a : assets) {
                Instrument in;
                in.code = a.symbol;
                in.name = a.name;
                in.primary_exchange = a.exchange;
                out.push_back(in);
            }
            done(out);
        });
    }
    QString feed() const override { return rest_.config().effective_feed(); }
    AlpacaRest& rest() { return rest_; }

private:
    // Tradability cross-check: Alpaca's asset ids and tradable flags go to broker_contract (a cache,
    // refreshed at most daily).
    void refresh_assets() {
        if (!user_) return;
        market::BrokerContractCache cache(*user_);
        if (cache.get(kId, "SPY", 24LL * 3600000)) return;
        store::UserStore* user = user_;
        rest_.assets([user](QVector<Asset> assets, market::FetchError e) {
            if (e != market::FetchError::None || assets.isEmpty()) return;
            QVector<store::BrokerContractRow> rows;
            rows.reserve(assets.size());
            for (const auto& a : assets) rows.push_back({kId, a.symbol, a.id, a.tradable, QJsonObject{{"exchange", a.exchange}}, 0});
            user->put_broker_contracts(rows);
            qInfo().noquote() << "Alpaca: cached" << rows.size() << "asset ids";
        });
    }
    AlpacaRest rest_;
    AlpacaHistoryProvider history_;
    AlpacaLiveProvider live_;
    AlpacaOptionChainProvider chain_;
    hub::DataHub& hub_;
    store::UserStore* user_;
    trading::AlpacaAccount account_;     // A1: read-only
    trading::AlpacaOrderRouter router_;  // the order router (A0 foundations; stock orders from A3)
};

// One cheap authenticated REST call (a SIP/IEX snapshot of SPY, which also checks the feed is
// entitled) and an authentication on Alpaca's always-on test stream (another endpoint, so it doesn't
// take the account's stock-stream connection).
void test_connection(const market::BrokerSettings& s, std::function<void(bool, QString)> done) {
    const Config cfg = config_from(s.values);
    if (!cfg.has_keys()) {
        done(false, "Enter the API key ID and secret (or set APCA_API_KEY_ID and APCA_API_SECRET_KEY).");
        return;
    }
    auto* owner = new QObject();
    auto* transport = new market::QtHttpTransport(owner);
    market::HttpRequest rq;
    rq.url = QUrl(cfg.data_host + "/v2/stocks/snapshots?symbols=SPY&feed=" + cfg.effective_feed());
    rq.headers = cfg.auth_headers();
    transport->get(rq, [owner, transport, cfg, done](market::HttpResponse r) {
        QString msg;
        const auto err = map_http(r.status, r.body, &msg);
        if (err != market::FetchError::None) {
            QString text = market::fetch_error_text(err);
            if (err == market::FetchError::NotEntitled) text = "The key works, but the plan doesn't include the " + cfg.effective_feed() + " feed.";
            done(false, text + " (" + base::redact(msg) + ")");
            delete transport;
            owner->deleteLater();
            return;
        }
        delete transport;
        auto* ws = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, owner);
        auto finished = std::make_shared<bool>(false);
        auto finish = [owner, ws, done, finished](bool ok, const QString& m) {
            if (*finished) return;
            *finished = true;
            ws->disconnect();
            ws->close();
            owner->deleteLater();
            done(ok, m);
        };
        QObject::connect(ws, &QWebSocket::textMessageReceived, owner, [ws, cfg, finish](const QString& t) {
            const auto msgs = QJsonDocument::fromJson(t.toUtf8()).array();
            for (const auto& v : msgs) {
                const auto o = v.toObject();
                const QString type = o.value("T").toString(), m = o.value("msg").toString();
                if (type == "success" && m == "connected") {
                    ws->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{{"action", "auth"}, {"key", cfg.key_id}, {"secret", cfg.secret}})
                                                              .toJson(QJsonDocument::Compact)));
                } else if (type == "success" && m == "authenticated") {
                    finish(true, QString("Connected: REST and stream authentication work (%1 keys, %2 feed).")
                                     .arg(cfg.paper() ? "paper" : "live", cfg.effective_feed()));
                } else if (type == "error") {
                    finish(false, QString("REST works, but the stream refused: %1 %2").arg(o.value("code").toInt()).arg(m));
                }
            }
        });
        QObject::connect(ws, &QWebSocket::errorOccurred, owner, [ws, finish](QAbstractSocket::SocketError) {
            finish(true, "REST works; the test stream could not be reached (" + ws->errorString() + ").");
        });
        QTimer::singleShot(10000, owner, [finish] { finish(true, "REST works; the test stream did not answer within 10 s."); });
        ws->open(QUrl(cfg.stream_host + "/v2/test"));
    });
}

}  // namespace

market::BrokerEntry registry_entry(TransportFactory transport_factory) {
    using market::BrokerField;
    market::BrokerEntry e;
    e.id = kId;
    e.name = "Alpaca";
    e.features = market::History | market::Live | market::OptionChain | market::Account | market::Orders;
    e.default_rank = 1;  // IB (rank 0) wins when configured
    e.reports_commission = false;  // Alpaca reports no commissions (IOrderRouter capability)
    e.market_db_file = store::kAlpacaMarketDbFile;
    e.fields = {
        {"key_id", "API key ID", "PK… (paper) or AK… (live)", "Market data works with paper or live keys.", BrokerField::Kind::Text, true, {}, {}},
        {"secret", "API secret key", "", "Kept in the OS keychain, never in a file.", BrokerField::Kind::Text, true, {}, {}},
        {"plan", "Market data plan", "",
         "Basic: IEX stocks (30 streamed symbols), indicative options (200 quotes). Algo Trader Plus: SIP, unlimited symbols, "
         "real-time OPRA options (1,000 quotes).",
         BrokerField::Kind::Choice, false, {"basic", "algo_trader_plus"}, "basic"},
        {"feed", "Stock feed", "", "Only feeds the plan includes are used; a feed change starts new stored series.",
         BrokerField::Kind::Choice, false, {"sip", "iex"}, "sip"},
        {"rate_limit", "Rate limit (requests/min)", "", "Alpaca's published limit for the plan: 200 (Basic), higher with Algo Trader Plus.",
         BrokerField::Kind::Number, false, {}, 200},
        {"environment", "Account", "", "Trading-API host for assets and the calendar: from the key prefix, or forced.",
         BrokerField::Kind::Choice, false, {"auto", "paper", "live"}, "auto"},
    };
    e.configured = [](const market::BrokerSettings& s) { return !s.text("key_id").isEmpty() && !s.text("secret").isEmpty(); };
    e.create = [transport_factory](const market::BrokerSettings& s, const market::BrokerContext& ctx) -> std::unique_ptr<market::BrokerInstance> {
        auto transport = transport_factory ? transport_factory(ctx.parent) : std::make_unique<market::QtHttpTransport>(ctx.parent);
        // The order lane gets its own transport, so its writes never share the REST scheduler's requests.
        auto order_transport = transport_factory ? transport_factory(ctx.parent) : std::make_unique<market::QtHttpTransport>(ctx.parent);
        // QtHttpTransport parents its network manager to `owner`; ctx.parent outlives the instance.
        return std::make_unique<AlpacaInstance>(config_from(s.values), ctx, std::move(transport), std::move(order_transport));
    };
    e.test = test_connection;
    return e;
}

}  // namespace swa::alpaca
