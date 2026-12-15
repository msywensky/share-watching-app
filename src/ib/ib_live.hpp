// SPDX-License-Identifier: Apache-2.0
// swa_ib: IB live stock data (docs/ib-alpaca-trading-plan.md, Phase 5 items 2 and 3).
//
// One market data line per granted instrument: reqMktData with generic tick 375 (RT Trade Volume, tick 77) for
// stocks, never a regulatory snapshot. Trades come from RT Trade Volume (TradeTopic), which leaves out IB's
// unreportable trades, as IB's own bars do (RTVolume, 233, would carry them: off-price prints, decision 0009),
// bid and ask from ticks 1/2 and 0/3 (QuoteTopic), the session from ticks 14 open, 6 high, 7 low, 9 previous
// close, 8 volume and 4 last (SessionTopic). Delayed ticks (66 to 76) fill the same fields and the instrument's
// feed status says "delayed".
//
// Charts (priority Chart or Ticket, with trades) get reqTickByTickData(Last) while the small tick-by-tick pool
// has room: every trade then reaches the forming bar, and RT Trade Volume trades of that instrument are ignored.
// "Last", not "AllLast": AllLast adds combo, derivative and average-price trades, which IB's bars leave out; a
// print IB marks unreported adds volume only. Charted
// intraday series (FinalBars) get reqHistoricalData(keepUpToDate) with an empty end time: an update for a later
// bar finalises the previous one (LiveBarTopic, final), a late update for a finalised bar is ignored, and an error
// that ends the stream restarts it and has the gap fetched again.
//
// Lines: the "lines" pool is the configured number of market data lines (Settings → Brokers, default 100) less
// kSnapshotLines kept for snapshots. Until it is measured (0009) a keepUpToDate stream and a snapshot are each
// counted as a line. Error 101 lowers the capacity for the session at once to the lines held; the lower value is
// kept for later sessions only when no line was cancelled in the second before, and never below 10.
//
// Owner: GUI thread for apply(), snapshot() and the queries; ticks are decoded and published on the feed thread.
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>

#include "hub/hub.hpp"
#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ib/ib_pacer.hpp"
#include "market/market.hpp"

namespace swa::ib {

// IB tick types used here (IB's public tick-type table).
namespace tick {
inline constexpr int BidSize = 0, Bid = 1, Ask = 2, AskSize = 3, Last = 4, LastSize = 5, High = 6, Low = 7, Volume = 8,
                     Close = 9, Open = 14, LastTimestamp = 45, RtTradeVolume = 77;
inline constexpr int DelayedBid = 66, DelayedAsk = 67, DelayedLast = 68, DelayedBidSize = 69, DelayedAskSize = 70,
                     DelayedLastSize = 71, DelayedHigh = 72, DelayedLow = 73, DelayedVolume = 74, DelayedClose = 75,
                     DelayedOpen = 76, DelayedLastTimestamp = 88;
// Options: open interest (generic tick 101; the call or put tick by the contract's right, or the plain one) and
// IB's model computation (tickOptionComputation), the source of IV and greeks.
inline constexpr int OpenInterest = 22, CallOpenInterest = 27, PutOpenInterest = 28;
inline constexpr int ModelOption = 13, DelayedModelOption = 83;
}  // namespace tick

// Generic ticks for a streaming option: option volume (100), open interest (101), option implied volatility (106).
// A snapshot never carries any (IB refuses them with error 321): it has no open interest.
inline constexpr const char* kOptionGenericTicks = "100,101,106";

// The fields one market data line (or snapshot) has delivered so far.
struct TickFields {
    double bid{kNaN}, ask{kNaN}, bid_size{kNaN}, ask_size{kNaN};
    double last{kNaN}, last_size{kNaN};
    double open{kNaN}, high{kNaN}, low{kNaN}, prev_close{kNaN}, volume{kNaN};
    Millis last_time{0}, quote_time{0};
    bool delayed{false};
    enum Changed : std::uint8_t { Quote = 1, Session = 2, LastPrice = 4 };
    // Applies a tickPrice or tickSize; returns the Changed groups.
    std::uint8_t apply_price(int type, double value, Millis now);
    std::uint8_t apply_size(int type, double value, Millis now);
};

// RT Trade Volume (tick 77; RTVolume, tick 48, has the same form): "price;size;time in ms;total volume;VWAP;single
// trade". Price and size are empty for a volume-only update.
struct RtVolume {
    double price{kNaN}, size{kNaN}, total_volume{kNaN};
    Millis time{0};
};
std::optional<RtVolume> parse_rt_volume(const QString& s);

// Option ticks (Phase 6) into an OptionTick that holds only what the tick sets; the fields it does not set stay
// invalid, so merging it changes nothing else. Each returns whether it set a field. IB's "no value" (-1) is not a
// value. IV and greeks come from IB's model computation only (origin BrokerModel).
bool option_price_tick(hub::OptionTick& out, int type, double value, Millis now, hub::FieldOrigin origin);
bool option_size_tick(hub::OptionTick& out, int type, double value, QChar right, Millis now, hub::FieldOrigin origin);
bool option_computation_tick(hub::OptionTick& out, const ibproto::OptionComputation& c, Millis now);

class IbLiveProvider final : public QObject, public market::ILiveProvider {
    Q_OBJECT
public:
    static constexpr int kDefaultLines = 100;
    static constexpr int kSnapshotLines = 4;       // kept free for snapshots (a snapshot may hold a line: to measure)
    static constexpr int kTickByTick = 3;          // IB's tick-by-tick limit for an account with 100 lines (to measure)
    static constexpr int kCancelGapMs = 200;       // after cancelling lines, wait this long before new requests
    static constexpr int kSnapshotTimeoutMs = 11000;
    static constexpr int kLearnFloor = 10;         // a learned capacity below this is never kept
    static constexpr int kChurnWindowMs = 1000;    // ... nor one learned within this long of a cancel
    static constexpr int kRestartBarsMs = 5000;    // a keepUpToDate stream that ended is restarted after this
    static constexpr const char* kLearnedSetting = "ib_learned_lines";  // "<configured>:<learned>"

    struct Options {
        int lines{kDefaultLines};
        bool delayed_fallback{true};  // reqMarketDataType(3): delayed data where there is no real-time subscription
    };

    // Registers its handlers on `client`: construct it before client.start(). `pacer` (the history provider's)
    // paces keepUpToDate requests; `user` keeps a learned capacity. Both may be null.
    IbLiveProvider(IbClient& client, IbContracts& contracts, hub::DataHub& hub, market::MarketCalendar& cal, Options opts,
                   IbPacer* pacer = nullptr, store::UserStore* user = nullptr, QObject* parent = nullptr);
    ~IbLiveProvider() override;

    QString id() const override { return kId; }
    QVector<market::ResourcePool> pools() const override;
    QVector<market::ResourceCost> stream_cost(const market::LiveDemand& d) const override;
    QVector<market::ResourceCost> snapshot_cost(const Instrument&) const override { return {{"lines", 1}}; }
    int snapshot_batch_max() const override { return 1; }  // IB snapshots are per contract
    void apply(const market::DemandDiff& diff) override;
    void snapshot(const QVector<Instrument>& batch, std::uint8_t missing_channels, Millis deadline,
                  std::function<void(QVector<market::SnapshotResult>)> done) override;
    QHash<InstrumentId, market::SubState> states() const override;
    void set_pools_listener(std::function<void()> fn) override;

    int capacity() const;               // market data lines: configured, or the lower learned value
    int lines_used() const;             // lines held now (streams, keepUpToDate, snapshots in flight)
    int tick_by_tick_capacity() const;
    QSet<InstrumentId> tick_by_tick() const;  // instruments on tick-by-tick now
    bool not_entitled(InstrumentId id) const;
    qint64 requests_sent() const { return requests_; }  // reqMktData, tick-by-tick and keepUpToDate requests
    qint64 cancels_sent() const { return cancels_; }
    // Tests.
    void set_cancel_gap_ms(int ms) { cancel_gap_ms_ = ms; }
    void set_restart_bars_ms(int ms) { restart_bars_ms_ = ms; }

private:
    enum class ReqKind { Mkt, Tbt, Bars, Snap };
    struct ReqRef {
        InstrumentId id{0};
        ReqKind kind{ReqKind::Mkt};
    };
    struct Sub {
        Instrument in;
        std::uint8_t channels{0};
        int priority{0};
        bool pinned{false};
        quint64 seq{0};            // order of arrival, for the tick-by-tick choice
        std::optional<ibproto::Contract> contract;
        bool resolving{false};
        bool refused{false};       // no contract, or not entitled: never requested again this session
        int mkt_id{-1}, tbt_id{-1}, bars_id{-1};
        bool want_tbt{false};
        bool bars_wanted{false};
        market::SubState state{market::SubState::Desired};
        bool seen_rtvolume{false};
        TickFields f;
        BarRec forming;            // keepUpToDate: the bar still forming (t = 0: none)
        Millis last_final{0};      // the last bar time published as final
        bool feed_live{false};     // FeedStatus published as live/delayed
        // An option's fields so far. IB sends each field in its own message and the chain's subscription keeps only
        // the newest payload per interval, so every update publishes all of them (merging unchanged ones is a no-op).
        hub::OptionTick opt;
    };
    struct Snap {
        InstrumentId id{0};
        std::uint8_t missing{0};
        TickFields f;
        int req_id{-1};
        bool done{false};
        quint64 batch{0};
        bool option{false};
        QChar right;               // an option's right ('C' or 'P'; null when unknown)
        hub::OptionTick opt;       // an option's fields, published together when the snapshot ends
    };
    struct SnapBatch {
        QVector<market::SnapshotResult> results;
        int left{0};
        std::function<void(QVector<market::SnapshotResult>)> done;
    };
    struct QueuedSnap {
        Instrument in;
        std::uint8_t missing{0};
        Millis deadline{0};
        quint64 batch{0};
    };

    // GUI thread.
    void resolve_and_subscribe(InstrumentId id);
    void subscribe(InstrumentId id, int delay_ms);
    void choose_tick_by_tick(QVector<QPair<int, int>>& cancels, QVector<InstrumentId>& starts);
    void start_bars(InstrumentId id);
    void schedule_bars_restart(InstrumentId id);
    void send_cancels(const QVector<QPair<int, int>>& cancels);  // (message kind, request id)
    void pump_snapshots();
    void start_snapshot(const QueuedSnap& q, const ibproto::Contract& c);
    void finish_snapshot(quint64 token, bool ok, market::FetchError err);
    void persist_learned(int learned);
    void on_ready(ibproto::Connection& c);  // feed thread
    void on_lost();                         // feed thread

    // Feed thread.
    void on_tick_price(const ibproto::TickPrice& t);
    void on_tick_size(const ibproto::TickSize& t);
    void on_tick_string(const ibproto::TickString& t);
    void on_tick_by_tick(const ibproto::TickByTick& t);
    void on_option_computation(const ibproto::OptionComputation& c);
    void publish_option(InstrumentId id, hub::OptionTick t, quint64 generation);
    void on_req_params(int req_id);
    void on_data_type(int req_id, int type);
    void on_bars(const ibproto::HistoricalData& d);
    void on_bar_update(const ibproto::HistoricalUpdate& u);
    void on_error(const ibproto::ErrorMsg& e);
    void publish_changes(InstrumentId id, std::uint8_t changed);
    void publish_trade(InstrumentId id, double price, double size, Millis time, std::uint8_t updates);
    void publish_feed(InstrumentId id, const QString& state, const QString& message = {});
    void learn_capacity();
    void pools_changed();
    void update_lines();

    IbClient& client_;
    IbContracts& contracts_;
    hub::DataHub& hub_;
    market::MarketCalendar& cal_;
    Options opts_;
    IbPacer* pacer_;
    store::UserStore* user_;
    int cancel_gap_ms_{kCancelGapMs};
    int restart_bars_ms_{kRestartBarsMs};
    qint64 last_cancel_at_{0};          // GUI thread
    Millis next_request_at_{0};         // GUI thread: cancels went out; new requests wait until then
    std::deque<QueuedSnap> snap_queue_; // GUI thread
    QHash<quint64, SnapBatch> batches_; // GUI thread
    quint64 next_batch_{0};
    std::atomic<qint64> requests_{0}, cancels_{0};

    mutable std::mutex m_;  // guards everything below
    QHash<InstrumentId, Sub> subs_;
    QHash<int, ReqRef> by_req_;
    QHash<quint64, Snap> snaps_;   // by token (GUI-side id; the IB request id is Snap::req_id)
    int snaps_in_flight_{0};
    quint64 generation_{0};
    quint64 next_seq_{0};
    int session_capacity_{-1};  // learned this session (-1: none)
    int persisted_capacity_{-1};
    int tbt_capacity_{kTickByTick};
    QSet<InstrumentId> not_entitled_;
    std::function<void()> pools_listener_;
};

}  // namespace swa::ib
