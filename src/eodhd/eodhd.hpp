// SPDX-License-Identifier: Apache-2.0
// swa_eodhd: REST client, request planner (budget/rate/priority), WebSocket manager and
// subscription allocator for the EODHD "Active Trader" account (design §5).
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QVector>

#include <atomic>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "market/net.hpp"

class QNetworkAccessManager;
class QWebSocket;
class QThread;

namespace swa::store {
class MarketStore;
}

namespace swa::eodhd {

// ---------------------------------------------------------------- transport
// The shared HTTP layer (swa_market): EODHD only adds its own rules on top.
using market::HttpRequest;
using market::HttpResponse;
using market::HttpTransport;
using market::QtHttpTransport;

// ---------------------------------------------------------------- planner
enum Priority : int {
    Interactive = market::Interactive,
    VisibleBackfill = market::VisibleBackfill,
    FxConversion = market::Conversion,
    PanelRefresh = market::PanelRefresh,
    Background = market::Background,
};

struct ApiRequest {
    QString path;                          // e.g. "eod/AAPL.US"
    QList<QPair<QString, QString>> query;  // without api_token / fmt
    int cost{1};
    int priority{Interactive};
    QString dedupe;                        // empty = path + query
    bool confirmed{false};                 // > 100 calls confirmed by the user
    std::function<void(const HttpResponse&)> done;
    int attempts{0};
};

struct Capabilities {
    bool known{false};
    bool feeds_known{false};  // the account listed its data feeds (intraday below is then from that list)
    bool intraday{true};
    bool websockets{true};
    bool exchange_details_v2{false};
    bool eu_streams{false};
    QString subscription;  // as reported by /user (never hard-coded)
};

class RequestPlanner : public QObject {
    Q_OBJECT
public:
    RequestPlanner(hub::DataHub& hub, store::MarketStore& store, std::unique_ptr<HttpTransport> transport,
                   QString base_url = "https://eodhd.com/api/", QObject* parent = nullptr);
    ~RequestPlanner() override;

    // A short sample of an answer for the log: the first `keep` records of a JSON list (each at most
    // 160 characters), or the first 200 characters, with "[clipped: N records, B bytes]" when there is more.
    static QString clip_body(const QByteArray& body, int keep = 2);
    void set_api_key(const QString& key);
    bool has_key() const;
    // Thread-safe: queues the request on the planner thread.
    void submit(ApiRequest r);
    void sync_user();  // GET /user (0 calls)
    Capabilities capabilities() const;
    hub::ApiBudget budget() const;
    void set_reserve_percent(double p) { reserve_percent_ = p; }
    void set_rate_per_minute(int r);
    // Hook to confirm requests costing more than 100 calls (async; runs `answer` with the decision).
    void set_confirm_hook(std::function<void(int cost, const QString& what, std::function<void(bool)> answer)> hook);
    int queued() const;
    qint64 sent_requests() const;
    // Holds every queued request (the free /user read still goes out): used by --check-plan.
    void hold(bool on);

Q_SIGNALS:
    void unauthorized();
    // A request was refused (HTTP 403): `what` is the endpoint ("intraday", "eod", "real-time",
    // ...) and `path` the full path, whose second part is the symbol where there is one.
    void capability_denied(QString what, QString path);
    // The first successful answer from an endpoint (once per endpoint and session).
    void capability_confirmed(QString what);
    void user_synced();

private:
    // EODHD's rules on top of the shared scheduler: 401 retry with api_token, 402 exhausted, 403
    // capability denied, 422 programming error, first-success capability signal.
    market::RequestScheduler::Outcome on_response(market::RequestScheduler::Request& r, const HttpResponse& resp);
    void queue(ApiRequest r);
    static void log_response(const QString& path, const HttpResponse& resp, qint64 ms);
    void publish_budget();
    qint64 remaining() const;
    QString today() const;
    QUrl make_url(const QString& path, const QList<QPair<QString, QString>>& query, bool token_in_query) const;

    hub::DataHub& hub_;
    store::MarketStore& store_;
    market::RequestScheduler* sched_;  // child of this
    QString base_;
    mutable std::mutex m_;
    QString key_;
    bool exhausted_{false};
    double reserve_percent_{5.0};
    qint64 daily_limit_{100000};
    qint64 extra_limit_{0};
    qint64 used_at_sync_{0};
    QString sync_day_;
    bool token_in_query_{false};
    Capabilities caps_;
    QSet<QString> confirmed_;
    std::function<void(int, const QString&, std::function<void(bool)>)> confirm_;
};

// ---------------------------------------------------------------- typed client
struct ExchangeInfo {
    QString code, name, mic, country, currency, timezone;
};
struct ExchangeHours {
    QString timezone;
    QString open, close;           // "09:30:00"
    QString pre_open, post_close;  // v2 only
    QStringList working_days;      // Mon, Tue, ...
    QStringList holidays;          // YYYY-MM-DD
};
struct RealTimeQuote {
    QString code;  // as returned, e.g. "AAPL.US"
    Millis time{0};
    double open{kNaN}, high{kNaN}, low{kNaN}, close{kNaN}, volume{kNaN}, previous_close{kNaN};
};
struct SplitDto {
    QString date;
    double numerator{1}, denominator{1};
};
struct DividendDto {
    QString date, payment_date, currency;
    double value{0}, unadjusted{0};
};

class EodhdClient {
public:
    explicit EodhdClient(RequestPlanner& planner) : p_(planner) {}
    using BarsCb = std::function<void(QVector<BarRec> bars, QString error, int status)>;
    // Daily bars; `date_to_t` maps a YYYY-MM-DD date to the bar's UTC open (exchange session open).
    void eod(const QString& symbol, const QDate& from, const QDate& to, int priority,
             std::function<Millis(const QDate&)> date_to_t, BarsCb cb);
    void intraday(const QString& symbol, SourceInterval iv, qint64 from_s, qint64 to_s, int priority, BarsCb cb);
    void real_time(const QStringList& symbols, int priority, std::function<void(QVector<RealTimeQuote>, QString)> cb);
    // Every US-listed share's Live (Delayed) quote in one request (ex=US): a flat 100 API calls, so
    // cheaper than single quotes (1 call per symbol) only for more than 100 US symbols at a time.
    void real_time_us_bulk(int priority, std::function<void(QVector<RealTimeQuote>, QString)> cb);
    static constexpr int kUsBulkCost = 100;
    void search(const QString& query, int limit, std::function<void(QVector<Instrument>, QString)> cb);
    void exchanges(std::function<void(QVector<ExchangeInfo>, QString)> cb);
    void exchange_symbols(const QString& exchange, std::function<void(QVector<Instrument>, QString)> cb);
    void exchange_details(const QString& exchange, std::function<void(ExchangeHours, QJsonObject, QString)> cb);
    // An exchange's trading calendar in the normalised form MarketCalendar::from_details reads:
    // {source, Timezone, Open, Close, WorkingDays, PreMarketOpen, PreMarketClose, AfterHoursOpen,
    //  AfterHoursClose, LunchBreakStart, LunchBreakEnd, Holidays: [date], EarlyCloses: {date: time}}.
    // v2 exchange details (pre-market, after-hours, lunch breaks, this year's holidays and early
    // closes) where EODHD has them, merged with v1's holidays and early closes between `from` and `to`.
    void exchange_calendar(const QString& exchange, const QDate& from, const QDate& to, std::function<void(QJsonObject, QString)> cb);
    static QJsonObject merge_exchange_calendar(const QJsonObject& v2_data, const QJsonObject& v1);
    void splits(const QString& symbol, std::function<void(QVector<SplitDto>, QString)> cb);
    void dividends(const QString& symbol, std::function<void(QVector<DividendDto>, QString)> cb);
    void id_mapping_isin(const QString& isin, std::function<void(QVector<Instrument>, QString)> cb);

    static int max_range_days(SourceInterval iv);  // 120 / 600 / 7200
    RequestPlanner& planner() { return p_; }

private:
    RequestPlanner& p_;
};

// Parsing helpers (exposed for tests).
QVector<BarRec> parse_eod(const QByteArray& body, const std::function<Millis(const QDate&)>& date_to_t, QString* error);
QVector<BarRec> parse_intraday(const QByteArray& body, SourceInterval iv, QString* error);
QVector<RealTimeQuote> parse_real_time(const QByteArray& body);
double json_number(const QJsonValue& v);  // "NA"/null -> NaN

// ---------------------------------------------------------------- WebSockets
enum class Stream { US, USQuote, Forex, Crypto, EU };
QString stream_name(Stream s);
inline const char* kWsBase = "wss://ws.eodhistoricaldata.com/ws/";
// The status code of a stream status message ("status_code", or "status" on refusals), or -1.
int ws_status_code(const QJsonObject& o);

// Tests whether the key may use the real-time WebSocket streams, at no API cost: connects to the
// US stream and waits for EODHD's authorisation message (status_code 200 = allowed; any other
// status, or the server closing the connection first, = refused). Network trouble before any
// answer is Unknown. `done` runs once, on `context`'s thread.
enum class WsProbeResult { Available, Refused, Unknown };
void probe_websocket(const QString& base, const QString& key, QObject* context, int timeout_ms,
                     std::function<void(WsProbeResult, QString reason)> done);

struct WsSymbol {
    Stream stream;
    QString ws_symbol;  // AAPL, EURUSD, BTC-USD, GSK.LSE
    InstrumentId instrument{0};
    QString fx_pair;    // for forex streams: "EURUSD"
};

// One QWebSocket per endpoint, living on its own thread (design §4.2). Thread-safe API.
class WsManager : public QObject {
    Q_OBJECT
public:
    WsManager(hub::DataHub& hub, QString base = kWsBase, QObject* parent = nullptr);
    ~WsManager() override;
    void set_api_key(const QString& key);
    // Replaces the full subscription set (per stream).
    void set_subscriptions(const QVector<WsSymbol>& symbols);
    void shutdown();
    // A stream that refused the key is not reconnected until this is called (new key or plan).
    void clear_refusals();
    // When each subscribed symbol last delivered data, by "stream:symbol" (thread-safe snapshot).
    QHash<QString, qint64> last_seen() const;

Q_SIGNALS:
    void status_changed(QString stream, QString state);
    // The stream refused the key (status 401/403 or other refusal): the plan has no real-time data.
    void refused(QString stream, QString message);

private:
    struct Conn;
    void apply(Stream s);
    hub::DataHub& hub_;
    QString base_;
    QString key_;
    std::map<Stream, std::shared_ptr<Conn>> conns_;
    mutable std::mutex m_;
};

// ---------------------------------------------------------------- allocator
struct Demand {
    InstrumentId instrument{0};
    QString symbol;  // REST symbol (CODE.EXCH) or FX pair for kind == fx
    QString kind;    // trade | fx
    int priority{0};
};

class SubscriptionAllocator : public QObject {
    Q_OBJECT
public:
    SubscriptionAllocator(hub::DataHub& hub, QObject* parent = nullptr);
    void set_slots(int n) { slots_ = n; }
    int slot_count() const { return slots_; }
    void set_websockets_enabled(bool on);
    // Stream slots ("stream:symbol") that are polled instead: the stream delivers nothing for them.
    void set_excluded(const QSet<QString>& slots) { excluded_ = slots; }
    // Called whenever demands change; returns the live set and moves the rest to delayed.
    void update(const QVector<Demand>& demands);
    QVector<WsSymbol> live() const { return live_; }
    QVector<Demand> delayed() const { return delayed_; }
    // Maps a demand to its WebSocket stream and symbol; false when no stream exists (non-US equities).
    static bool ws_mapping(const Demand& d, WsSymbol& out, bool eu_streams);

Q_SIGNALS:
    void allocation_changed();

private:
    hub::DataHub& hub_;
    int slots_{50};
    bool ws_enabled_{true};
    QSet<QString> excluded_;
    QVector<WsSymbol> live_;
    QVector<Demand> delayed_;
};

}  // namespace swa::eodhd
