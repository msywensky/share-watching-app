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

namespace swa::alpaca {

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
    void assets(std::function<void(QVector<Asset>, market::FetchError)> done);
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
    QVector<market::ResourceCost> stream_cost(const market::LiveDemand&) const override { return {{"stock_symbols", 1}}; }
    int snapshot_batch_max() const override { return kSnapshotBatch; }
    void apply(const market::DemandDiff& diff) override;
    void snapshot(const QVector<Instrument>& batch, std::uint8_t missing_channels, Millis deadline,
                  std::function<void(QVector<market::SnapshotResult>)> done) override;
    QHash<InstrumentId, market::SubState> states() const override;
    void set_pools_listener(std::function<void()> fn) override { pools_listener_ = std::move(fn); }

    void start();  // connects; reconnects through ReconnectPolicy until stop()
    void stop();
    QString state() const;
    int capacity() const;
    bool refused() const;
    // Tests: reconnect delays and the refused retry.
    void set_reconnect_rules(market::ReconnectPolicy::Rules r) { reconnect_rules_ = r; }
    void set_ping_interval(int ms) { ping_ms_ = ms; }
    qint64 messages_sent() const { return sent_messages_; }

    // Channel names a demand subscribes (exposed for tests).
    static QStringList channel_names(std::uint8_t channels);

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
    quint64 generation_{0};
    QString state_{"off"}, message_;
    bool refused_{false};
    int learned_capacity_{-2};         // -2: not learned (use the plan's)
    std::function<void()> pools_listener_;
    base::ActivityAssertion activity_;  // GUI thread
};

}  // namespace swa::alpaca
