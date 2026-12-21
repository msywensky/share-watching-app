// SPDX-License-Identifier: Apache-2.0
// swa_hub: typed in-process publish/subscribe (design §4.4). Topics are C++ types, never strings.
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <any>
#include <deque>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "base/types.hpp"

namespace swa::hub {

// ---------------------------------------------------------------- payloads
// Every live payload carries the provider that produced it and the provider generation it belongs
// to; consumers drop payloads of an older generation (a provider switch or reconnect bumps it).
enum class FieldOrigin : std::uint8_t { None, Stream, Snapshot, BrokerModel, LocalModel };

// What a trade may update, from its sale conditions (the SIP rules: market::sip_trade_flags).
// Minute rules apply to 1-minute bars and the last price; session rules to the day's figures.
enum TradeUpdate : std::uint8_t {
    TradeUpdatesLast = 1,           // minute bars: open/close; the displayed last price
    TradeUpdatesHighLow = 2,        // minute bars: high/low
    TradeUpdatesVolume = 4,         // volume (minute and session)
    TradeUpdatesSessionLast = 8,    // session open/close
    TradeUpdatesSessionHighLow = 16,
    TradeUpdatesSessionFirst = 32,  // session open/close only if it is the session's first trade
    TradeUpdatesAll = 31,           // a trade without conditions (demo, other providers)
};
struct TradeEvent {
    InstrumentId instrument{0};
    double price{kNaN};
    double size{kNaN};
    std::uint8_t updates{TradeUpdatesAll};  // TradeUpdate flags
    // The last price that counts as of this trade (equals `price` when the trade updates the
    // last; the previous qualifying price when it doesn't, e.g. an odd lot). NaN: use `price`.
    double last{kNaN};
    QString market_status;  // open | closed | extended-hours
    Millis time{0};
    bool synthetic{false};
    FieldOrigin origin{FieldOrigin::Stream};
    QString provider;
    quint64 generation{0};
};
struct QuoteEvent {
    InstrumentId instrument{0};
    double bid{kNaN}, bid_size{kNaN}, ask{kNaN}, ask_size{kNaN};
    Millis time{0};
    FieldOrigin origin{FieldOrigin::Stream};
    bool delayed{false};  // the provider says this is delayed data (IB market data type 3 or 4)
    QString provider;
    quint64 generation{0};
};
struct LiveBar {
    InstrumentId instrument{0};
    BarRec bar;          // 1-minute
    bool closed{false};  // the minute has ended (built locally from trades)
    // A finished minute bar from the stream (Alpaca bars/updatedBars, IB keepUpToDate), or a
    // correction of one. false = the forming bar.
    bool final{false};
    // A session summary from the SessionBar channel instead of a minute: bar holds the session's
    // open, high, low, last price and volume so far (it sets today's daily bar).
    bool session{false};
    // A correction or cancel of a trade inside a minute that may already be stored: the minute
    // [bar.t, bar.t_end) is fetched again (reconciliation) instead of being patched.
    bool refetch{false};
    // Built locally from trades (LiveBarBuilder). Where the provider sends its own bar for the minute,
    // that bar is shown: trades only move its close (and the high or low the close passes), and never
    // its final bar.
    bool from_trades{false};
    QString feed;  // e.g. "sip": final bars are stored only in the series of the same feed
    QString provider;
    quint64 generation{0};
};
// The SessionBar channel: the session's open, high, low, last price and volume so far, and the
// previous close (Alpaca dailyBars plus a snapshot at start; IB ticks 6, 7, 9, 14). QuoteService
// fills SnapshotTopic's session fields from it and HistoryService today's daily bar.
struct SessionStats {
    InstrumentId instrument{0};
    double open{kNaN}, high{kNaN}, low{kNaN}, last{kNaN}, volume{kNaN}, previous_close{kNaN};
    Millis time{0};               // of the last price (0 = unknown: it never replaces a known last price)
    Millis as_of{0};              // when the figures were taken, if that is later than `time` (0 = `time`)
    Millis session_open_time{0};  // the session's daily bar time (0 = unknown)
    FieldOrigin origin{FieldOrigin::Stream};
    QString provider;
    quint64 generation{0};
};
struct QuoteSnapshot {
    InstrumentId instrument{0};
    double open{kNaN}, high{kNaN}, low{kNaN}, last{kNaN}, volume{kNaN}, previous_close{kNaN};
    double bid{kNaN}, ask{kNaN}, bid_size{kNaN}, ask_size{kNaN};
    Millis time{0};               // of the last price
    Millis quote_time{0};         // of bid/ask
    Millis session_open_time{0};
    FieldOrigin last_origin{FieldOrigin::None}, quote_origin{FieldOrigin::None}, session_origin{FieldOrigin::None};
    bool quote_delayed{false};  // bid/ask are delayed data (never good enough for a live market order)
    bool live{false};
    bool stale{false};
    QString source;  // "stream", "snapshot", "store", "demo"
    QString provider;        // of the last trade and the session
    QString quote_provider;  // of bid/ask (B10: an option bracket's live-data rule checks both)
    quint64 generation{0};
};
struct FeedStatus {
    InstrumentId instrument{0};  // 0 = global feed status
    QString state;               // live | demo (streaming) | snapshot | off | offline | connecting | refused
    QString message;
};

// One option contract's market data and greeks, each field with its own time and origin.
struct OptionField {
    double value{kNaN};
    Millis time{0};
    FieldOrigin origin{FieldOrigin::None};
    bool valid() const { return origin != FieldOrigin::None && value == value; }
};
struct OptionTick {
    InstrumentId instrument{0};
    OptionField bid, ask, last, volume, open_interest, iv, delta, gamma, theta, vega, model_price, und_price;
    OptionField previous_close;  // the contract's previous session close (for Change)
    bool snapshot{false};  // from a snapshot, not the stream
    bool delayed{false};   // the provider says this is delayed data
    QString provider;
    quint64 generation{0};
};

// Connection state of a broker or data provider; every one publishes it (one status-bar widget).
enum class BrokerPaper : std::uint8_t { Paper, Live, Unknown };
struct BrokerAccountStatus {
    QString account;  // full number; the UI masks it (base::mask_account)
    BrokerPaper paper{BrokerPaper::Unknown};
};
struct BrokerStatus {
    QString broker;   // "ib" | "alpaca" | "demo"
    QString state;    // connected | connecting | disconnected | refused | off
    QVector<BrokerAccountStatus> accounts;
    QString server_version;
    QString feed;     // e.g. "sip"
    int lines_used{0}, lines_capacity{-1};
    QString message;
};

// ---------------------------------------------------------------- topics
struct TradeTopic {
    using Payload = TradeEvent;
    InstrumentId instrument{0};
    static constexpr const char* kind = "trade";
    QString key() const { return QString::number(instrument); }
};
struct QuoteTopic {
    using Payload = QuoteEvent;
    InstrumentId instrument{0};
    static constexpr const char* kind = "quote";
    QString key() const { return QString::number(instrument); }
};
struct LiveBarTopic {
    using Payload = LiveBar;
    InstrumentId instrument{0};
    static constexpr const char* kind = "livebar";
    QString key() const { return QString::number(instrument); }
};
struct SessionTopic {
    using Payload = SessionStats;
    InstrumentId instrument{0};
    static constexpr const char* kind = "session";
    QString key() const { return QString::number(instrument); }
};
struct SnapshotTopic {
    using Payload = QuoteSnapshot;
    InstrumentId instrument{0};
    static constexpr const char* kind = "snapshot";
    QString key() const { return QString::number(instrument); }
};
struct OptionTickTopic {
    using Payload = OptionTick;
    InstrumentId instrument{0};
    static constexpr const char* kind = "optiontick";
    QString key() const { return QString::number(instrument); }
};
struct BrokerStatusTopic {
    using Payload = BrokerStatus;
    QString broker;
    static constexpr const char* kind = "brokerstatus";
    QString key() const { return broker; }
};
struct FeedStatusTopic {
    using Payload = FeedStatus;
    InstrumentId instrument{0};
    static constexpr const char* kind = "feed";
    QString key() const { return QString::number(instrument); }
};

// Inputs of the local option model (Settings → Charts → Option chain): the continuously compounded
// risk-free rate used for local IV and greeks (no dividends). Providers read the last value.
struct OptionModel {
    double risk_free_rate{0.04};
};
struct OptionModelTopic {
    using Payload = OptionModel;
    static constexpr const char* kind = "optionmodel";
    QString key() const { return {}; }
};
inline double risk_free_rate(const std::optional<OptionModel>& m) { return m ? m->risk_free_rate : OptionModel{}.risk_free_rate; }

// The current live generation (LiveCoordinator: bumped on every provider switch or reconnect).
// Live payloads tagged with an older generation are late and are dropped; 0 = untagged.
struct LiveGenerationTopic {
    using Payload = quint64;
    static constexpr const char* kind = "livegen";
    QString key() const { return {}; }
};
inline bool stale_generation(quint64 payload, quint64 current) { return payload != 0 && payload < current; }

// A symbol something wants live, as the Live symbols panel lists it (design §5.3).
struct LiveSymbol {
    QString name;               // ticker or OCC symbol
    InstrumentId instrument{0};
    QStringList users;           // who wants it live: "Chart: AAPL - 5m", "Watchlist", "Portfolio", ...
    int priority{-1};
    QString state;               // streaming | snapshot | not streaming | off
    bool muted{false};           // switched off in the Live symbols panel
};
struct LiveSymbolsTopic {
    using Payload = QVector<LiveSymbol>;
    static constexpr const char* kind = "livesymbols";
    QString key() const { return {}; }
};
// Symbols switched off in the Live symbols panel (LiveSymbol::name values). Nothing receives live
// updates for them: they get no stream slot and are not polled.
struct LiveMutedTopic {
    using Payload = QStringList;
    static constexpr const char* kind = "livemuted";
    QString key() const { return {}; }
};

// Delivery modes for queued subscribers. none(): queued, bounded (beyond 1024 in flight the newest
// replaces the backlog; display consumers). latest(ms): at most one payload per interval, the newest
// (display only). ordered(): queued, unbounded, in publish order, never dropped (bar building,
// final bars, orders, executions, account events).
class Throttle {
public:
    static Throttle none() { return Throttle{0}; }
    static Throttle latest(int ms) { return Throttle{ms}; }
    static Throttle ordered() { return Throttle{-1}; }
    int ms{0};
};

// Live-data demand priorities (docs/ib-alpaca-trading-plan.md, "Hub topics"): lower is more
// important. Each demand also carries Channel flags (market::Channel values) and a pinned flag.
enum DemandPriority : int { NoDemand = -1, TicketDemand = 0, ChartDemand = 1, ChainUnderlyingDemand = 1, ChainDemand = 2,
                            WatchlistDemand = 3, PortfolioDemand = 4 };
// market::Channel values, repeated here because the hub sits below swa_market.
enum DemandChannel : std::uint8_t { TradesChannel = 1, QuotesChannel = 2, SessionBarChannel = 4, FinalBarsChannel = 8 };
// The channels a demand of this priority needs unless it says otherwise.
inline std::uint8_t default_channels(int priority) {
    switch (priority) {
    case TicketDemand: return TradesChannel | QuotesChannel;
    case ChartDemand: return TradesChannel | SessionBarChannel;
    case ChainDemand: return QuotesChannel;
    case WatchlistDemand: return TradesChannel | SessionBarChannel;
    case PortfolioDemand: return TradesChannel | QuotesChannel | SessionBarChannel;  // live marks start from the mid
    default: return 0;
    }
}

namespace detail {
struct Sub {
    QPointer<QObject> context;
    bool direct{false};
    int throttle_ms{0};
    int priority{NoDemand};
    std::uint8_t channels{0};
    bool pinned{false};
    std::function<void(const std::any&)> fn;
    std::deque<std::any> ordered;  // Throttle::ordered()
    std::mutex m;
    std::any pending;
    bool scheduled{false};
    qint64 last_delivery{0};
    std::atomic<bool> alive{true};
    std::atomic<int> in_flight{0};
    QString kind, key;
};
}  // namespace detail

class DataHub;

class Subscription {
public:
    Subscription() = default;
    Subscription(DataHub* hub, std::shared_ptr<detail::Sub> s) : hub_(hub), s_(std::move(s)) {}
    Subscription(Subscription&& o) noexcept : hub_(o.hub_), s_(std::move(o.s_)) { o.hub_ = nullptr; }
    Subscription& operator=(Subscription&& o) noexcept;
    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;
    ~Subscription() { reset(); }
    void reset();
    bool active() const { return s_ != nullptr; }

private:
    DataHub* hub_{nullptr};
    std::shared_ptr<detail::Sub> s_;
};

using DemandListener = std::function<void(const QString& kind, const QString& key, int best_priority)>;

class DataHub : public QObject {
    Q_OBJECT
public:
    explicit DataHub(QObject* parent = nullptr);
    ~DataHub() override;

    // Delivery runs on `context`'s thread. With a throttle, at most one payload per interval is
    // delivered, always the newest. A late subscriber receives the last value immediately.
    template <class Topic, class Fn>
    Subscription subscribe(const Topic& t, QObject* context, Fn&& fn, Throttle throttle = Throttle::none(),
                           int demand_priority = NoDemand, int channels = -1, bool pinned = false) {
        auto s = std::make_shared<detail::Sub>();
        s->context = context;
        s->throttle_ms = throttle.ms;
        s->priority = demand_priority;
        s->channels = channels < 0 ? default_channels(demand_priority) : std::uint8_t(channels);
        s->pinned = pinned;
        s->fn = [f = std::forward<Fn>(fn)](const std::any& a) { f(std::any_cast<const typename Topic::Payload&>(a)); };
        s->kind = Topic::kind;
        s->key = t.key();
        add(s);
        return Subscription(this, s);
    }
    // Delivery runs synchronously on the publisher's thread (for engine providers and builders).
    template <class Topic, class Fn>
    Subscription subscribe_direct(const Topic& t, Fn&& fn, int demand_priority = NoDemand) {
        auto s = std::make_shared<detail::Sub>();
        s->direct = true;
        s->priority = demand_priority;
        s->channels = default_channels(demand_priority);
        s->fn = [f = std::forward<Fn>(fn)](const std::any& a) { f(std::any_cast<const typename Topic::Payload&>(a)); };
        s->kind = Topic::kind;
        s->key = t.key();
        add(s, false);
        return Subscription(this, s);
    }
    template <class Topic>
    void publish(const Topic& t, typename Topic::Payload payload) {
        dispatch(Topic::kind, t.key(), std::any(std::move(payload)));
    }
    template <class Topic>
    std::optional<typename Topic::Payload> last(const Topic& t) const {
        auto a = last_any(Topic::kind, t.key());
        if (!a.has_value()) return std::nullopt;
        return std::any_cast<typename Topic::Payload>(a);
    }

    void set_demand_listener(DemandListener l);
    int demand_priority(const QString& kind, const QString& key) const;
    // Union of the demanding subscribers' channels, and whether any of them is pinned.
    std::uint8_t demand_channels(const QString& kind, const QString& key) const;
    bool demand_pinned(const QString& kind, const QString& key) const;
    // Forgets a topic's last value (e.g. on a provider switch, so stale values aren't replayed).
    template <class Topic>
    void clear_last(const Topic& t) { clear_last_any(Topic::kind, t.key()); }
    // Who holds live demand on a topic: each demanding subscriber's "swaLiveUser" property (set on
    // the subscriber's context object, e.g. "Watchlist"), else its class name.
    QStringList demand_users(const QString& kind, const QString& key) const;

private:
    friend class Subscription;
    struct Entry {
        std::any last;
        std::vector<std::shared_ptr<detail::Sub>> subs;
    };
    void add(const std::shared_ptr<detail::Sub>& s, bool replay_last = true);
    void remove(const std::shared_ptr<detail::Sub>& s);
    void dispatch(const QString& kind, const QString& key, std::any payload);
    std::any last_any(const QString& kind, const QString& key) const;
    void clear_last_any(const QString& kind, const QString& key);
    void deliver(const std::shared_ptr<detail::Sub>& s, const std::any& payload);
    void notify_demand(const QString& kind, const QString& key);

    mutable std::mutex m_;
    std::map<QString, Entry> entries_;  // kind + '\x1f' + key
    DemandListener demand_;
};

}  // namespace swa::hub

