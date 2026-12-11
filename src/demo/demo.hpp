// SPDX-License-Identifier: Apache-2.0
// swa_demo: offline demo mode (design §18). Synthetic, deterministic US instruments and a synthetic
// live feed (trades and bid/ask). Demo data lives in its own market database and is always labelled synthetic (P5).
#pragma once

#include <QHash>
#include <QObject>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <map>
#include <optional>
#include <mutex>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "market/live_alloc.hpp"
#include "market/market.hpp"
#include "market/registry.hpp"

namespace swa::demo {

struct DemoSpec {
    QString code, exchange, name;
    InstrumentKind kind;
    QString currency;
    double start_price;
    double annual_vol;
    double drift;
    double base_volume;
};

class DemoMarket final : public QObject,
                         public market::IHistoryProvider,
                         public market::ISymbolProvider,
                         public market::ILiveProvider,
                         public market::IOptionChainProvider {
    Q_OBJECT
public:
    DemoMarket(hub::DataHub& hub, market::MarketCalendar& calendar, QObject* parent = nullptr);
    ~DemoMarket() override;
    static QVector<DemoSpec> specs();
    QVector<Instrument> instruments() const;

    // IHistoryProvider
    QString id() const override { return "demo"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval iv) const override;
    QString feed(const Instrument&) const override { return "demo"; }
    QString feed() const override { return "demo"; }
    void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
               std::function<void(market::FetchResult)> done) override;
    // ISymbolProvider
    void search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) override;
    void refresh_master(std::function<void(QVector<Instrument>)> done) override;
    // ILiveProvider: one pool, "lines" (capacity set_capacity, default 100). The feed runs on a
    // FeedThread: trades and bid/ask twice a second, the session summary every 5 s, and each
    // finished minute as a final bar.
    QVector<market::ResourcePool> pools() const override;
    QVector<market::ResourceCost> stream_cost(const market::LiveDemand& d) const override;
    int snapshot_batch_max() const override { return 50; }
    void apply(const market::DemandDiff& diff) override;
    void snapshot(const QVector<Instrument>& batch, std::uint8_t missing_channels, Millis deadline,
                  std::function<void(QVector<market::SnapshotResult>)> done) override;
    QHash<InstrumentId, market::SubState> states() const override;
    void set_capacity(int lines) { capacity_ = lines; }
    // IOptionChainProvider: synthetic chains for each demo underlying (Phase 3 item 6). Fridays for
    // 8 weeks plus the next three monthlies; strikes every 1, 2.5 or 5 by price, within 30% of the
    // previous close; DEMO2 also lists an adjusted class (DEMO21) to exercise the class selector.
    void expiries(const Instrument& underlying, quint64 generation, std::function<void(market::ChainSpec)> done) override;
    void contracts(const Instrument& underlying, const QDate& expiry, const QString& root, quint64 generation,
                   std::function<void(market::ChainContracts)> done) override;
    static QString option_root(const QString& underlying);  // the standard class root (OCC roots have at most 6 characters)
    // A contract's synthetic market at `now`: Black-Scholes on the underlying's price path, with a
    // volatility smile, bid/ask around the model price, and IV and greeks (origin LocalModel).
    hub::OptionTick option_tick(InstrumentId id, const QString& occ_code, Millis now, hub::FieldOrigin origin);
    void stop_feed();
    // The synthetic bid and ask now (the demo broker's fills): one tick around the price for stocks, the model's
    // bid/ask for options. Nothing for an unknown symbol.
    std::optional<std::pair<double, double>> bid_ask(const Instrument& in, Millis now);
    hub::DataHub& hub() { return hub_; }
    int streaming() const;

    // Deterministic generation (exposed for tests).
    QVector<BarRec> minute_bars(const QString& symbol, Millis from, Millis to, Millis now);
    QVector<BarRec> daily_bars(const QString& symbol, Millis from, Millis to, Millis now);
    double price_at(const QString& symbol, Millis t);

private:
    struct Day {
        std::int64_t day{0};    // local civil day
        double open{0};         // first (extended) minute open
        double close{0};        // last minute close
        Millis start{0};        // first minute (UTC)
        int minutes{0};
        Millis reg_start{0}, reg_end{0};
        std::uint64_t seed{0};
        BarRec daily;           // regular-session aggregate
    };
    struct Model {
        DemoSpec spec;
        std::vector<Day> days;
    };
    Model& model(const QString& symbol);
    void day_minutes(const Model& m, const Day& d, QVector<BarRec>& out) const;
    std::optional<BarRec> current_bar(const QString& sym, Millis now, int offset = 0);
    hub::SessionStats session_stats(InstrumentId id, const QString& sym, Millis now, double last);
    void publish_values(InstrumentId id, const QString& sym, Millis now, std::uint8_t channels, hub::FieldOrigin origin, quint64 gen);
    void tick();  // on the feed thread

    struct Live {
        QString symbol;
        std::uint8_t channels{0};
        bool option{false};
    };
    double live_price(const QString& sym, Millis now);
    double reference_price(const QString& sym, Millis now);  // the previous session's close
    QVector<double> strike_list(const QString& underlying, Millis now);
    QVector<QDate> expiry_list(Millis now) const;
    hub::DataHub& hub_;
    market::MarketCalendar& cal_;
    mutable std::recursive_mutex mu_;
    std::map<QString, Model> models_;
    market::FeedThread feed_{"demo-feed"};
    QHash<InstrumentId, Live> live_;  // guarded by mu_
    quint64 generation_{0};           // guarded by mu_
    int capacity_{100};
    int ticks_{0};                    // feed thread only
    Millis last_minute_{0};           // feed thread only
    QHash<QString, QVector<BarRec>> today_cache_;  // guarded by mu_
    QHash<QString, std::int64_t> today_day_;       // guarded by mu_
};

// The [perf] load generator (docs/ib-alpaca-trading-plan.md, "Streams first and performance"): from
// its own FeedThread it publishes `rate` messages per second, every 10 ms, over `symbols` stocks
// (trades and quotes) and a `chain_rows`-row option chain (option ticks). Each trade carries its
// publish time, so consumers can measure end-to-end latency.
class LoadGenerator : public QObject {
    Q_OBJECT
public:
    struct Config {
        int symbols{200};
        int chain_rows{80};
        int rate{5000};  // messages per second
        InstrumentId first_id{1};  // stocks first_id.., chain rows after them
    };
    LoadGenerator(hub::DataHub& hub, Config cfg, QObject* parent = nullptr);
    ~LoadGenerator() override;
    void start();
    void stop();
    qint64 trades() const { return trades_; }
    qint64 quotes() const { return quotes_; }
    qint64 option_ticks() const { return ticks_; }
    qint64 max_lateness_ms() const { return lateness_; }  // how late the 10 ms timer ran at worst

private:
    void tick();
    hub::DataHub& hub_;
    Config cfg_;
    market::FeedThread feed_{"perf-load"};
    std::atomic<qint64> trades_{0}, quotes_{0}, ticks_{0}, lateness_{0};
    qint64 next_due_{0};
    qint64 seq_{0};
    double carry_{0};
};

// The Demo registry entry: always configured, lowest default rank (used when nothing else is).
market::BrokerEntry registry_entry();

}  // namespace swa::demo
