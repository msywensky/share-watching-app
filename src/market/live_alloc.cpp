// SPDX-License-Identifier: Apache-2.0
#include "market/live_alloc.hpp"

#include <QDateTime>
#include <QPointer>

#include <algorithm>
#include <cmath>

namespace swa::market {

// ================================================================ ResourceAllocator
int ResourceAllocator::capacity(const QString& pool) const {
    for (const auto& p : pools_)
        if (p.id == pool) return p.capacity;
    return 0;  // an undeclared pool has no room
}

ResourceAllocator::Result ResourceAllocator::allocate(const QVector<LiveDemand>& demands) {
    struct Item {
        LiveDemand d;
        QVector<ResourceCost> cost;
        bool pinned;
        bool holder;
        int order;
    };
    QVector<Item> items;
    items.reserve(demands.size());
    for (int k = 0; k < demands.size(); ++k) {
        const auto& d = demands[k];
        items.push_back({d, cost_ ? cost_(d) : QVector<ResourceCost>{}, d.pinned, granted_.contains(d.instrument.id), k});
    }
    // Pinned Chain rows: at most pinned_share_ of each pool they use; the rest compete unpinned.
    {
        QHash<QString, int> pinned_used;
        std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.order < b.order; });
        for (auto& it : items) {
            if (!it.pinned || it.d.priority != chain_priority_) continue;
            bool fits = true;
            for (const auto& c : it.cost) {
                const int cap = capacity(c.pool);
                if (cap >= 0 && pinned_used.value(c.pool) + c.units > int(std::floor(cap * pinned_share_))) fits = false;
            }
            if (!fits) {
                it.pinned = false;
                continue;
            }
            for (const auto& c : it.cost) pinned_used[c.pool] += c.units;
        }
    }
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.d.priority != b.d.priority) return a.d.priority < b.d.priority;
        if (a.pinned != b.pinned) return a.pinned;
        if (a.holder != b.holder) return a.holder;
        return a.order < b.order;
    });
    Result r;
    QHash<QString, int> used;
    QHash<InstrumentId, LiveDemand> granted;
    for (const auto& it : items) {
        bool fits = true;
        for (const auto& c : it.cost) {
            const int cap = capacity(c.pool);
            if (cap >= 0 && used.value(c.pool) + c.units > cap) fits = false;
        }
        if (!fits) {
            r.overflow.push_back(it.d);
            continue;
        }
        for (const auto& c : it.cost) used[c.pool] += c.units;
        r.granted.push_back(it.d);
        granted.insert(it.d.instrument.id, it.d);
    }
    // Subscription states.
    QHash<InstrumentId, SubState> state;
    for (const auto& d : r.granted) {
        const auto old = state_.find(d.instrument.id);
        state.insert(d.instrument.id, old != state_.end() && *old == SubState::Acknowledged && granted_.contains(d.instrument.id)
                                          ? SubState::Acknowledged
                                          : SubState::Desired);
    }
    for (const auto& d : r.overflow)
        if (granted_.contains(d.instrument.id) || state_.value(d.instrument.id, SubState::Desired) == SubState::Suspended)
            state.insert(d.instrument.id, SubState::Suspended);
    state_ = state;
    granted_ = granted;
    used_ = used;
    return r;
}

void ResourceAllocator::acknowledge(InstrumentId id) {
    auto it = state_.find(id);
    if (it != state_.end() && *it == SubState::Desired && granted_.contains(id)) *it = SubState::Acknowledged;
}

std::optional<SubState> ResourceAllocator::state(InstrumentId id) const {
    auto it = state_.find(id);
    if (it == state_.end()) return std::nullopt;
    return *it;
}

QVector<LiveDemand> ResourceAllocator::on_reconnect() {
    QVector<LiveDemand> out;
    for (auto it = granted_.begin(); it != granted_.end(); ++it) {
        state_[it.key()] = SubState::Desired;
        out.push_back(*it);
    }
    std::sort(out.begin(), out.end(), [](const LiveDemand& a, const LiveDemand& b) { return a.priority < b.priority; });
    return out;
}

void ResourceAllocator::clear() {
    state_.clear();
    granted_.clear();
    used_.clear();
}

// ================================================================ SnapshotRotator
SnapshotRotator::SnapshotRotator(QObject* parent, Clock clock) : QObject(parent), clock_(std::move(clock)) {
    connect(&timer_, &QTimer::timeout, this, &SnapshotRotator::tick);
}

void SnapshotRotator::set_provider(ILiveProvider* p) {
    provider_ = p;
    ++epoch_;  // results for the previous provider are dropped
    entries_.clear();
    refreshed_.clear();
    in_flight_ = 0;
}

void SnapshotRotator::set_overflow(const QVector<LiveDemand>& overflow) {
    QHash<InstrumentId, Entry> next;
    for (const auto& d : overflow) {
        if (d.priority == chain_priority_) continue;  // Chain demand is never rotated (owner decision)
        Entry e;
        if (auto it = entries_.find(d.instrument.id); it != entries_.end()) e = *it;
        e.demand = d;
        if (!e.last) e.last = refreshed_.value(d.instrument.id, 0);
        next.insert(d.instrument.id, e);
    }
    entries_ = next;
}

void SnapshotRotator::prime(const QVector<LiveDemand>& granted) {
    if (!provider_ || granted.isEmpty()) return;
    // Group by the channels still missing, then batch.
    QHash<std::uint8_t, QVector<LiveDemand>> by;
    for (const auto& d : granted) {
        const std::uint8_t m = missing_ ? missing_(d) : d.channels;
        if (m) by[m].push_back(d);
    }
    const int max = std::max(1, provider_->snapshot_batch_max());
    for (auto it = by.begin(); it != by.end(); ++it)
        for (int k = 0; k < it->size(); k += max) send(it->mid(k, max), it.key());
}

void SnapshotRotator::start(int tick_ms) { timer_.start(tick_ms); }
void SnapshotRotator::stop() { timer_.stop(); }

Millis SnapshotRotator::refreshed_at(InstrumentId id) const { return refreshed_.value(id, 0); }

void SnapshotRotator::tick() {
    if (!provider_ || entries_.isEmpty()) return;
    const Millis t = now();
    QVector<Entry*> due;
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        Entry& e = *it;
        if (e.pending || t < e.retry_at) continue;
        if (e.last && t - e.last < target_age(e.demand.priority)) continue;
        due.push_back(&e);
    }
    if (due.isEmpty()) return;
    // Oldest first (never refreshed first), then priority.
    std::stable_sort(due.begin(), due.end(), [](const Entry* a, const Entry* b) {
        if (a->last != b->last) return a->last < b->last;
        return a->demand.priority < b->demand.priority;
    });
    const int max = std::max(1, provider_->snapshot_batch_max());
    int batches = 0;
    QHash<std::uint8_t, QVector<LiveDemand>> open;
    for (Entry* e : due) {
        const std::uint8_t ch = e->demand.channels;
        auto& v = open[ch];
        if (v.isEmpty() && batches >= max_batches_) break;
        if (v.isEmpty()) ++batches;
        v.push_back(e->demand);
        e->pending = true;
        if (v.size() >= max) {
            send(v, ch);
            v.clear();
        }
    }
    for (auto it = open.begin(); it != open.end(); ++it)
        if (!it->isEmpty()) send(*it, it.key());
}

void SnapshotRotator::send(const QVector<LiveDemand>& batch, std::uint8_t channels) {
    QVector<Instrument> list;
    for (const auto& d : batch) list.push_back(d.instrument);
    ++in_flight_;
    ++requests_;
    const quint64 epoch = epoch_;
    QPointer<SnapshotRotator> self(this);
    const Millis deadline = now() + 10000;
    provider_->snapshot(list, channels, deadline, [self, epoch, batch](QVector<SnapshotResult> results) {
        if (!self || epoch != self->epoch_) return;
        --self->in_flight_;
        const Millis t = self->now();
        QHash<InstrumentId, SnapshotResult> by;
        for (const auto& r : results) by.insert(r.id, r);
        for (const auto& d : batch) {
            const auto id = d.instrument.id;
            const auto r = by.value(id);
            const bool ok = by.contains(id) && r.ok;
            if (ok) self->refreshed_[id] = r.completed_at ? r.completed_at : t;
            auto it = self->entries_.find(id);
            if (it == self->entries_.end()) continue;
            it->pending = false;
            if (ok) {
                it->last = self->refreshed_[id];
                it->failures = 0;
                it->retry_at = 0;
            } else {
                // Back off: 15 s, 30 s, 60 s ... up to 10 minutes.
                it->failures = std::min(it->failures + 1, 6);
                it->retry_at = t + std::min<Millis>(600000, 15000LL << (it->failures - 1));
            }
        }
    });
}

// ================================================================ FeedThread
FeedThread::FeedThread(const QString& name, int max_queue, QObject* parent) : QObject(parent), name_(name), max_queue_(max_queue) {
    thread_.setObjectName(name);
}

FeedThread::~FeedThread() { stop(); }

void FeedThread::start(std::function<void(QObject*)> setup, std::function<void()> teardown) {
    stop();
    ++generation_;
    teardown_ = std::move(teardown);
    thread_.start();
    context_ = new QObject();
    context_->moveToThread(&thread_);
    QMetaObject::invokeMethod(context_, [ctx = context_, setup = std::move(setup)] {
        if (setup) setup(ctx);
    }, Qt::QueuedConnection);
}

void FeedThread::stop() {
    if (!context_) return;
    ++generation_;
    QObject* ctx = context_;
    context_ = nullptr;
    auto teardown = std::move(teardown_);
    // Children (sockets, timers) are destroyed on the feed thread.
    QMetaObject::invokeMethod(ctx, [ctx, teardown] {
        if (teardown) teardown();
        delete ctx;
    }, Qt::BlockingQueuedConnection);
    thread_.quit();
    thread_.wait();
    queued_ = 0;
}

bool FeedThread::post(std::function<void()> fn) {
    if (!context_) return false;
    if (queued_.load() >= max_queue_) {
        ++dropped_;
        return false;
    }
    ++queued_;
    QMetaObject::invokeMethod(context_, [this, fn = std::move(fn)] {
        --queued_;
        fn();
    }, Qt::QueuedConnection);
    return true;
}

}  // namespace swa::market
