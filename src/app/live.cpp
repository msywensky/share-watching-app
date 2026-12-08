// SPDX-License-Identifier: Apache-2.0
#include "app/live.hpp"

#include <QDebug>
#include <QMetaObject>
#include <QPointer>

#include <algorithm>

namespace swa::app {

LiveCoordinator::LiveCoordinator(hub::DataHub& hub, market::InstrumentMaster& master, history::LiveBarBuilder& builder,
                                 market::ILiveProvider* provider, QObject* parent)
    : QObject(parent), hub_(hub), master_(master), builder_(builder), provider_(nullptr), rotator_(this) {
    batch_.setSingleShot(true);
    batch_.setInterval(kBatchMs);
    connect(&batch_, &QTimer::timeout, this, &LiveCoordinator::apply);
    allocator_.set_chain_priority(hub::ChainDemand);
    rotator_.set_chain_priority(hub::ChainDemand);
    hub_.set_demand_listener([this](const QString& kind, const QString& key, int prio) {
        QPointer<LiveCoordinator> self(this);
        QMetaObject::invokeMethod(this, [self, kind, key, prio] {
            if (!self) return;
            const QString k = kind + "|" + key;
            if (prio == hub::NoDemand) self->demand_.remove(k);
            else self->demand_[k] = {prio, self->hub_.demand_channels(kind, key), self->hub_.demand_pinned(kind, key)};
            if (!self->batch_.isActive()) self->batch_.start();  // batch: the first change starts the 150 ms window
        });
    });
    muted_sub_ = hub_.subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
        muted_ = names;
        if (!batch_.isActive()) batch_.start();
    });
    set_provider(provider);
    rotator_.start();
}

LiveCoordinator::~LiveCoordinator() {
    hub_.set_demand_listener(nullptr);
    if (provider_) provider_->set_pools_listener(nullptr);
}

void LiveCoordinator::set_quotes(history::QuoteService* q) {
    quotes_ = q;
    rotator_.set_missing([this](const market::LiveDemand& d) -> std::uint8_t {
        return quotes_ ? quotes_->missing_channels(d.instrument.id, d.channels) : d.channels;
    });
}

void LiveCoordinator::set_provider(market::ILiveProvider* p) {
    if (provider_) provider_->set_pools_listener(nullptr);
    if (provider_ && !granted_.isEmpty()) {
        market::DemandDiff off;
        off.generation = generation_;
        for (auto it = granted_.begin(); it != granted_.end(); ++it) off.removed.push_back(it.key());
        provider_->apply(off);
    }
    provider_ = p;
    ++generation_;
    hub_.publish(hub::LiveGenerationTopic{}, quint64(generation_));
    granted_.clear();
    chain_primed_.clear();
    allocator_.clear();
    rotator_.set_provider(p);
    if (p) {
        allocator_.set_pools(p->pools());
        allocator_.set_cost([p](const market::LiveDemand& d) { return p->stream_cost(d); });
        // Pools change at run time (a refused stream has capacity 0; a symbol-limit refusal lowers
        // it): re-allocate, so the overflow goes to SnapshotRotator.
        QPointer<LiveCoordinator> self(this);
        p->set_pools_listener([self, p] {
            QMetaObject::invokeMethod(self.data(), [self, p] {
                if (!self || self->provider_ != p) return;
                self->allocator_.set_pools(p->pools());
                self->apply();
            }, Qt::QueuedConnection);
        });
    }
    if (!demand_.isEmpty()) apply();
}

void LiveCoordinator::on_reconnect() {
    if (!provider_) return;
    ++generation_;
    hub_.publish(hub::LiveGenerationTopic{}, quint64(generation_));
    market::DemandDiff diff;
    diff.generation = generation_;
    diff.added = allocator_.on_reconnect();
    send(diff);
}

void LiveCoordinator::send(const market::DemandDiff& diff) {
    if (!provider_ || diff.empty()) return;
    provider_->apply(diff);
    ++diffs_sent_;
    for (const auto& d : diff.added) allocator_.acknowledge(d.instrument.id);  // the demo and REST providers confirm at once
}

void LiveCoordinator::apply() {
    batch_.stop();
    // One demand per instrument: best priority, all channels, pinned if any demand is.
    QHash<InstrumentId, Want> per;
    QHash<QString, QStringList> users;  // LiveSymbol name -> who wants it
    QHash<QString, InstrumentId> ids;
    for (auto it = demand_.begin(); it != demand_.end(); ++it) {
        const QString kind = it.key().section('|', 0, 0), key = it.key().section('|', 1);
        const InstrumentId id = key.toLongLong();
        if (id <= 0) continue;
        auto& w = per[id];
        w.priority = w.priority == hub::NoDemand ? it->priority : std::min(w.priority, it->priority);
        w.channels |= it->channels;
        w.pinned = w.pinned || it->pinned;
        if (auto in = master_.by_id(id)) {
            users[in->symbol()] << hub_.demand_users(kind, key);
            ids[in->symbol()] = id;
        }
    }
    QVector<market::LiveDemand> demands;
    for (auto it = per.begin(); it != per.end(); ++it) {
        auto in = master_.by_id(it.key());
        if (!in || muted_.contains(in->symbol())) continue;  // switched off in Live symbols: no live data at all
        market::LiveDemand d;
        d.instrument = *in;
        d.priority = it->priority;
        d.channels = it->channels ? it->channels : hub::default_channels(it->priority);
        d.pinned = it->pinned;
        demands.push_back(d);
    }
    std::sort(demands.begin(), demands.end(), [](const market::LiveDemand& a, const market::LiveDemand& b) {
        return a.instrument.id < b.instrument.id;  // stable input order: ties go by id
    });
    const auto result = allocator_.allocate(demands);
    // Diff against what the provider was last told.
    market::DemandDiff diff;
    diff.generation = generation_;
    QHash<InstrumentId, market::LiveDemand> next;
    for (const auto& d : result.granted) {
        next.insert(d.instrument.id, d);
        auto old = granted_.find(d.instrument.id);
        if (old == granted_.end()) diff.added.push_back(d);
        else if (!(*old == d)) diff.changed.push_back(d);
    }
    for (auto it = granted_.begin(); it != granted_.end(); ++it)
        if (!next.contains(it.key())) diff.removed.push_back(it.key());
    granted_ = next;
    if (!diff.empty()) send(diff);
    rotator_.prime(diff.added);
    // Chain rows beyond the stream capacity are never rotated (owner decision), but each new one is
    // primed once with the fields it still misses.
    QVector<market::LiveDemand> chain_prime;
    QSet<InstrumentId> chain_overflow;
    for (const auto& d : result.overflow)
        if (d.priority == hub::ChainDemand) {
            chain_overflow.insert(d.instrument.id);
            if (!chain_primed_.contains(d.instrument.id)) chain_prime.push_back(d);
        }
    chain_primed_ = chain_overflow;
    rotator_.prime(chain_prime);
    rotator_.set_overflow(result.overflow);
    // Bars from trades for everything that streams.
    QSet<InstrumentId> now;
    for (const auto& d : result.granted) now.insert(d.instrument.id);
    for (auto id : now)
        if (!tracked_.contains(id)) builder_.track(id);
    for (auto id : tracked_)
        if (!now.contains(id)) builder_.untrack(id);
    tracked_ = now;
    // The Live symbols panel: everything wanted live, plus switched-off symbols nothing wants now.
    QHash<InstrumentId, int> overflow_prio;
    for (const auto& d : result.overflow) overflow_prio.insert(d.instrument.id, d.priority);
    QVector<hub::LiveSymbol> rows;
    for (auto it = users.begin(); it != users.end(); ++it) {
        QStringList u = it.value();
        u.removeDuplicates();
        u.sort(Qt::CaseInsensitive);
        const auto id = ids.value(it.key());
        hub::LiveSymbol row;
        row.name = it.key();
        row.instrument = id;
        row.users = u;
        row.muted = muted_.contains(it.key());
        row.priority = per.value(id).priority;
        if (row.muted) row.state = "off";
        else if (now.contains(id)) row.state = "streaming";
        else if (overflow_prio.value(id, -1) == hub::ChainDemand) row.state = "not streaming";
        else row.state = "snapshot";
        rows.push_back(row);
    }
    for (const QString& m : muted_)
        if (!users.contains(m)) {
            InstrumentId id = 0;
            if (auto r = master_.resolve(m)) id = r->id;
            hub::LiveSymbol row;
            row.name = m;
            row.instrument = id;
            row.muted = true;
            row.state = "off";
            rows.push_back(row);
        }
    std::sort(rows.begin(), rows.end(), [](const hub::LiveSymbol& a, const hub::LiveSymbol& b) { return a.name < b.name; });
    hub_.publish(hub::LiveSymbolsTopic{}, rows);
}

}  // namespace swa::app
