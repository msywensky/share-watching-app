// SPDX-License-Identifier: Apache-2.0
// swa_market: shared live-data components (docs/ib-alpaca-trading-plan.md, "Shared components"):
// ResourceAllocator (grants demands within a provider's pools), SnapshotRotator (refreshes the
// overflow and primes new subscriptions through ILiveProvider::snapshot) and FeedThread (owns a
// streaming connection on its own thread).
#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <functional>
#include <optional>

#include "market/providers.hpp"

namespace swa::market {

// ---------------------------------------------------------------- ResourceAllocator
// Owner: GUI thread. Grants demands against the provider's pools using its per-channel stream cost,
// so a shared pool (IB lines for stocks and options) is never allocated twice and small pools stay
// separate. Order: priority (lower first); within a band pinned first, then current holders
// (hysteresis: a holder keeps its grant unless a strictly higher-priority demand needs it), then the
// order the demands were given in. Pinned Chain rows may use at most `pinned_chain_share` of a pool;
// beyond that they compete as unpinned.
class ResourceAllocator {
public:
    using CostFn = std::function<QVector<ResourceCost>(const LiveDemand&)>;
    struct Result {
        QVector<LiveDemand> granted, overflow;
    };
    void set_pools(const QVector<ResourcePool>& pools) { pools_ = pools; }
    void set_cost(CostFn fn) { cost_ = std::move(fn); }
    void set_pinned_chain_share(double share) { pinned_share_ = share; }
    int chain_priority() const { return chain_priority_; }
    void set_chain_priority(int p) { chain_priority_ = p; }

    Result allocate(const QVector<LiveDemand>& demands);
    // Subscription state: Desired once granted, Acknowledged when the provider confirms,
    // Suspended when a granted subscription lost its grant (overflow) and isn't streaming.
    void acknowledge(InstrumentId id);
    std::optional<SubState> state(InstrumentId id) const;
    // After a reconnect: acknowledged subscriptions go back to Desired; returns the granted demands
    // to re-request (only those, never the full demand set).
    QVector<LiveDemand> on_reconnect();
    int used(const QString& pool) const { return used_.value(pool, 0); }
    int capacity(const QString& pool) const;
    void clear();

private:
    QVector<ResourcePool> pools_;
    CostFn cost_;
    double pinned_share_{0.5};
    int chain_priority_{2};
    QHash<InstrumentId, SubState> state_;
    QHash<InstrumentId, LiveDemand> granted_;
    QHash<QString, int> used_;
};

// ---------------------------------------------------------------- SnapshotRotator
// Owner: GUI thread. Refreshes demands that didn't get a stream through ILiveProvider::snapshot():
// fair, oldest first, in batches of snapshot_batch_max(), with a target age per priority (default
// 15 s; a goal, not a promise) and at most `max_batches_per_tick` requests per tick (the snapshot
// budget). Chain demand is never rotated. New subscriptions are primed once with the fields they
// still miss. Failures back off per symbol.
class SnapshotRotator : public QObject {
    Q_OBJECT
public:
    using Clock = std::function<Millis()>;
    explicit SnapshotRotator(QObject* parent = nullptr, Clock clock = nullptr);
    void set_provider(ILiveProvider* p);
    void set_overflow(const QVector<LiveDemand>& overflow);
    // The channels a demand still lacks (default: all of its channels).
    void set_missing(std::function<std::uint8_t(const LiveDemand&)> fn) { missing_ = std::move(fn); }
    void prime(const QVector<LiveDemand>& granted);
    void set_target_age(int priority, int ms) { target_age_[priority] = ms; }
    int target_age(int priority) const { return target_age_.value(priority, default_age_ms_); }
    void set_max_batches_per_tick(int n) { max_batches_ = n; }
    void set_chain_priority(int p) { chain_priority_ = p; }
    void start(int tick_ms = 1000);
    void stop();
    void tick();  // public for tests
    // When the instrument was last refreshed by a snapshot (0 = never).
    Millis refreshed_at(InstrumentId id) const;
    int in_flight() const { return in_flight_; }
    qint64 requests() const { return requests_; }

private:
    struct Entry {
        LiveDemand demand;
        Millis last{0}, retry_at{0};
        int failures{0};
        bool pending{false};
    };
    void send(const QVector<LiveDemand>& batch, std::uint8_t channels);
    Millis now() const { return clock_ ? clock_() : QDateTime::currentMSecsSinceEpoch(); }
    ILiveProvider* provider_{nullptr};
    Clock clock_;
    QTimer timer_;
    QHash<InstrumentId, Entry> entries_;
    QHash<InstrumentId, Millis> refreshed_;
    QHash<int, int> target_age_;
    std::function<std::uint8_t(const LiveDemand&)> missing_;
    int default_age_ms_{15000};
    int max_batches_{4};
    int chain_priority_{2};
    int in_flight_{0};
    qint64 requests_{0};
    quint64 epoch_{0};
};

// ---------------------------------------------------------------- FeedThread
// Owns a streaming connection (WebSocket or TCP), its timers and its decoder on its own thread.
// `start` runs `setup` on the thread with a context object; everything created there must be
// parented to that context (or destroyed in `teardown`), so it lives and dies on the feed thread.
// `post` queues work onto the thread with a bounded queue. Each start bumps the generation, so late
// work from an earlier run can be told apart and dropped.
class FeedThread : public QObject {
    Q_OBJECT
public:
    explicit FeedThread(const QString& name, int max_queue = 10000, QObject* parent = nullptr);
    ~FeedThread() override;
    void start(std::function<void(QObject* context)> setup, std::function<void()> teardown = nullptr);
    void stop();
    bool running() const { return context_ != nullptr; }
    // Queues `fn` onto the feed thread; false (and counted as dropped) when the queue is full.
    bool post(std::function<void()> fn);
    quint64 generation() const { return generation_; }
    QThread* thread_handle() { return &thread_; }
    int queued() const { return queued_; }
    qint64 dropped() const { return dropped_; }

private:
    QString name_;
    int max_queue_;
    QThread thread_;
    QObject* context_{nullptr};
    std::function<void()> teardown_;
    std::atomic<quint64> generation_{0};
    std::atomic<int> queued_{0};
    std::atomic<qint64> dropped_{0};
};

}  // namespace swa::market
