// SPDX-License-Identifier: Apache-2.0
#include "market/message_bucket.hpp"

#include <QDateTime>

#include <algorithm>
#include <cmath>

namespace swa::market {

MessageBucket::MessageBucket(int per_second, Write write, QObject* parent)
    : QObject(parent), per_second_(std::max(1, per_second)), write_(std::move(write)), tokens_(per_second_) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &MessageBucket::drain);
}

Millis MessageBucket::now() const { return now_ ? now_() : QDateTime::currentMSecsSinceEpoch(); }

void MessageBucket::refill() {
    const Millis t = now();
    if (last_ != 0 && t > last_) tokens_ = std::min<double>(per_second_, tokens_ + double(t - last_) * per_second_ / 1000.0);
    last_ = t;
}

void MessageBucket::push(QByteArray frame, Lane lane, std::function<void(bool)> written, std::function<bool()> still_valid) {
    (lane == Orders ? orders_ : normal_).push_back({{std::move(frame)}, std::move(written), nullptr, std::move(still_valid)});
    drain();
}

void MessageBucket::push_block(std::vector<QByteArray> frames, std::function<void(int)> written, std::function<bool()> still_valid) {
    if (frames.empty()) {
        if (written) written(0);
        return;
    }
    orders_.push_back({std::move(frames), nullptr, std::move(written), std::move(still_valid)});
    drain();
}

double MessageBucket::needed(const Item& it) const { return std::min<double>(double(it.frames.size()), per_second_); }

void MessageBucket::drain() {
    refill();
    while (!orders_.empty() || !normal_.empty()) {
        auto& q = !orders_.empty() ? orders_ : normal_;
        // A block waits for room for all of it; nothing behind it goes first (orders keep their order).
        if (tokens_ < needed(q.front())) break;
        Item it = std::move(q.front());
        q.pop_front();
        // The last look before the write, at dequeue: time spent waiting in the queue counts.
        if (it.still_valid && !it.still_valid()) {
            it.answer(0);
            continue;
        }
        int n = 0;
        for (const auto& f : it.frames) {
            tokens_ -= 1.0;
            if (!(write_ && write_(f))) break;
            ++sent_;
            ++n;
        }
        it.answer(n);
    }
    if ((!orders_.empty() || !normal_.empty()) && !timer_.isActive()) {
        const auto& front = !orders_.empty() ? orders_.front() : normal_.front();
        const int wait = int(std::ceil((needed(front) - tokens_) * 1000.0 / per_second_));
        timer_.start(std::max(1, wait));
    }
}

void MessageBucket::clear() {
    timer_.stop();
    auto orders = std::move(orders_);
    orders_.clear();
    normal_.clear();
    for (auto& it : orders) it.answer(0);
}

int MessageBucket::queued(Lane lane) const { return int((lane == Orders ? orders_ : normal_).size()); }

}  // namespace swa::market
