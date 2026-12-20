// SPDX-License-Identifier: Apache-2.0
// swa_alpaca providers: AlpacaHistoryProvider (IHistoryProvider) and AlpacaLiveProvider
// (ILiveProvider), plus the REST helpers they share (snapshots, calendar, assets).
#pragma once

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>

#include "alpaca/alpaca.hpp"
#include "base/activity.hpp"
#include "market/live_alloc.hpp"
#include "market/msgpack.hpp"
#include "market/reconnect.hpp"

class QWebSocket;
class QJsonValue;

namespace swa::alpaca {

// JSON frames converted to the MessagePack value tree, so both stream decoders handle one shape.
market::msgpack::Value json_to_value(const QJsonValue& j);

// The REST side shared by the providers: one scheduler (one rate limit) per Alpaca account.
// Owner: GUI thread.
class AlpacaRest : public QObject {
    Q_OBJECT
public:
    AlpacaRest(Config cfg, std::unique_ptr<market::HttpTransport> transport, QObject* parent = nullptr);
    const Config& config() const { return cfg_; }
    market::RequestScheduler& scheduler() { return scheduler_; }
    Pager& pager() { return pager_; }
    // Multi-symbol stock snapshots, in batches of kSnapshotBatch. `done` once, on the GUI thread
    // (or a pool thread), with every symbol answered and the error of failed batches.
    void snapshots(const QStringList& symbols, int priority, std::function<void(QVector<Snapshot>, market::FetchError)> done);
    void calendar(const QDate& from, const QDate& to, std::function<void(QVector<store::CalendarDay>)> done);
    // Option snapshots (/v1beta1/options/snapshots) in batches of kOptionSnapshotBatch, paged.
    void option_snapshots(const QStringList& symbols, int priority, std::function<void(QVector<OptionSnapshot>, market::FetchError)> done);
    void assets(std::function<void(QVector<Asset>, market::FetchError)> done);
    // One asset (/v2/assets/{symbol}) and one option contract (/v2/options/contracts/{symbol}), for order entry (plan A2).
    // A 404 is FetchError::UnknownSymbol with no record; any other failure carries the reason in its FetchError.
    void asset(const QString& symbol, std::function<void(std::optional<Asset>, market::FetchError)> done);
    void option_contract(const QString& symbol, std::function<void(std::optional<OptionContractInfo>, market::FetchError)> done);
    // Entitlement learned from REST 403 / stream 409: the feed is then shown as not entitled.
    void set_not_entitled(const QString& feed, const QString& message);
    bool not_entitled(const QString& feed) const { return not_entitled_.contains(feed); }

Q_SIGNALS:
    void entitlement_changed(QString feed, QString message);

private:
    Config cfg_;
    market::RequestScheduler scheduler_;
    Pager pager_;
    QSet<QString> not_entitled_;
};

// ---------------------------------------------------------------- history
// Stock bars (split-adjusted, extended hours) from /v2/stocks/bars, paged. Requests for several
// symbols with the same resolution and range made within kBatchWindowMs (e.g. restoring a layout)
// share one multi-symbol request. Thread-safe: fetch() may be called from any thread.
class AlpacaHistoryProvider final : public QObject, public market::IHistoryProvider {
    Q_OBJECT
public:
    static constexpr int kBatchWindowMs = 30;
    AlpacaHistoryProvider(AlpacaRest& rest, market::MarketCalendar& cal, QObject* parent = nullptr);
    QString id() const override { return kId; }
    bool available() const override { return rest_.config().has_keys(); }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval iv) const override;
    QString feed(const Instrument&) const override { return rest_.config().effective_feed(); }
    void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
               std::function<void(market::FetchResult)> done) override;
    void split_factor(const Instrument& in, const QDate& from, const QDate& to,
                      std::function<void(std::optional<double>)> done) override;
    int requests_sent() const { return requests_; }

private:
    struct Waiter {
        QString symbol;
        std::function<void(market::FetchResult)> done;
    };
    struct Batch {
        SourceInterval iv;
        Millis from, to;
        int priority;
        QVector<Waiter> waiters;
    };
    void flush();
    void send(Batch b);
    AlpacaRest& rest_;
    market::MarketCalendar& cal_;
    std::mutex m_;
    QHash<QString, Batch> pending_;  // by iv|from|to|priority
    QTimer flush_timer_;
    std::atomic<int> requests_{0};
};

// ---------------------------------------------------------------- option chains
// Expiries, strikes and roots from /v2/options/contracts (active, by underlying, expiring from today
// up to kHorizonDays ahead, paged at the maximum page size), and one expiry's contracts of one root.
// Asset ids and tradable flags go to broker_contract. Returns data only: OptionChainService stores
// the contracts. Thread-safe.
class AlpacaOptionChainProvider final : public market::IOptionChainProvider {
public:
    static constexpr int kHorizonDays = 3 * 366;
    AlpacaOptionChainProvider(AlpacaRest& rest, market::MarketCalendar& cal, store::UserStore* user)
        : rest_(rest), cal_(cal), user_(user) {}
    QString id() const override { return kId; }
    QString feed() const override { return rest_.config().option_feed(); }
    void expiries(const Instrument& underlying, quint64 generation, std::function<void(market::ChainSpec)> done) override;
    void contracts(const Instrument& underlying, const QDate& expiry, const QString& root, quint64 generation,
                   std::function<void(market::ChainContracts)> done) override;

private:
    AlpacaRest& rest_;
    market::MarketCalendar& cal_;
    store::UserStore* user_;
};

// Local IV and greeks from a mid price (market::bs, no dividends): the IV that reproduces the mid,
// then the greeks at that IV. nullopt when the inputs are unusable or the mid is outside the
// no-arbitrage bounds.
struct LocalGreeks {
    double iv{kNaN}, delta{kNaN}, gamma{kNaN}, theta{kNaN}, vega{kNaN}, model{kNaN};
};
std::optional<LocalGreeks> local_greeks(double spot, double strike, double years, double rate, bool call, double mid);

// The option stream (wss://stream.data.alpaca.markets/v1beta1/{opra|indicative}, MessagePack only;
// JSON is refused with 412) on its own FeedThread. A separate endpoint, so it doesn't count against
// the stock stream's connection. Explicit symbols only (`*` is refused for quotes, 413). Quotes ->
// bid/ask; trades -> last and the day's volume (on top of the snapshot's daily volume). IV and greeks
// are computed locally from the streamed mid and the underlying's price, at most twice a second per
// contract, on the feed thread, and published with origin LocalModel. Pool "option_quotes": 1,000
// on Algo Trader Plus, 200 on Basic; a 405 (symbol limit) lowers it to what was acknowledged.
// Owner: GUI thread for apply()/snapshot()/cross_check(); stream state lives on the feed thread.
class AlpacaOptionStream final : public QObject {
    Q_OBJECT
public:
    static constexpr int kGreeksMinMs = 500;            // at most 2 recomputes per second per contract
    static constexpr int kCrossCheckMs = 60000;         // Alpaca's own greeks: diagnostics only
    static constexpr double kCrossCheckDelta = 0.05;    // differences beyond these are logged
    static constexpr double kCrossCheckIv = 0.05;
    using UnderlyingPrice = std::function<double(const QString& symbol)>;
    AlpacaOptionStream(AlpacaRest& rest, hub::DataHub& hub, market::MarketCalendar& cal, UnderlyingPrice und_price,
                       QObject* parent = nullptr);
    ~AlpacaOptionStream() override;
    void apply(const QVector<market::LiveDemand>& added_or_changed, const QVector<InstrumentId>& removed, quint64 generation);
    void snapshot(const QVector<Instrument>& batch, std::function<void(QVector<market::SnapshotResult>)> done);
    QHash<InstrumentId, market::SubState> states() const;
    bool owns(InstrumentId id) const;
    int capacity() const;  // 0 while refused
    QString state() const;
    void set_running(bool on);  // connects on the first subscription while running
    void set_pools_listener(std::function<void()> fn);
    void set_reconnect_rules(market::ReconnectPolicy::Rules r) { reconnect_rules_ = r; }
    void set_ping_interval(int ms) { ping_ms_ = ms; }
    // Greeks cross-check: a diagnostics request every kCrossCheckMs for the streamed (visible) rows,
    // skipped while the REST scheduler has other work queued (the interactive reserve comes first).
    // Public for tests.
    void cross_check();
    int cross_checks() const { return cross_checks_; }
    int cross_checks_skipped() const { return cross_checks_skipped_; }
    int cross_check_differences() const { return cross_check_diffs_; }
    qint64 greeks_recomputes() const { return recomputes_; }
    qint64 messages_sent() const { return sent_messages_; }
    bool connected() const;
    static QStringList channel_names(std::uint8_t channels);  // "quotes", "trades"

private:
    struct Sub {
        InstrumentId id{0};
        QString symbol, underlying;
        QDate expiry;
        double strike{kNaN};
        bool call{true};
        bool standard{true};
        std::uint8_t channels{0};
        market::SubState state{market::SubState::Desired};
        hub::OptionTick fields;  // every streamed field so far: each update publishes them all
    };
    void start_feed();
    void connect_socket();
    void on_binary(const QByteArray& frame);
    void handle(const market::msgpack::Value& msg);
    void handle_error(int code, const QString& msg);
    void send_subscription(bool subscribe, const QHash<QString, QStringList>& by_channel);
    void resubscribe_all();
    void schedule_reconnect();
    void set_state(const QString& state, const QString& message = {});
    void pools_changed();
    // Fills IV and greeks from the mid when due (feed thread, or the GUI thread for snapshots).
    bool add_greeks(hub::OptionTick& t, const Sub& s, double mid, Millis now, bool force);

    AlpacaRest& rest_;
    hub::DataHub& hub_;
    market::MarketCalendar& cal_;
    UnderlyingPrice und_price_;
    market::FeedThread feed_{"alpaca-options"};
    QWebSocket* ws_{nullptr};
    QTimer* reconnect_timer_{nullptr};
    QTimer* ping_timer_{nullptr};
    qint64 last_pong_{0};
    market::ReconnectPolicy::Rules reconnect_rules_{1000, 60000, 2.0, 500, 60000};
    std::unique_ptr<market::ReconnectPolicy> reconnect_;
    int ping_ms_{20000};
    bool authenticated_{false};
    std::atomic<bool> running_{false};
    std::atomic<qint64> sent_messages_{0}, recomputes_{0};
    QTimer cross_timer_;  // GUI thread
    int cross_checks_{0}, cross_checks_skipped_{0}, cross_check_diffs_{0};

    mutable std::mutex m_;  // guards everything below
    QHash<InstrumentId, Sub> subs_;
    QHash<QString, InstrumentId> by_symbol_;
    QHash<QString, double> volume_;     // the day's volume: snapshot baseline plus streamed trades
    QHash<QString, Millis> greeks_at_;  // last local recompute per contract
    QHash<QString, LocalGreeks> local_; // last local values (for the cross-check)
    quint64 generation_{0};
    QString state_{"off"}, message_;
    bool refused_{false};
    int learned_capacity_{-2};
    std::function<void()> pools_listener_;
};

// ---------------------------------------------------------------- live
// The stock stream (wss://stream.data.alpaca.markets/v2/{feed}, MessagePack) on a FeedThread.
// Channels per demand: Trades -> trades (corrections and cancels come with it), Quotes -> quotes,
// SessionBar -> dailyBars (previous close from one snapshot call when symbols are first
// subscribed), FinalBars -> bars + updatedBars. apply() sends incremental subscribe/unsubscribe
// messages for what changed. One pool, "stock_symbols" (30 on Basic, unlimited on Algo Trader
// Plus; 0 while the connection is refused elsewhere, so SnapshotRotator keeps the watchlist fresh).
// Owner: GUI thread for apply()/snapshot(); stream state lives on the feed thread.
class AlpacaLiveProvider final : public QObject, public market::ILiveProvider {
    Q_OBJECT
public:
    AlpacaLiveProvider(AlpacaRest& rest, hub::DataHub& hub, market::MarketCalendar& cal, QObject* parent = nullptr);
    ~AlpacaLiveProvider() override;
    QString id() const override { return kId; }
    QVector<market::ResourcePool> pools() const override;
    // Stocks cost one "stock_symbols" unit; options one "option_quotes" unit on the option stream.
    QVector<market::ResourceCost> stream_cost(const market::LiveDemand& d) const override {
        return {{d.instrument.is_option() ? "option_quotes" : "stock_symbols", 1}};
    }
    int snapshot_batch_max() const override { return kSnapshotBatch; }
    void apply(const market::DemandDiff& diff) override;
    void snapshot(const QVector<Instrument>& batch, std::uint8_t missing_channels, Millis deadline,
                  std::function<void(QVector<market::SnapshotResult>)> done) override;
    QHash<InstrumentId, market::SubState> states() const override;
    void set_pools_listener(std::function<void()> fn) override { pools_listener_ = std::move(fn); }

    void start();  // connects; reconnects through ReconnectPolicy until stop()
    void stop();
    // The accounts BrokerStatusTopic lists, with their paper flags. The trading account sets them (OrderService reads them).
    void set_accounts(QVector<hub::BrokerAccountStatus> accounts);
    QString state() const;
    int capacity() const;
    bool refused() const;
    // Tests: reconnect delays and the refused retry.
    void set_reconnect_rules(market::ReconnectPolicy::Rules r) { reconnect_rules_ = r; }
    void set_ping_interval(int ms) { ping_ms_ = ms; }
    qint64 messages_sent() const { return sent_messages_; }

    // Channel names a demand subscribes (exposed for tests).
    static QStringList channel_names(std::uint8_t channels);
    AlpacaOptionStream& options() { return *options_; }

private:
    struct Sub {
        InstrumentId id{0};
        QString symbol;
        std::uint8_t channels{0};
        market::SubState state{market::SubState::Desired};
    };
    // Feed thread.
    void connect_socket();
    void on_binary(const QByteArray& frame);
    void on_text(const QString& text);
    void handle(const market::msgpack::Value& msg);
    void handle_error(int code, const QString& msg);
    void send_auth();
    void send_subscription(bool subscribe, const QHash<QString, QStringList>& by_channel);
    void resubscribe_all();
    void schedule_reconnect();
    void set_state(const QString& state, const QString& message = {});
    void publish_feed(const QString& state, const QString& message);
    void publish_status();
    InstrumentId id_of(const QString& symbol) const;
    void fetch_previous_close(const QStringList& symbols);
    void pools_changed();

    AlpacaRest& rest_;
    hub::DataHub& hub_;
    market::MarketCalendar& cal_;
    market::FeedThread feed_{"alpaca-stream"};
    QWebSocket* ws_{nullptr};          // feed thread
    QTimer* reconnect_timer_{nullptr}; // feed thread
    QTimer* ping_timer_{nullptr};      // feed thread
    qint64 last_pong_{0};              // feed thread
    market::ReconnectPolicy::Rules reconnect_rules_{1000, 60000, 2.0, 500, 60000};
    std::unique_ptr<market::ReconnectPolicy> reconnect_;  // feed thread
    int ping_ms_{20000};
    bool authenticated_{false};        // feed thread
    std::atomic<bool> running_{false};
    std::atomic<qint64> sent_messages_{0};

    mutable std::mutex m_;             // guards everything below
    QHash<InstrumentId, Sub> subs_;
    QHash<QString, InstrumentId> by_symbol_;
    QHash<QString, double> prev_close_;
    QHash<QString, double> last_price_;  // the last price that counts (SIP rules), per symbol
    QHash<QString, Millis> session_last_time_;  // time of the latest streamed trade that set the session close, per symbol
    quint64 generation_{0};
    QString state_{"off"}, message_;
    QVector<hub::BrokerAccountStatus> accounts_;  // guarded by m_
    bool refused_{false};
    int learned_capacity_{-2};         // -2: not learned (use the plan's)
    std::function<void()> pools_listener_;
    base::ActivityAssertion activity_;  // GUI thread
    std::unique_ptr<AlpacaOptionStream> options_;
};

}  // namespace swa::alpaca
