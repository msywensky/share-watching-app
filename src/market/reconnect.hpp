// SPDX-License-Identifier: Apache-2.0
// swa_market: reconnect schedule for streaming connections (docs/ib-alpaca-trading-plan.md,
// "Shared components"). Extracted from the EODHD WebSocket manager: exponential back-off with
// jitter and a ceiling, reset on a successful connection, and a "refused" state (the server turned
// the credentials or the connection down) that either stops reconnecting until cleared or retries
// slowly. Pure logic: the owner runs the timer.
#pragma once

#include <functional>

namespace swa::market {

class ReconnectPolicy {
public:
    struct Rules {
        int initial_ms{1000};
        int max_ms{60000};
        double factor{2.0};
        int jitter_ms{500};          // 0..jitter_ms added to each delay
        int refused_retry_ms{0};     // while refused: 0 = don't reconnect until clear_refusal(); else this slow delay
    };
    enum class State { Idle, Connected, Waiting, Refused };

    ReconnectPolicy();  // default Rules (GCC/Clang reject `Rules rules = {}` as a default argument here)
    explicit ReconnectPolicy(Rules rules, std::function<int(int bound)> jitter = nullptr);

    void on_connected();             // back-off resets
    // After a disconnect: the delay before the next attempt, or -1 when it must not reconnect
    // (refused without a slow retry).
    int next_delay_ms();
    void on_refused();               // the server refused: see Rules::refused_retry_ms
    void clear_refusal();            // new credentials or plan: back to normal back-off
    void reset();                    // e.g. on shutdown

    State state() const { return state_; }
    bool refused() const { return state_ == State::Refused; }
    int current_backoff_ms() const { return backoff_ms_; }
    int attempts() const { return attempts_; }

private:
    Rules rules_;
    std::function<int(int)> jitter_;
    State state_{State::Idle};
    int backoff_ms_;
    int attempts_{0};
};

}  // namespace swa::market
