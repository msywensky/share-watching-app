// SPDX-License-Identifier: Apache-2.0
// swa_alpaca: Alpaca market data (docs/ib-alpaca-trading-plan.md, Phase 2 items 4-8), written from
// Alpaca's public API documentation (docs.alpaca.markets). Stock history, live stocks (WebSocket,
// MessagePack), symbols fallback (/v2/assets), trading calendar and corporate-action evidence.
//
// Endpoint matrix (recorded in decision 0009):
//   endpoint                 host                         paging                                  max page
//   GET /v2/stocks/bars      data.alpaca.markets          page_token -> next_page_token           limit 10000 (all symbols)
//   GET /v2/stocks/snapshots data.alpaca.markets          none (symbols=, comma-separated)        kSnapshotBatch symbols
//   GET /v1/corporate-actions data.alpaca.markets         page_token -> next_page_token           limit 1000
//   GET /v2/assets           api / paper-api.alpaca.markets none (one list)                        -
//   GET /v2/calendar         api / paper-api.alpaca.markets none (start=, end=)                    -
//   WSS /v2/{sip|iex}        stream.data.alpaca.markets   - (MessagePack frames)                  -
//   GET /v2/options/contracts api / paper-api.alpaca.markets page_token -> next_page_token         limit 10000
//   GET /v1beta1/options/snapshots data.alpaca.markets    page_token -> next_page_token           limit 1000 (kOptionSnapshotBatch symbols)
//   WSS /v1beta1/{opra|indicative} stream.data.alpaca.markets - (MessagePack only)                 -
// Every REST call goes through market::RequestScheduler (rate from the plan setting, 429 paused
// until X-RateLimit-Reset, 20% of the rate kept for interactive requests).
#pragma once

#include <QByteArray>
#include <QDate>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QUrlQuery>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "market/net.hpp"
#include "store/stores.hpp"

namespace swa::market {
class BrokerRegistry;
struct BrokerEntry;
}

namespace swa::alpaca {

inline constexpr const char* kId = "alpaca";
inline constexpr int kSnapshotBatch = 100;  // symbols per /v2/stocks/snapshots call
inline constexpr int kBarsBatch = 50;       // symbols per multi-symbol /v2/stocks/bars call
inline constexpr int kOptionSnapshotBatch = 100;  // contract symbols per /v1beta1/options/snapshots call (the endpoint's limit)
inline constexpr int kRequestTimeoutMs = 20000;  // a REST request that takes longer fails (then the scheduler retries it)

// ---------------------------------------------------------------- configuration
struct Config {
    QString key_id, secret;
    QString plan{"basic"};          // "basic" (IEX stocks, indicative options) | "algo_trader_plus" (SIP, OPRA)
    QString feed{"sip"};            // wanted stock feed; limited to what the plan includes
    int rate_per_minute{200};
    QString environment{"auto"};    // trading host: "auto" (from the key prefix), "paper" | "live"
    QString data_host{"https://data.alpaca.markets"};
    QString stream_host{"wss://stream.data.alpaca.markets"};
    QString trading_host_override;  // tests

    bool has_keys() const { return !key_id.isEmpty() && !secret.isEmpty(); }
    static QStringList feeds_for_plan(const QString& plan);  // basic: {"iex"}; algo_trader_plus: {"sip", "iex"}
    QString effective_feed() const;                          // `feed` if the plan includes it, else the plan's first feed
    int stock_symbol_capacity() const;                       // basic: 30; algo_trader_plus: unlimited (-1)
    // Options: real-time OPRA on Algo Trader Plus, the indicative feed on Basic (labelled as such).
    QString option_feed() const { return plan == "algo_trader_plus" ? "opra" : "indicative"; }
    int option_quote_capacity() const { return plan == "algo_trader_plus" ? 1000 : 200; }
    QString option_stream_url() const { return stream_host + "/v1beta1/" + option_feed(); }
    bool paper() const;                                      // paper keys start with "PK"
    QString trading_host() const;
    QString stream_url() const { return stream_host + "/v2/" + effective_feed(); }
    market::SchedulerRules scheduler_rules() const;
    QList<QPair<QByteArray, QByteArray>> auth_headers() const;
};

// ---------------------------------------------------------------- errors
// HTTP status and body -> FetchError, keeping distinct causes distinct: 401 bad credentials (Auth);
// 403 feed not entitled (NotEntitled); 422 invalid parameters (Other, logged as a bug); 400/404 with
// an unknown-symbol message (UnknownSymbol); 429 (Pacing); no response (Disconnected).
market::FetchError map_http(int status, const QByteArray& body, QString* message = nullptr);
// Stream error codes: 402 auth failed (Auth), 409 insufficient subscription (NotEntitled), 406
// connection limit, 405 symbol limit, 407 slow client.
market::FetchError map_stream_error(int code);

// ---------------------------------------------------------------- pager
enum class Endpoint { Bars, Snapshots, CorporateActions, Assets, Calendar, OptionContracts, OptionSnapshots };
struct PageSpec {
    QString path;
    bool trading_host{false};
    QString token_param, token_field;  // empty: unpaged
    QString limit_param;
    int max_limit{0};
    bool paged() const { return !token_param.isEmpty(); }
};
const PageSpec& page_spec(Endpoint e);

// Runs one logical request, page by page, through the scheduler. `on_page` parses a page (on the
// thread pool) and returns the next page token (empty: last page); `done` gets the final status:
// 200 when every page arrived, else the failing response.
class Pager {
public:
    using OnPage = std::function<QString(const QByteArray& body)>;
    using Done = std::function<void(const market::HttpResponse& last, int pages)>;
    Pager(market::RequestScheduler& scheduler, const Config& cfg) : scheduler_(scheduler), cfg_(cfg) {}
    void run(Endpoint e, QUrlQuery query, int priority, const QString& label, OnPage on_page, Done done);
    QUrl url(Endpoint e, const QUrlQuery& q, const QString& page_token = {}) const;

private:
    void page(Endpoint e, QUrlQuery query, int priority, QString label, QString token, int n, std::shared_ptr<OnPage> on_page,
              std::shared_ptr<Done> done);
    market::RequestScheduler& scheduler_;
    const Config& cfg_;
};

// ---------------------------------------------------------------- parsers (pure; unit-tested)
QString timeframe(SourceInterval iv);  // "1Min", "5Min", "1Hour", "1Day"
struct BarsPage {
    QHash<QString, QVector<BarRec>> bars;  // by symbol, ascending; the in-progress bar is kept
    QString next_page;
    bool ok{false};
};
// `daily_time` maps a trading date to the stored daily bar time (MarketCalendar::daily_bar_time).
BarsPage parse_bars(const QByteArray& body, SourceInterval iv, const std::function<Millis(const QDate&)>& daily_time);

struct Snapshot {
    QString symbol;
    // The last price that counts under the SIP rules: latestTrade when it qualifies, else the
    // latest minute bar's close (Alpaca builds bars with the same rules), else the daily close.
    double last{kNaN}, last_size{kNaN};
    Millis last_time{0};
    std::uint8_t last_updates{0};  // hub::TradeUpdate flags of latestTrade
    double bid{kNaN}, ask{kNaN}, bid_size{kNaN}, ask_size{kNaN};
    Millis quote_time{0};
    double open{kNaN}, high{kNaN}, low{kNaN}, close{kNaN}, volume{kNaN};
    Millis day_time{0};
    double previous_close{kNaN};
};
QVector<Snapshot> parse_snapshots(const QByteArray& body);

QVector<store::CalendarDay> parse_calendar(const QByteArray& body, const QDate& from, const QDate& to);

struct Asset {
    QString id, symbol, name, exchange;
    QString asset_class, status;  // us_equity; active | inactive
    bool tradable{false};
};
QVector<Asset> parse_assets(const QByteArray& body);
// /v2/assets/{symbol}: one asset record. False when the body is not an asset.
bool parse_asset(const QByteArray& body, Asset& out);

// /v2/options/contracts: each contract as a chain contract (OCC symbol, expiry, strike, right,
// multiplier, root, previous day's open interest), plus what the chain spec and the broker contract
// cache need.
struct OptionContractInfo {
    market::ChainContract contract;
    QString asset_id, underlying;
    double size{kNaN};  // shares delivered; 100 for a standard contract
    bool tradable{false};
    QString status;      // active | inactive
    bool penny{false};   // ppind: in the penny program (cheaper tick below $3)
    bool adjusted() const;  // the root has an adjustment digit (a non-standard deliverable)
    bool standard() const;  // multiplier and size 100, and not adjusted
};
struct OptionContractsPage {
    QVector<OptionContractInfo> contracts;
    QString next_page;
    bool ok{false};
};
OptionContractsPage parse_option_contracts(const QByteArray& body);
// /v2/options/contracts/{symbol}: one contract record. `ok` is false when the body is not a contract.
OptionContractInfo parse_option_contract(const QByteArray& body, bool* ok);
// The broker_contract detail for an option: the raw facts the order router reads (status, expiry, multiplier, penny,
// adjusted, exchange, and size when Alpaca gives it). The chain and the router store this one shape, so a contract the
// chain cached is as complete as one the router looked up.
QJsonObject option_contract_detail(const OptionContractInfo& c);

// /v1beta1/options/snapshots: latest quote and trade, the day's volume, and Alpaca's own IV and
// greeks (used only for the cross-check).
struct OptionSnapshot {
    QString symbol;
    double bid{kNaN}, ask{kNaN}, bid_size{kNaN}, ask_size{kNaN};
    Millis quote_time{0};
    double last{kNaN}, last_size{kNaN};
    Millis last_time{0};
    double volume{kNaN}, previous_close{kNaN};
    double iv{kNaN}, delta{kNaN}, gamma{kNaN}, theta{kNaN}, vega{kNaN};
};
struct OptionSnapshotsPage {
    QVector<OptionSnapshot> snapshots;
    QString next_page;
    bool ok{false};
};
OptionSnapshotsPage parse_option_snapshots(const QByteArray& body);

// Combined price factor (new_rate / old_rate) of the forward and reverse splits on the page.
struct SplitsPage {
    double factor{1.0};
    int count{0};
    QString next_page;
    bool ok{false};
};
SplitsPage parse_splits(const QByteArray& body, const QString& symbol);

// ---------------------------------------------------------------- registry
// The registry entry: fields (key ID, secret, plan, feed, rate limit, environment), factory and
// Test connection. `transport_factory` builds the HTTP transport (tests inject a fake).
using TransportFactory = std::function<std::unique_ptr<market::HttpTransport>(QObject* owner)>;
market::BrokerEntry registry_entry(TransportFactory transport_factory = nullptr);
Config config_from(const QHash<QString, QVariant>& values);

}  // namespace swa::alpaca
