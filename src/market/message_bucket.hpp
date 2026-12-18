// SPDX-License-Identifier: Apache-2.0
// swa_market: the outgoing message limit of one connection (docs/ib-alpaca-trading-plan.md, "Shared components").
// Every message a connection sends goes through it, so bursts (a chain refresh, a reconnect) stay under the broker's
// rate. Two lanes: orders go ahead of everything else, and are never de-duplicated, retried or kept across a
// connection (clear() drops them, and their callbacks say they were not written). Lives on the thread that owns
// the connection; not thread-safe.
#pragma once

#include <QByteArray>
#include <QObject>
#include <QTimer>

#include <deque>
#include <functional>
#include <vector>

#include "base/types.hpp"

namespace swa::market {

class MessageBucket : public QObject {
    Q_OBJECT
public:
    enum Lane : int { Normal = 0, Orders = 1 };
    using Write = std::function<bool(const QByteArray& frame)>;  // false: the connection can't take it (dropped)

    // At most `per_second` messages in any second, with no more than `per_second` at once after a quiet second.
    MessageBucket(int per_second, Write write, QObject* parent = nullptr);

    // Sends now when the rate allows, else queues. `written` (orders) runs once: true after the write, false when
    // the message was dropped (the connection closed first, clear(), or `still_valid` said no).
    // `still_valid` runs at the moment the frame is taken from the queue to be written, not when it was queued: false
    // drops the frame (it costs no token, and `written(false)` runs). An order uses it for what can change while it waits
    // in the queue: its deadline, a trading block.
    void push(QByteArray frame, Lane lane = Normal, std::function<void(bool written)> written = nullptr,
              std::function<bool()> still_valid = nullptr);
    // A block of orders that go out together (a bracket's three, B3): it waits until the rate allows all of them at once
    // (or a full second's worth, for a block larger than that), and is never split by the rate. `still_valid` runs once,
    // before the first write. `written` runs once with how many frames were written: all of them, 0 (dropped, refused by
    // still_valid, or the first write failed) or, when the connection fails part way, the first n.
    void push_block(std::vector<QByteArray> frames, std::function<void(int written)> written, std::function<bool()> still_valid = nullptr);
    void clear();  // a connection ended: nothing queued is sent on the next one
    int queued(Lane lane) const;
    int sent() const { return sent_; }
    void set_clock(std::function<Millis()> now) { now_ = std::move(now); }  // tests

private:
    struct Item {
        std::vector<QByteArray> frames;      // one, or a block
        std::function<void(bool)> written;   // one frame
        std::function<void(int)> block;      // a block: how many were written
        std::function<bool()> still_valid;
        void answer(int n) const {
            if (block) block(n);
            else if (written) written(n > 0);
        }
    };
    void drain();
    double needed(const Item& it) const;  // tokens an item waits for
    Millis now() const;
    void refill();

    int per_second_;
    Write write_;
    std::deque<Item> orders_, normal_;
    double tokens_;
    Millis last_{0};
    int sent_{0};
    QTimer timer_;
    std::function<Millis()> now_;
};

}  // namespace swa::market
