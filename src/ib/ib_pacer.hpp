// SPDX-License-Identifier: Apache-2.0
// swa_ib: IB's pacing rules, as rules for the shared market::RequestScheduler (not a second queue).
//
// The scheduler's token bucket and in-flight limit cover the message rate (45 a second; IB's limit is 50) and
// the number of open requests (40). IbPacer adds the historical-data rules through the scheduler's admission
// hook: no identical request within 15 s, no more than 5 per contract in 2 s, no more than 60 in any rolling
// 10 minutes. A request the rules hold back waits in the queue while others go ahead. Background requests (PanelRefresh
// and lower) may only use 40 of those 60, so a chart opened after them finds room (decision 0025, E13).
//
// Error 162 with a pacing message: the IB transport answers the request with status 429, and the scheduler's
// own rule then pauses for 60 s and re-queues it (SchedulerRules::default_pause_s).
//
// A request takes part by setting `kind` to kPacedHistorical, `group` to a contract key and `dedupe` to a key
// that is the same for identical requests.
#pragma once

#include <QHash>
#include <QString>

#include <deque>
#include <functional>
#include <mutex>

#include "market/net.hpp"

namespace swa::ib {

inline constexpr const char* kPacedHistorical = "historical";

class IbPacer {
public:
    struct Limits {
        int identical_ms{15000};
        int contract_window_ms{2000};
        int contract_max{5};
        int rolling_ms{600000};
        int rolling_max{60};
        int background_max{40};  // of rolling_max, for requests of PanelRefresh priority and lower
    };

    IbPacer();  // the default Limits (GCC rejects `Limits limits = {}` as a default argument of a nested type)
    explicit IbPacer(Limits limits, std::function<qint64()> clock = nullptr);

    // 45 messages a second, 40 open requests, a 60 s pause after a pacing refusal.
    static market::SchedulerRules scheduler_rules();

    // 0: send now; otherwise the milliseconds to wait before asking again.
    int admission(const market::RequestScheduler::Request& r);
    // Records a send. Call it for every request that is sent.
    void on_sent(const market::RequestScheduler::Request& r);
    // Sets the scheduler's admission rule and before-send hook to this pacer.
    void attach(market::RequestScheduler& scheduler);

    Limits limits() const;
    void set_limits(const Limits& l);  // tests: shorter windows

private:
    qint64 now() const;
    void prune(qint64 t);

    Limits limits_;
    std::function<qint64()> clock_;
    mutable std::mutex m_;
    QHash<QString, qint64> identical_;                 // dedupe key -> last send
    QHash<QString, std::deque<qint64>> per_contract_;  // group -> recent sends
    std::deque<qint64> rolling_;                       // every paced send in the last rolling window
};

}  // namespace swa::ib
