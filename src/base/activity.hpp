// SPDX-License-Identifier: Apache-2.0
// swa_base: keeps the process from being throttled while streams run (docs/ib-alpaca-trading-plan.md,
// Phase 2 item 2, "App Nap and sleep"). On macOS a hidden or minimised window can be put in App Nap,
// which slows timers and network activity; while an ActivityAssertion is held the app tells the
// system it is doing user-requested work (NSProcessInfo beginActivityWithOptions), still allowing
// idle system sleep. On other platforms it does nothing.
#pragma once

#include <QString>

namespace swa::base {

class ActivityAssertion {
public:
    ActivityAssertion() = default;
    ~ActivityAssertion() { end(); }
    ActivityAssertion(const ActivityAssertion&) = delete;
    ActivityAssertion& operator=(const ActivityAssertion&) = delete;
    void begin(const QString& reason);  // no-op while already held
    void end();
    bool held() const { return held_; }

private:
    void* token_{nullptr};
    bool held_{false};
};

}  // namespace swa::base
