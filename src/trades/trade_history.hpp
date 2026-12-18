// SPDX-License-Identifier: Apache-2.0
// swa_trades: TradeHistoryService (docs/trade-history-plan.md, H3). Holds the journal's fill rows read so far and the
// trades derived from them, for the trade history page. GUI thread only; it reads the journal lazily (nothing before the
// page is first shown), in chunks, and only new rows after an execution. Read-only: it never writes a store, and nothing
// on the order path reads it.
#pragma once

#include <QFuture>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "hub/hub.hpp"
#include "trades/round_trips.hpp"

namespace swa::orders {
class OrderJournal;
}

namespace swa::trades {

// Where the fill rows come from.
class FillSource {
public:
    virtual ~FillSource() = default;
    // At most `limit` rows with an id above `after_id`, oldest first.
    virtual QVector<orders::FillRow> read(qint64 after_id, int limit) = 0;
    virtual bool synthetic() const { return false; }
};

// The order journal (OrderJournal::read_fills).
class JournalFillSource final : public FillSource {
public:
    explicit JournalFillSource(orders::OrderJournal& journal) : journal_(journal) {}
    QVector<orders::FillRow> read(qint64 after_id, int limit) override;

private:
    orders::OrderJournal& journal_;
};

// --demo --demo-trade-history: about three years of deterministic synthetic fills for the demo account (broker "demo",
// account DEMO001, paper), up to env.now. Held in memory only: never written to user2.db.
//
// The latest session (today's, once 15 minutes of it have passed, else the last one) has a fixed set on the demo's own
// symbols instead, for the chart smoke test (0016): a DEMO1 stock round trip, a DEMO1 call scaled out in two fills, a
// short DEMO1 put, an open DEMO2 stock position and an open DEMO2 call. `price` (DemoMarket::price_at in main.cpp) puts
// the stock fills at the demo's own prices; without it they use fixed ones.
class SyntheticFillSource final : public FillSource {
public:
    using PriceAt = std::function<std::optional<double>(const QString& symbol, Millis t)>;
    explicit SyntheticFillSource(const Env& env, quint32 seed = 20261213, PriceAt price = {});
    QDate showcase_day() const { return showcase_; }  // the session with the fixed set; invalid when there is none
    QVector<orders::FillRow> read(qint64 after_id, int limit) override;
    bool synthetic() const override { return true; }
    int size() const { return rows_.size(); }

private:
    QVector<orders::FillRow> rows_;
    QDate showcase_;
};

class TradeHistoryService : public QObject {
    Q_OBJECT
public:
    // `hub` (optional) gives the brokers' position lists for the completeness check, while the page is shown.
    TradeHistoryService(std::unique_ptr<FillSource> source, Env env, hub::DataHub* hub = nullptr, QObject* parent = nullptr);
    ~TradeHistoryService() override;

    void set_env(Env env);  // rebuilds what has been read
    const Env& env() const { return env_; }
    void set_chunk(int rows) { chunk_ = std::max(1, rows); }  // rows a read takes at a time (5,000)
    // From this many rows a rebuild runs on a worker thread, and the previous result stays shown until it is done (decision
    // 0015, H3 measurement). Below it a rebuild is immediate.
    void set_worker_rows(int rows) { worker_rows_ = std::max(0, rows); }
    void set_include_demo(bool on);  // the demo broker's accounts (Env::is_demo) are listed only in --demo (D2)
    bool synthetic() const { return source_->synthetic(); }

    // A reader's hold on the service (decision 0016): the service is active while at least one lease is held. The page
    // holds one while it is shown, and each chart window while its Trades layer is shown (C3). Nothing is read before the
    // first lease; while none is held, new executions only mark the history stale, and the next lease reads them. A lease
    // is released when it is destroyed or reset, and may outlive the service.
    class Lease {
    public:
        Lease() = default;
        Lease(Lease&& o) noexcept : svc_(std::exchange(o.svc_, nullptr)) {}
        Lease& operator=(Lease&& o) noexcept {
            if (this != &o) {
                release();
                svc_ = std::exchange(o.svc_, nullptr);
            }
            return *this;
        }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        ~Lease() { release(); }
        void release();
        bool held() const { return !svc_.isNull(); }

    private:
        friend class TradeHistoryService;
        explicit Lease(TradeHistoryService* s) : svc_(s) {}
        QPointer<TradeHistoryService> svc_;
    };
    [[nodiscard]] Lease lease();
    int leases() const { return leases_; }
    bool active() const { return leases_ > 0; }
    // OrderService::executions_changed (already one per event-loop turn): read the new rows on the next turn, if shown.
    void on_executions_changed();
    // The Refresh button: forget what was read and read every row again.
    void refresh();
    // After the Settings dialog closes: the fee rates may have changed (D6). And after the page's Clear history or Restore
    // writes an account's history start (D18).
    void reload_settings();
    // Where an account's history starts now (D18, Env::history_start); nullopt: from its first fill. Applied to paper fills
    // only.
    std::optional<Millis> history_start(const QString& broker, const QString& account) const;
    // InstrumentMaster::master_updated: forget the master's answers (a symbol it didn't know may be known now) and rebuild.
    void on_instruments_changed();
    // The clock's timer: at the regular close (expiring options close, D3) and at New York midnight (YTD moves). Public so a
    // test can drive it with its own clock.
    void on_clock();
    Millis next_clock() const { return next_clock_; }

    bool loaded() const { return built_; }     // the first read's trades are built (they stay shown through a refresh)
    bool reading() const { return reading_; }  // a read is in progress
    bool rebuilding() const { return worker_busy_; }  // a worker is rebuilding
    quint64 generation() const { return generation_; }
    // The generation trades(), fills() and accounts() are from. Behind generation() while a worker rebuilds: a reader keyed
    // on it (a chart's Trades layer) rebuilds on the changed() that applies it.
    quint64 applied_generation() const { return applied_generation_; }
    QDate today() const;  // New York
    // The last date a fill made now lands on: today, or the next trading day after the close on a weekend or holiday
    // evening (D16), within today's year. YTD runs to it, and the month box lists its month.
    QDate through() const;
    QVector<Timeframe> timeframes() const;
    const QVector<Fill>& fills() const { return normalised_.fills; }
    const Trades& trades() const { return trades_; }
    const QVector<Account>& accounts() const { return accounts_; }
    int skipped() const { return normalised_.skipped.size(); }
    int before_start() const { return normalised_.before_start; }  // fills left out by a paper account's history start (D18)
    int row_count() const { return rows_.size(); }
    // The journal's open positions against the broker's complete list, for one account (D5). Its skipped count is that
    // account's, plus rows no broker can be named for.
    Completeness completeness(const QString& broker, const QString& account) const;

    // What the page shows for one selection: computed once per selection and kept until the next rebuild.
    struct Results {
        Summary summary;
        QVector<CurvePoint> curve;
        QVector<TickerRow> tickers;
        CallsPuts calls_puts;
        QStringList underlyings;
        std::optional<int> latest_month;
    };
    Results results(const Selection& s) const;  // a copy (implicitly shared): safe to keep across a rebuild
    MonthGrid month_grid(const Selection& s, int year, int month) const;
    QVector<Trade> closing_between(const Selection& s, const QDate& from, const QDate& to) const;

    // Measurements and tests.
    int reads() const { return reads_; }
    qint64 last_rebuild_ms() const { return last_rebuild_ms_; }
    qint64 longest_read_ms() const { return longest_read_ms_; }

Q_SIGNALS:
    void changed();                    // trades, accounts or anything derived changed
    void reading_changed(bool reading);
    void completeness_changed();       // a broker's position list changed while shown

private:
    // What a rebuild derives from the rows, on whichever thread it runs.
    struct Built {
        quint64 generation{0};
        Normalised normalised;
        Trades trades;
        QVector<Account> accounts;
        qint64 ms{0};
    };
    static Built compute(const QVector<orders::FillRow>& rows, const Env& env, bool include_demo, quint64 generation);
    void start_worker();
    // The Env a rebuild uses: the GUI-thread functions resolved now, the instrument lookups through a cache kept between
    // rebuilds.
    Env rebuild_env();
    void apply(Built b);
    void activate(bool on);  // the first lease taken, or the last released
    void schedule_read();
    void read_step();
    void rebuild();
    void arm_clock();
    void watch_positions();
    void log_new_skips();

    std::unique_ptr<FillSource> source_;
    Env env_;
    hub::DataHub* hub_{nullptr};
    int chunk_{5000};
    int worker_rows_{5000};
    bool include_demo_{false};
    // State (RUNTIME_MODEL.md §2, "Trade history"): the rows read, the watermark, and what is derived from them.
    QVector<orders::FillRow> rows_;
    qint64 watermark_{0};
    Normalised normalised_;
    Trades trades_;
    QVector<Account> accounts_;
    quint64 generation_{0};
    mutable QHash<QString, Results> cache_;
    // loaded_: every row has been read once since the start or the last refresh; built_: a result has been applied.
    int leases_{0};
    bool dirty_{false}, loaded_{false}, built_{false}, reading_{false}, read_scheduled_{false}, stale_{false};
    QSet<qint64> logged_;  // skipped and duplicate rows already logged
    // The master's answers by symbol, kept between rebuilds (cleared by refresh, set_env, the clock and a master update). A
    // worker fills it, so it is shared and locked.
    struct InstrumentCache;
    std::shared_ptr<InstrumentCache> instruments_;
    // One rebuild on a worker at a time: one asked for meanwhile starts when it lands (its result is then dropped).
    QFuture<Built> work_;
    bool worker_busy_{false};
    quint64 applied_generation_{0};
    QTimer clock_;
    Millis next_clock_{0};
    std::vector<hub::Subscription> position_subs_;
    QSet<QString> watched_brokers_;
    int reads_{0};
    qint64 last_rebuild_ms_{0}, longest_read_ms_{0};
};

}  // namespace swa::trades
