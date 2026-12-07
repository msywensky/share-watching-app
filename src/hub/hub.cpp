// SPDX-License-Identifier: Apache-2.0
#include "hub/hub.hpp"

#include <QDateTime>
#include <QMetaObject>
#include <QTimer>

namespace swa::hub {

namespace {
QString entry_key(const QString& kind, const QString& key) { return kind + QChar(0x1f) + key; }
constexpr int kMaxQueued = 1024;
}  // namespace

Subscription& Subscription::operator=(Subscription&& o) noexcept {
    if (this != &o) {
        reset();
        hub_ = o.hub_;
        s_ = std::move(o.s_);
        o.hub_ = nullptr;
    }
    return *this;
}

void Subscription::reset() {
    if (s_ && hub_) hub_->remove(s_);
    if (s_) s_->alive = false;
    s_.reset();
    hub_ = nullptr;
}

DataHub::DataHub(QObject* parent) : QObject(parent) {}
DataHub::~DataHub() {
    std::lock_guard<std::mutex> lock(m_);
    for (auto& [k, e] : entries_)
        for (auto& s : e.subs) s->alive = false;
}

void DataHub::set_demand_listener(DemandListener l) {
    std::lock_guard<std::mutex> lock(m_);
    demand_ = std::move(l);
}

int DataHub::demand_priority(const QString& kind, const QString& key) const {
    std::lock_guard<std::mutex> lock(m_);
    auto it = entries_.find(entry_key(kind, key));
    if (it == entries_.end()) return NoDemand;
    int best = NoDemand;
    for (const auto& s : it->second.subs)
        if (s->priority != NoDemand && (best == NoDemand || s->priority < best)) best = s->priority;
    return best;
}

std::uint8_t DataHub::demand_channels(const QString& kind, const QString& key) const {
    std::lock_guard<std::mutex> lock(m_);
    auto it = entries_.find(entry_key(kind, key));
    std::uint8_t out = 0;
    if (it != entries_.end())
        for (const auto& s : it->second.subs)
            if (s->priority != NoDemand) out |= s->channels;
    return out;
}

bool DataHub::demand_pinned(const QString& kind, const QString& key) const {
    std::lock_guard<std::mutex> lock(m_);
    auto it = entries_.find(entry_key(kind, key));
    if (it != entries_.end())
        for (const auto& s : it->second.subs)
            if (s->priority != NoDemand && s->pinned) return true;
    return false;
}

void DataHub::clear_last_any(const QString& kind, const QString& key) {
    std::lock_guard<std::mutex> lock(m_);
    auto it = entries_.find(entry_key(kind, key));
    if (it != entries_.end()) it->second.last.reset();
}

QStringList DataHub::demand_users(const QString& kind, const QString& key) const {
    std::vector<QPointer<QObject>> contexts;
    {
        std::lock_guard<std::mutex> lock(m_);
        auto it = entries_.find(entry_key(kind, key));
        if (it == entries_.end()) return {};
        for (const auto& s : it->second.subs)
            if (s->priority != NoDemand) contexts.push_back(s->context);
    }
    QStringList out;
    for (const auto& c : contexts) {
        QString label = c ? c->property("swaLiveUser").toString() : QString();
        if (label.isEmpty()) label = c ? QString::fromLatin1(c->metaObject()->className()) : QString("background service");
        out << label;
    }
    return out;
}

void DataHub::add(const std::shared_ptr<detail::Sub>& s, bool replay_last) {
    std::any last;
    {
        std::lock_guard<std::mutex> lock(m_);
        auto& e = entries_[entry_key(s->kind, s->key)];
        e.subs.push_back(s);
        last = e.last;
    }
    if (replay_last && last.has_value()) deliver(s, last);
    if (s->priority != NoDemand) notify_demand(s->kind, s->key);
}

void DataHub::remove(const std::shared_ptr<detail::Sub>& s) {
    bool had_demand = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        auto it = entries_.find(entry_key(s->kind, s->key));
        if (it == entries_.end()) return;
        auto& subs = it->second.subs;
        for (auto i = subs.begin(); i != subs.end(); ++i)
            if (*i == s) {
                had_demand = s->priority != NoDemand;
                subs.erase(i);
                break;
            }
    }
    s->alive = false;
    if (had_demand) notify_demand(s->kind, s->key);
}

void DataHub::notify_demand(const QString& kind, const QString& key) {
    DemandListener l;
    {
        std::lock_guard<std::mutex> lock(m_);
        l = demand_;
    }
    if (l) l(kind, key, demand_priority(kind, key));
}

std::any DataHub::last_any(const QString& kind, const QString& key) const {
    std::lock_guard<std::mutex> lock(m_);
    auto it = entries_.find(entry_key(kind, key));
    return it == entries_.end() ? std::any() : it->second.last;
}

void DataHub::dispatch(const QString& kind, const QString& key, std::any payload) {
    std::vector<std::shared_ptr<detail::Sub>> subs;
    {
        std::lock_guard<std::mutex> lock(m_);
        auto& e = entries_[entry_key(kind, key)];
        e.last = payload;
        subs = e.subs;
    }
    for (const auto& s : subs) deliver(s, payload);
}

void DataHub::deliver(const std::shared_ptr<detail::Sub>& s, const std::any& payload) {
    if (!s->alive) return;
    if (s->direct) {
        s->fn(payload);
        return;
    }
    QObject* ctx = s->context.data();
    if (!ctx) return;
    if (s->throttle_ms < 0) {
        // Ordered: FIFO, never dropped; one drain runs at a time on the context's thread.
        bool schedule = false;
        {
            std::lock_guard<std::mutex> lock(s->m);
            s->ordered.push_back(payload);
            if (!s->scheduled) {
                s->scheduled = true;
                schedule = true;
            }
        }
        if (!schedule) return;
        QMetaObject::invokeMethod(
            ctx,
            [s] {
                for (;;) {
                    std::deque<std::any> batch;
                    {
                        std::lock_guard<std::mutex> lock(s->m);
                        if (s->ordered.empty()) {
                            s->scheduled = false;
                            return;
                        }
                        batch.swap(s->ordered);
                    }
                    for (const auto& p : batch)
                        if (s->alive) s->fn(p);
                }
            },
            Qt::QueuedConnection);
        return;
    }
    if (s->throttle_ms == 0) {
        // Bounded queue: beyond the limit, older payloads are dropped in favour of the newest.
        if (s->in_flight.load() >= kMaxQueued) {
            std::lock_guard<std::mutex> lock(s->m);
            s->pending = payload;
            return;
        }
        ++s->in_flight;
        QMetaObject::invokeMethod(
            ctx,
            [s, payload] {
                --s->in_flight;
                if (!s->alive) return;
                s->fn(payload);
                std::any extra;
                {
                    std::lock_guard<std::mutex> lock(s->m);
                    extra.swap(s->pending);
                }
                if (extra.has_value() && s->alive) s->fn(extra);
            },
            Qt::QueuedConnection);
        return;
    }
    bool schedule = false;
    int delay = 0;
    {
        std::lock_guard<std::mutex> lock(s->m);
        s->pending = payload;
        if (!s->scheduled) {
            s->scheduled = true;
            schedule = true;
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            delay = static_cast<int>(std::max<qint64>(0, s->last_delivery + s->throttle_ms - now));
        }
    }
    if (!schedule) return;
    QMetaObject::invokeMethod(
        ctx,
        [s, delay, ctx] {
            QTimer::singleShot(delay, ctx, [s] {
                std::any p;
                {
                    std::lock_guard<std::mutex> lock(s->m);
                    p.swap(s->pending);
                    s->scheduled = false;
                    s->last_delivery = QDateTime::currentMSecsSinceEpoch();
                }
                if (s->alive && p.has_value()) s->fn(p);
            });
        },
        Qt::QueuedConnection);
}

}  // namespace swa::hub
