// SPDX-License-Identifier: Apache-2.0
#include "market/reconnect.hpp"

#include <QRandomGenerator>

#include <algorithm>

namespace swa::market {

ReconnectPolicy::ReconnectPolicy() : ReconnectPolicy(Rules{}) {}

ReconnectPolicy::ReconnectPolicy(Rules rules, std::function<int(int)> jitter)
    : rules_(rules), jitter_(std::move(jitter)), backoff_ms_(rules.initial_ms) {
    if (!jitter_) jitter_ = [](int bound) { return bound > 0 ? int(QRandomGenerator::global()->bounded(bound + 1)) : 0; };
}

void ReconnectPolicy::on_connected() {
    state_ = State::Connected;
    backoff_ms_ = rules_.initial_ms;
    attempts_ = 0;
}

int ReconnectPolicy::next_delay_ms() {
    if (state_ == State::Refused) return rules_.refused_retry_ms > 0 ? rules_.refused_retry_ms : -1;
    state_ = State::Waiting;
    const int delay = backoff_ms_ + jitter_(rules_.jitter_ms);
    backoff_ms_ = std::min(rules_.max_ms, static_cast<int>(backoff_ms_ * rules_.factor));
    ++attempts_;
    return delay;
}

void ReconnectPolicy::on_refused() { state_ = State::Refused; }

void ReconnectPolicy::clear_refusal() {
    if (state_ == State::Refused) state_ = State::Idle;
    backoff_ms_ = rules_.initial_ms;
    attempts_ = 0;
}

void ReconnectPolicy::reset() {
    state_ = State::Idle;
    backoff_ms_ = rules_.initial_ms;
    attempts_ = 0;
}

}  // namespace swa::market
