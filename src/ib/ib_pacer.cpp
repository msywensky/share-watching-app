// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_pacer.hpp"

#include <QDateTime>

#include <algorithm>

namespace swa::ib {

IbPacer::IbPacer() : IbPacer(Limits{}) {}

IbPacer::IbPacer(Limits limits, std::function<qint64()> clock) : limits_(limits), clock_(std::move(clock)) {}

IbPacer::Limits IbPacer::limits() const {
    std::lock_guard l(m_);
    return limits_;
}

void IbPacer::set_limits(const Limits& limits) {
    std::lock_guard l(m_);
    limits_ = limits;
}

market::SchedulerRules IbPacer::scheduler_rules() {
    market::SchedulerRules r;
    r.rate_per_minute = 45 * 60;
    r.burst = 45;
    r.max_in_flight = 40;
    r.max_retries = 0;        // the socket does not time out the way HTTP does; a lost connection fails the request
    r.default_pause_s = 60;   // a pacing refusal pauses for a minute
    r.max_pause_s = 120;
    r.interactive_reserve = 0.2;
    return r;
}

qint64 IbPacer::now() const {
    return clock_ ? clock_() : QDateTime::currentMSecsSinceEpoch();
}

void IbPacer::prune(qint64 t) {
    while (!rolling_.empty() && t - rolling_.front() >= limits_.rolling_ms) rolling_.pop_front();
    for (auto it = per_contract_.begin(); it != per_contract_.end();) {
        auto& q = it.value();
        while (!q.empty() && t - q.front() >= limits_.contract_window_ms) q.pop_front();
        it = q.empty() ? per_contract_.erase(it) : std::next(it);
    }
    for (auto it = identical_.begin(); it != identical_.end();)
        it = t - it.value() >= limits_.identical_ms ? identical_.erase(it) : std::next(it);
}

int IbPacer::admission(const market::RequestScheduler::Request& r) {
    if (r.kind != QLatin1String(kPacedHistorical)) return 0;
    std::lock_guard l(m_);
    const qint64 t = now();
    prune(t);
    qint64 wait = 0;
    if (!r.dedupe.isEmpty()) {
        const auto it = identical_.constFind(r.dedupe);
        if (it != identical_.constEnd()) wait = std::max(wait, it.value() + limits_.identical_ms - t);
    }
    if (!r.group.isEmpty()) {
        const auto it = per_contract_.constFind(r.group);
        if (it != per_contract_.constEnd() && int(it->size()) >= limits_.contract_max)
            wait = std::max(wait, (*it)[it->size() - limits_.contract_max] + limits_.contract_window_ms - t);
    }
    const int most = r.priority >= market::PanelRefresh ? std::clamp(limits_.background_max, 1, limits_.rolling_max) : limits_.rolling_max;
    if (int(rolling_.size()) >= most) wait = std::max(wait, rolling_[rolling_.size() - most] + limits_.rolling_ms - t);
    return wait > 0 ? int(std::min<qint64>(wait, 24 * 3600 * 1000)) : 0;
}

void IbPacer::on_sent(const market::RequestScheduler::Request& r) {
    if (r.kind != QLatin1String(kPacedHistorical)) return;
    std::lock_guard l(m_);
    const qint64 t = now();
    prune(t);
    if (!r.dedupe.isEmpty()) identical_[r.dedupe] = t;
    if (!r.group.isEmpty()) per_contract_[r.group].push_back(t);
    rolling_.push_back(t);
}

void IbPacer::attach(market::RequestScheduler& scheduler) {
    scheduler.set_admission([this](const market::RequestScheduler::Request& r) { return admission(r); });
    scheduler.set_before_send([this](const market::RequestScheduler::Request& r) { on_sent(r); });
}

}  // namespace swa::ib
