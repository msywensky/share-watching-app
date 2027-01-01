// SPDX-License-Identifier: Apache-2.0
// swa_history: read-through history service over the store (typed coverage per stored series,
// interval derivation, live merging), the live 1-minute bar builder, quote snapshots for panels and
// the read-only LocalApi (design §5.6, §6.3–6.6; docs/ib-alpaca-trading-plan.md, Phase 1 item 5).
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <atomic>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include <trading/data/market_data.hpp>
#include <trading/time/session.hpp>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "market/net.hpp"

namespace swa::store {
class MarketStore;
struct SeriesSpec;
}  // namespace swa::store

namespace swa::history {

// ---------------------------------------------------------------- pure helpers (unit-tested)
struct Range {
    Millis from{0}, to{0};
    friend bool operator==(const Range&, const Range&) = default;
};
// [from, to) minus the union of `covered`.
QVector<Range> subtract(Range want, QVector<Range> covered);
QVector<Range> split_range(Range r, qint64 max_len);

// Session-anchored intraday aggregation; bars outside every segment are dropped. Each bar gets the volume-weighted
// price of its source bars (BarRec::vw) and, with `regular`, that of its regular-session part where it has only one.
QVector<BarRec> aggregate_intraday(const QVector<BarRec>& src, int minutes, const trading::time::SessionCalendar& cal,
                                   bool clock_aligned, const trading::time::TimeZone* zone,
                                   const trading::time::SessionCalendar* regular = nullptr);
double typical_price(const BarRec& b);  // HLC3
// The volume-weighted mean and variance of the prices of some bars (each counts with its own, or as its HLC3).
struct PriceMoments {
    double v{0}, mean{0}, m2{0};
    void add(double volume, double price, double variance) {
        if (!std::isfinite(volume) || !(volume > 0) || !std::isfinite(price)) return;
        const double total = v + volume, d = price - mean;
        m2 += volume * variance + d * d * v * volume / total;
        mean += d * volume / total;
        v = total;
    }
    void add(const BarRec& b) {
        if (std::isfinite(b.vw)) add(b.v, b.vw, b.vvar);
        else add(b.v, typical_price(b), 0);
    }
};
// ISO-week (Mon–Sun) or calendar-month aggregation of daily bars in exchange time.
QVector<BarRec> aggregate_calendar(const QVector<BarRec>& daily, bool weekly, const trading::time::TimeZone* zone);
QVector<BarRec> filter_session(const QVector<BarRec>& src, const trading::time::SessionCalendar& cal);
// Trading time (ms) in [from, to) by the session calendar (0 while the market is closed).
Millis trading_time_between(const trading::time::SessionCalendar& cal, Millis from, Millis to);

// Design §6.4 source selection for an interval and lookback.
// `unavailable`: bit (1 << SourceInterval) set for each resolution the provider has no data for on
// this symbol. The choice then falls back along 1m -> 5m -> 1h -> 1d; when the chart must show
// coarser bars than its interval, `notice` says so.
SourceInterval choose_source(Interval iv, qint64 range_days, bool& clock_aligned, QString& notice, int unavailable = 0);
inline int source_bit(SourceInterval s) { return 1 << int(s); }
qint64 default_lookback_days(Interval iv);

// ---------------------------------------------------------------- HistoryService
// Owner: GUI thread (loads and rebuilds run on the thread pool; store writes go through StoreWriter).
class HistoryService : public QObject {
    Q_OBJECT
public:
    HistoryService(store::MarketStore& store, market::MarketCalendar& cal, market::InstrumentMaster& master,
                   hub::DataHub& hub, QObject* parent = nullptr);
    ~HistoryService() override;

    void set_provider(market::IHistoryProvider* p);
    market::IHistoryProvider* provider() const { return provider_; }
    // The stored series a provider's bars of this instrument and resolution go to.
    store::SeriesSpec series_spec(const Instrument& in, SourceInterval src) const;
    qint64 series_id(const Instrument& in, SourceInterval src, bool create = true);
    // The 1-minute series live minutes are written to (LiveBarBuilder); 0 when unknown.
    qint64 live_series(InstrumentId id);

    // Rebuilds the open series of an instrument from the store (new bars arrived), without fetching.
    void rebuild_instrument(InstrumentId id);
    // Loads the open series of an instrument again (fetching what is missing).
    void reload_instrument(InstrumentId id);
    // A gap or a correction in the stream: the recent range of the instrument's open series is
    // fetched again once (reconciliation), whatever its coverage says.
    void reconcile(InstrumentId id, Millis from, Millis to);

    // Opens (or keeps open) a series: returns the current snapshot (possibly empty) and loads
    // the default lookback in the background. Thread-safe. `priority` (market::RequestPriority) is for what has to be
    // requested: Interactive for a chart. A series still loading at a worse one is raised to it.
    BarSeriesPtr open(const SeriesKey& key, int priority = market::Interactive);
    BarSeriesPtr snapshot(const SeriesKey& key) const;
    // The last close keeps the snapshot for a quick reopen, for the kClosedKept series closed most recently. The bars of an
    // older one stay in the store, and opening it reads them again.
    void close(const SeriesKey& key);
    static constexpr int kClosedKept = 24;
    // Whether a load of the series is running or due. A snapshot with nothing pending may still be the one before it.
    bool loading(const SeriesKey& key) const;
    // What fetch_failed said about the series' last load; empty when it went well, or none has ended.
    QString load_error(const SeriesKey& key) const;
    int cached_series() const;  // open and closed ones held in memory (tests)
    void extend_back(const SeriesKey& key);
    void reload(const SeriesKey& key);
    // Rebuilds every open series (the trading calendar changed).
    void reload_all();
    // Synchronous read of a fully-built series from the store only (no network); worker threads.
    BarSeriesPtr build_now(const SeriesKey& key, Millis from);

    // Chart-interval live events for the NTF provider. The sink runs on the GUI thread.
    using LiveSink = std::function<void(const trading::data::DataEvent&)>;
    int subscribe_live(const SeriesKey& key, LiveSink sink);
    void unsubscribe_live(int id);
    QSet<InstrumentId> open_instruments() const;

    static trading::data::Bar to_ntf(const BarRec& b, bool confirmed);
    void refresh_tick();  // public for tests: session-end reconciliation

    // Split check (provider-neutral; docs/ib-alpaca-trading-plan.md, Phase 2 item 5): at most once per
    // instrument per day, the newest stored final daily bars are fetched again for their exact dates
    // and the closes compared. A ratio beyond 1% invalidates the instrument's stored bars only when
    // confirmed by the provider's corporate actions or by two stored bars showing the same ratio;
    // then every series of the instrument is cleared and loaded again. Runs when a series opens;
    // public for tests. `done` (optional) gets whether the bars were invalidated.
    void check_splits(InstrumentId id, std::function<void(bool invalidated)> done = nullptr);
    int split_probes() const { return split_probes_; }

Q_SIGNALS:
    void series_updated(swa::SeriesKey key, bool revised);  // queued to the GUI thread
    // A split: the instrument's stored bars were cleared and its open series are loading again. Bars kept from a series closed
    // since have the old prices.
    void instrument_reloaded(swa::InstrumentId id);
    void series_live(swa::SeriesKey key);
    void fetch_failed(swa::SeriesKey key, QString message);

private:
    // One live minute of a chart as the stream gave it: the provider's own bar (IB keepUpToDate, Alpaca,
    // demo) and the one LiveBarBuilder builds from trades. The provider's bar is the one shown; a newer
    // trade only moves its close (and the high or low the close passes) until its final bar arrives, which
    // is shown as it is.
    struct LiveMinute {
        BarRec provider, trades;
        bool has_provider{false}, has_trades{false};
        bool final{false};              // the provider's finished bar
        bool close_from_trades{false};  // the newest close came from trades
        BarRec shown() const;
    };
    struct Entry {
        SeriesKey key;
        Millis from{0};
        int refs{0};
        BarSeriesPtr snap;
        bool loading{false};
        bool reload_pending{false};
        int load_priority{market::Interactive};  // of the load running, or the last one
        int open_priority{market::Interactive};  // the best it was opened with since nobody had it open: no load is better
        quint64 closed_seq{0};                    // when it was last closed: the lowest is dropped first
        Millis last_refresh{0};
        Millis reconcile_from{0}, reconcile_to{0};  // a range to fetch again regardless of coverage
        bool waiting_for_provider{false};           // the last load failed because the provider was not connected
        QString error;                              // why the last load failed; empty when it didn't
        // Live merging state.
        Millis history_cutoff{0};
        QVector<BarRec> live_bars;  // chart-interval live bars (provisional), ascending
        bool live_merge_last{false};
        QMap<Millis, LiveMinute> bucket_minutes;  // live 1-minute bars after the history (latest version of each)
        BarRec bucket_base;                   // history part of the bucket starting at bucket_base.t
        bool bucket_base_valid{false};
        // Forgets the live merge (and the snapshot's live tail): after a rebuild, or when the last
        // window closes, since live updates stop reaching an entry nobody has open.
        void reset_live() {
            live_bars.clear();
            live_merge_last = false;
            bucket_minutes.clear();
            bucket_base_valid = false;
        }
    };
    void schedule_load(const SeriesKey& key, int priority);
    void load(const SeriesKey& key);
    Millis daily_bar_start(const QString& exchange, Millis t) const;  // of the daily bar whose 24 hours hold t
    // The load is over: loads again when asked meanwhile (or `again`), else lets go of what is closed and old.
    void finish_load(const SeriesKey& key, Millis at, bool again);
    void drop_closed();  // with m_ held
    QHash<QString, QDate> reconciled_day_;  // by series: session-end reconciliation done for this day (kept when a series is dropped)
    int load_priority(const SeriesKey& key) const;
    void raise_load(InstrumentId id, int priority);
    // Background loads and rebuilds still running: the destructor waits for them (they use `this`).
    std::atomic<int> active_{0};
    template <class F>
    void run_async(F f);
    BarSeriesPtr build(const SeriesKey& key, Millis from, const Instrument& in, QString* notice_out);
    // Resolutions the provider has no data for on this symbol (source_bit mask).
    int unavailable_sources(const Instrument& in);
    void on_live_bar(const hub::LiveBar& lb);
    void on_feed_status(const hub::FeedStatus& f);
    void publish_snapshot(const SeriesKey& key, BarSeriesPtr s, bool revised);
    void ensure_live_sub(InstrumentId id);
    void fail(const SeriesKey& key, const QString& message);

    store::MarketStore& store_;
    market::MarketCalendar& cal_;
    market::InstrumentMaster& master_;
    hub::DataHub& hub_;
    market::IHistoryProvider* provider_{nullptr};
    mutable std::recursive_mutex m_;
    QHash<QString, Entry> entries_;  // by key.str()
    std::map<int, std::pair<SeriesKey, LiveSink>> live_sinks_;
    int next_sink_{1};
    quint64 close_seq_{0};
    QSet<qint64> daily_repaired_;  // stored daily series whose part-day bars were asked for again (m_): once per run
    struct LiveSubs {
        hub::Subscription bars, session, feed;
    };
    std::map<InstrumentId, LiveSubs> live_subs_;
    // Stream gaps (design: "a stream gap triggers one authoritative re-fetch"): when an instrument's
    // stream stopped, by instrument; reconciled when it streams again.
    struct StreamState {
        bool streaming{false};
        Millis lost_at{0};
        bool initial_reconciled{false};
    };
    std::map<InstrumentId, StreamState> stream_;
    hub::Subscription generation_sub_;
    // The provider's connection (BrokerStatusTopic): series that failed while it was down load again when it connects.
    hub::Subscription provider_sub_;
    bool provider_connected_{false};
    void on_provider_status(const hub::BrokerStatus& st);
    std::atomic<quint64> live_generation_{0};
    QHash<InstrumentId, Instrument> instruments_;
    QTimer refresh_;
    std::atomic<quint64> revision_{1};
    QHash<InstrumentId, QDate> split_checked_;  // guarded by m_: the day each instrument was last checked
    std::atomic<int> split_probes_{0};
};

// ---------------------------------------------------------------- live bar builder (design §5.6)
// Owner: GUI thread (ordered, queued delivery of trades). Builds provisional 1-minute bars from
// trades, publishes LiveBarTopic and posts completed minutes to the store as provisional rows of the
// series `set_series` names.
class LiveBarBuilder : public QObject {
    Q_OBJECT
public:
    LiveBarBuilder(hub::DataHub& hub, store::MarketStore& store, QObject* parent = nullptr);
    quint64 generation() const { return generation_; }
    void set_series(std::function<qint64(InstrumentId)> fn) { series_ = std::move(fn); }
    void track(InstrumentId id);
    void untrack(InstrumentId id);

private:
    void on_trade(const hub::TradeEvent& e);
    hub::DataHub& hub_;
    store::MarketStore& store_;
    std::function<qint64(InstrumentId)> series_;
    std::map<InstrumentId, hub::Subscription> subs_;
    QHash<InstrumentId, BarRec> current_;
    hub::Subscription generation_sub_;
    quint64 generation_{0};
};

// ---------------------------------------------------------------- quotes for panels
class QuoteWatch;

// Owner: GUI thread. Keeps a SnapshotTopic value per watched instrument from the stream (TradeTopic,
// QuoteTopic) and the SessionBar channel (SessionTopic). An option's price fields (bid, ask, last, volume,
// previous close) come from its OptionTickTopic instead; its Greeks and model fields stay on OptionTickTopic.
// Opens no history. A snapshot value older than a stream value never overwrites it.
class QuoteService : public QObject {
    Q_OBJECT
public:
    QuoteService(hub::DataHub& hub, market::MarketCalendar& cal, QObject* parent = nullptr);
    void watch(const Instrument& in);  // refcounted
    void unwatch(InstrumentId id);
    std::optional<hub::QuoteSnapshot> snapshot(InstrumentId id) const;
    // The channels a demand still lacks for this instrument (for SnapshotRotator priming).
    std::uint8_t missing_channels(InstrumentId id, std::uint8_t wanted) const;
    // The one way to need a price: a consumer holds the instrument while it shows or uses it. The
    // snapshot exists only while someone holds it, so every price comes from this store.
    QuoteWatch hold(const Instrument& in);

private:
    struct W {
        Instrument in;
        int refs{0};
        hub::QuoteSnapshot snap;
        hub::Subscription trade, quote, session;  // stocks
        hub::Subscription option;                 // options: OptionTickTopic
    };
    void on_option_tick(InstrumentId id, const hub::OptionTick& t);
    void publish(InstrumentId id);
    hub::DataHub& hub_;
    market::MarketCalendar& cal_;
    std::map<InstrumentId, W> w_;
    hub::Subscription generation_sub_;
    quint64 generation_{0};
};

// A hold on one instrument's quote (QuoteService::hold). Move-only; the hold ends when it is destroyed
// or replaced, so a panel that drops an instrument releases it without bookkeeping.
class QuoteWatch {
public:
    QuoteWatch() = default;
    QuoteWatch(QuoteService* quotes, InstrumentId id) : quotes_(quotes), id_(id) {}
    QuoteWatch(QuoteWatch&& o) noexcept : quotes_(std::exchange(o.quotes_, nullptr)), id_(o.id_) {}
    QuoteWatch& operator=(QuoteWatch&& o) noexcept {
        if (this != &o) {
            release();
            quotes_ = std::exchange(o.quotes_, nullptr);
            id_ = o.id_;
        }
        return *this;
    }
    QuoteWatch(const QuoteWatch&) = delete;
    QuoteWatch& operator=(const QuoteWatch&) = delete;
    ~QuoteWatch() { release(); }
    void release() {
        if (quotes_) quotes_->unwatch(id_);
        quotes_ = nullptr;
    }

private:
    QPointer<QuoteService> quotes_;  // the app's QuoteService outlives its holders; a QPointer makes that safe
    InstrumentId id_{0};
};

// ---------------------------------------------------------------- LocalApi (design §6.6)
// Read-only JSON views of the cache, for scripts and diagnostics.
class LocalApi {
public:
    LocalApi(store::MarketStore& store, market::MarketCalendar& cal, market::InstrumentMaster& master)
        : store_(store), cal_(cal), master_(master) {}
    QJsonArray eod(const QString& symbol, const QDate& from, const QDate& to, QChar period = 'd') const;
    QJsonArray intraday(const QString& symbol, const QString& interval, qint64 from_s, qint64 to_s) const;
    QJsonArray search(const QString& query, int limit = 15) const;
    QJsonObject coverage(const QString& symbol) const;

private:
    std::optional<Instrument> find(const QString& symbol) const;
    qint64 series_for(const Instrument& in, SourceInterval iv) const;
    store::MarketStore& store_;
    market::MarketCalendar& cal_;
    market::InstrumentMaster& master_;
};

}  // namespace swa::history
