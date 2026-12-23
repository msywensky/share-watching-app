// SPDX-License-Identifier: Apache-2.0
// swa_store: the market cache (one file per history provider: market-ib.db, market-alpaca.db,
// market-demo2.db) and the user database (user2.db), fresh v1 schemas
// (docs/ib-alpaca-trading-plan.md, "Fresh schema"). The legacy files (market.db, market-demo.db,
// user.db) are never opened or changed.
#pragma once

#include <QDate>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QJsonObject>
#include <QString>
#include <QVariant>
#include <QVector>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "base/types.hpp"
#include "store/db.hpp"

namespace swa::store {

// File names (in the data directory).
inline constexpr const char* kUserDbFile = "user2.db";
inline constexpr const char* kDemoMarketDbFile = "market-demo2.db";
inline constexpr const char* kAlpacaMarketDbFile = "market-alpaca.db";
inline constexpr const char* kIbMarketDbFile = "market-ib.db";
// The legacy (pre-Phase 1) files: left untouched (a test asserts they are unchanged byte for byte).
inline const QStringList kLegacyDbFiles = {"market.db", "market-demo.db", "user.db"};

// ---------------------------------------------------------------- StoreWriter
// One writer per database connection: it owns the write transactions and serialises writes from
// any thread (queue in, batched transactions out). Jobs that arrive while a batch runs go into the
// next transaction together. `run` waits for its job; `post` doesn't (e.g. live bars).
class StoreWriter {
public:
    using Job = std::function<void(Db&)>;
    StoreWriter(Db& db, std::recursive_mutex& db_mutex);
    ~StoreWriter();  // finishes the queued jobs
    // Waits for the job's transaction; true if it committed (the order journal's intent-before-transmit needs to know).
    // Waits for the commit. False: nothing of it is in the file (it doesn't run at all without a transaction).
    bool run(Job job);
    std::future<bool> submit(Job job);  // queues it; the answer is run's
    void post(Job job);
    void flush();  // waits until everything posted so far is committed
    qint64 batches() const { return batches_; }
    qint64 jobs() const { return jobs_; }

private:
    struct Item {
        Job job;
        std::shared_ptr<std::promise<bool>> done;
    };
    void loop();
    Db& db_;
    std::recursive_mutex& db_m_;
    std::mutex q_m_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    bool stop_{false};
    std::atomic<qint64> batches_{0}, jobs_{0};
    std::thread thread_;
};

// ---------------------------------------------------------------- market cache
// The stored identity of a series: bars, coverage and availability bounds all key on it, so TRADES
// and MIDPOINT, or SIP and IEX bars of one instrument and interval never overwrite each other
// (the plan's "market::SeriesKey namespace"; distinct from the chart's swa::SeriesKey).
struct SeriesSpec {
    InstrumentId instrument{0};
    SourceInterval interval{SourceInterval::D1};
    QString feed{"demo"};             // 'sip' | 'iex' | 'opra' | 'indicative' | 'ib' | 'demo'
    QString price_basis{"trades"};    // 'trades' | 'midpoint'
    QString session_scope{"extended"};  // 'extended' | 'regular'
    QString adjustment{"split"};      // 'split'
    friend bool operator==(const SeriesSpec&, const SeriesSpec&) = default;
    QString str() const;
};
using SeriesId = qint64;

// Typed coverage: a fetch result is covered (final or provisional), empty or unavailable. An error
// is never written as coverage.
enum class CoverageStatus : int { Final = 0, Provisional = 1, Empty = 2, Unavailable = 3 };
struct Coverage {
    Millis from{0}, to{0};  // [from, to)
    CoverageStatus status{CoverageStatus::Final};
    Millis fetched_at{0};
    bool covered() const { return status == CoverageStatus::Final || status == CoverageStatus::Provisional; }
};

struct SearchFilter {
    QString kind;  // empty = any; "stock" | "etf" | "option"
};

// Observed trading hours overriding the calendar rules (Alpaca /v2/calendar, IB liquidHours).
struct CalendarDay {
    QDate date;
    int open_min{-1}, close_min{-1};  // minutes after midnight, exchange time; -1 = closed
    QString source;                   // 'alpaca' | 'ib'
    bool closed() const { return open_min < 0 || close_min <= open_min; }
    friend bool operator==(const CalendarDay&, const CalendarDay&) = default;
};

// One option chain list: (provider, feed, underlying, expiry, option root), the key of the per-day
// chain cache (docs/ib-alpaca-trading-plan.md, Phase 3 item 3).
struct ChainKey {
    QString provider, feed;
    InstrumentId underlying{0};
    QDate expiry;
    QString root;
    QString str() const {
        return provider + "|" + feed + "|" + QString::number(underlying) + "|" + expiry.toString(Qt::ISODate) + "|" + root;
    }
};
// A chain contract with the open interest the contract list reported (NaN when none).
struct ChainContractRow {
    Instrument instrument;
    double open_interest{kNaN};
    QDate oi_date;
};

class MarketStore {
public:
    static std::unique_ptr<MarketStore> open(const QString& path, QString* error = nullptr);
    ~MarketStore();
    const QString& path() const { return path_; }
    StoreWriter& writer() { return *writer_; }

    // Instruments ---------------------------------------------------------
    // Options: the underlying must already exist (InstrumentMaster upserts it first);
    // underlying 0 is stored as NULL.
    InstrumentId upsert_instrument(const Instrument& in);
    void upsert_instruments(const QVector<Instrument>& list);  // one transaction
    std::optional<Instrument> instrument(InstrumentId id);
    std::optional<Instrument> find(const QString& symbol);  // ticker or compact OCC, case-insensitive
    // Wildcard (* ?) on symbol and name, or FTS5 prefix match on words. Case-insensitive.
    QVector<Instrument> search(const QString& query, int limit, const SearchFilter& filter = {});
    QVector<Instrument> options_of(InstrumentId underlying, const QDate& expiry = {});
    // The options InstrumentMaster::repair_option_underlyings looks at: no chain wrote them (chain_fetched_at is NULL: only
    // upsert_chain sets it), their root (option_root, else the OCC symbol's) ends in a digit or is one of `roots`
    // (case-insensitive), and they are held under the stock that root names without its trailing digits (what
    // InstrumentMaster::ensure gave before 0016's C2). A row once repaired, or written by a chain, isn't returned again.
    QVector<Instrument> options_for_root_repair(const QStringList& roots);
    // Points stored options at other underlyings, (option, underlying) pairs, in one transaction
    // (InstrumentMaster::repair_option_underlyings). A pair whose first id isn't an option changes nothing.
    void set_option_underlyings(const QVector<QPair<InstrumentId, InstrumentId>>& changes);
    int instrument_count();
    // Option chains: stores one expiry's contracts of one root in a transaction (the underlying must
    // already exist), with their open interest, and records when the list was fetched for `key`.
    // Returns the contracts with their ids.
    QVector<Instrument> upsert_chain(const ChainKey& key, const QVector<ChainContractRow>& contracts, Millis fetched_at);
    std::optional<Millis> chain_fetched_at(const ChainKey& key);
    // The stored contracts of an expiry (all roots when `root` is empty), by strike, with open interest.
    QVector<ChainContractRow> chain(InstrumentId underlying, const QDate& expiry, const QString& root);

    // Series, bars and coverage ---------------------------------------------
    SeriesId series(const SeriesSpec& spec, bool create = true);  // 0 when absent and !create
    QVector<QPair<SeriesId, SeriesSpec>> series_of(InstrumentId instrument);
    // Final rows replace provisional ones; provisional rows never replace final ones.
    // False: not saved (another program held the file too long). Their range must then not be recorded as covered, or it
    // would never be asked for again.
    bool write_bars(SeriesId series, const QVector<BarRec>& bars);
    void post_bars(SeriesId series, const QVector<BarRec>& bars);  // queued, doesn't wait (live minutes)
    // Several series in one transaction (e.g. each minute's final bars for all symbols).
    void write_bars_batch(const QVector<QPair<SeriesId, QVector<BarRec>>>& batch);
    QVector<BarRec> read_bars(SeriesId series, Millis from, Millis to, int limit = -1, bool newest_first = false);
    std::optional<BarRec> last_bar(SeriesId series);
    std::optional<BarRec> first_bar(SeriesId series);
    qint64 bar_count(SeriesId series);
    void add_coverage(SeriesId series, Millis from, Millis to, CoverageStatus status);
    QVector<Coverage> coverage(SeriesId series);  // merged per status, ascending
    void clear_coverage(SeriesId series, Millis from, Millis to);
    // The instrument's first available trade time (IB head timestamp): ranges before it are never requested.
    void set_instrument_earliest(InstrumentId id, Millis t);
    std::optional<Millis> instrument_earliest(InstrumentId id);

    // Calendar overrides ----------------------------------------------------
    void write_calendar_days(const QVector<CalendarDay>& days);
    QVector<CalendarDay> calendar_days(const QDate& from = {}, const QDate& to = {});

    // Negative cache ----------------------------------------------------------
    void negative_put(const QString& key, Millis expires_at);
    bool negative_has(const QString& key);

    // Maintenance -----------------------------------------------------------
    struct UsageRow {
        InstrumentId id;
        QString symbol;
        qint64 bars;
    };
    QVector<UsageRow> usage();
    void purge_instrument(InstrumentId id);
    void prune(SourceInterval iv, Millis older_than);
    void optimize();
    void vacuum();
    qint64 file_size() const;

private:
    MarketStore() = default;
    Instrument row_to_instrument(Stmt& s);
    InstrumentId upsert_locked(Db& db, const Instrument& in);
    void write_bars_locked(Db& db, SeriesId series, const QVector<BarRec>& bars);
    std::unique_ptr<Db> db_;
    std::recursive_mutex m_;
    std::unique_ptr<StoreWriter> writer_;
    QString path_;
    std::mutex series_m_;
    QHash<QString, SeriesId> series_cache_;
    QHash<SeriesId, SourceInterval> series_interval_;
};

// ---------------------------------------------------------------- user2.db
struct WatchItem {
    qint64 id{0};
    qint64 list_id{0};
    QString symbol;        // ticker or OCC symbol: how a row finds its instrument (ids differ per market file)
    QString display_name;  // override
    int decimals{-1};
    int position{0};
    QJsonObject config;    // alert colour thresholds etc.
};

struct Watchlist {
    qint64 id{0};
    QString name;
    int position{0};
};

// A broker's own contract data, keyed by broker and symbol (ticker or OCC), so it works whichever
// history provider is active. A cache: rows can be dropped at any time.
struct BrokerContractRow {
    QString broker, symbol, ref;
    bool tradable{false};
    QJsonObject detail;  // e.g. IB: conId, minTick, marketRuleId, tradingClass, liquidHours, timeZoneId
    Millis fetched_at{0};
};

class UserStore {
public:
    static std::unique_ptr<UserStore> open(const QString& path, QString* error = nullptr);
    ~UserStore();
    StoreWriter& writer() { return *writer_; }
    // The schema version the file had when it was opened (before any migration), and the newest this build knows. A file
    // a newer build has opened is newer than this build: its order journal may hold what this build can't read in full
    // (decision 0018, "Older builds"), so the order service refuses trading on it.
    int opened_version() const { return opened_version_; }
    static int known_version();
    bool newer_than_build() const { return opened_version_ > known_version(); }

    // Settings, from any thread. Read once, when the store opens: a read never touches the file, and a change another
    // process makes to it shows after a restart. A write is seen by the next read at once; it is committed when set_setting
    // returns for the keys keys::waits names (store/setting_keys.hpp), and soon after for the others. (Committed survives a
    // crash of the app; a power cut can lose the last commits, as for the order journal: WAL with synchronous=NORMAL.)
    QVariant setting(const QString& key, const QVariant& fallback = {});
    // False: it could not be saved. Reads return it until the app closes, and it is in unsaved_settings() until a later
    // write of it succeeds. A value equal to the stored one isn't written again, unless it is unsaved.
    bool set_setting(const QString& key, const QVariant& value);
    // One entry of a setting that is a JSON object, committed when this returns: the file's other entries stay as they are,
    // whatever this copy of them says (another window of the app may have changed them).
    bool set_setting_entry(const QString& key, const QString& entry, const QVariant& value);
    void remove_setting(const QString& key);
    bool has_setting(const QString& key);  // a row is stored for it, readable or not
    QStringList unsaved_settings();        // the keys whose last waited write failed

    QVector<Watchlist> watchlists();
    qint64 add_watchlist(const QString& name);
    QVector<WatchItem> watch_items(qint64 list_id);
    qint64 add_watch_item(const WatchItem& item);
    void update_watch_item(const WatchItem& item);
    void remove_watch_item(qint64 id);
    void reorder_watch_items(qint64 list_id, const QVector<qint64>& ids);

    // A chart window's saved setup (chart settings and layers) per symbol; symbol "" is the default.
    std::optional<QJsonObject> layout_template(const QString& symbol);
    void save_layout_template(const QString& symbol, const QJsonObject& setup);
    void delete_layout_template(const QString& symbol);

    bool is_trusted(const QString& path, const QString& sha256);
    void trust(const QString& path, const QString& sha256);

    void save_workspace(const QString& name, const QJsonObject& ws);
    std::optional<QJsonObject> workspace(const QString& name);
    QStringList workspace_names();

    void register_script(const QString& id, const QString& dir);
    QVector<QPair<QString, QString>> scripts();
    void unregister_script(const QString& id);

    std::optional<BrokerContractRow> broker_contract(const QString& broker, const QString& symbol);
    void put_broker_contract(const BrokerContractRow& row);
    void put_broker_contracts(const QVector<BrokerContractRow>& rows);  // one transaction
    void clear_broker_contracts(const QString& broker);

    // The order journal's tables (order_op, order_event) are created
    // here; trading::OrderJournal (Phase 8) reads and appends through this connection.
    Db& db() { return *db_; }
    std::recursive_mutex& mutex() { return m_; }

private:
    UserStore() = default;
    std::unique_ptr<Db> db_;
    std::recursive_mutex m_;
    bool load_settings(QString* error);
    bool saved(const QString& key, bool ok);
    std::unique_ptr<StoreWriter> writer_;
    int opened_version_{0};
    std::mutex settings_m_;              // never held while waiting for the writer or the database
    QHash<QString, QVariant> settings_;  // the setting table, each value as it reads back from its JSON
    QSet<QString> unreadable_;           // stored rows that aren't a JSON array of one value
    QSet<QString> unsaved_;
};

QString iso_day(Millis utc_ms);  // YYYY-MM-DD (UTC)

}  // namespace swa::store
