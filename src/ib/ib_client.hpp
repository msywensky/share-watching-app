// SPDX-License-Identifier: Apache-2.0
// swa_ib: one connection to TWS or IB Gateway. Runs an ibproto::Connection on a market::FeedThread, reconnects
// through market::ReconnectPolicy, sends a heartbeat (reqCurrentTime) and publishes BrokerStatusTopic{"ib"}.
//
// Handlers and ready-callbacks run on the feed thread: they hand work to services through the hub or queued
// calls, so order and account handlers still run on the GUI thread. Register them before start().
#pragma once

#include <QObject>
#include <QStringList>

#include <atomic>
#include <functional>
#include <mutex>
#include <vector>

#include "ib/ib.hpp"
#include "ibproto/ib_connection.hpp"
#include "market/message_bucket.hpp"

namespace swa::ib {

class IbClient {
public:
    enum class State { Off, Connecting, Connected, Disconnected, Refused };

    IbClient(Config cfg, hub::DataHub& hub);
    ~IbClient();

    // Before start(). Several handlers may take one message id: each reads its own copy of the frame.
    void on_message(int message_id, ibproto::Connection::Handler handler);
    void on_ready(std::function<void(ibproto::Connection&)> fn);                     // each (re)connect, before start()
    void on_lost(std::function<void()> fn);                                          // each time a connection is lost, before start()
    void on_error(std::function<void(const ibproto::ErrorMsg&)> fn);                 // every error frame, before start()
    void start();
    void stop();
    // Runs `fn` on the feed thread, only if the connection is ready then; otherwise `unavailable` runs there instead
    // (also when the queue is full, on the calling thread). Always exactly one of the two runs.
    void post(std::function<void(ibproto::Connection&)> fn, std::function<void()> unavailable = nullptr);

    State state() const { return state_; }
    bool connected() const { return state_ == State::Connected; }
    // Market data lines in use and their capacity (-1 = not reported), shown in BrokerStatusTopic as "lines 64/100".
    void set_lines(int used, int capacity);
    void republish();  // publishes BrokerStatusTopic{"ib"} again with the current state
    bool running() const { return running_; }
    int server_version() const { return server_version_; }
    QStringList accounts() const;
    const Config& config() const { return cfg_; }
    bool trading_allowed() const { return cfg_.trading_allowed(); }
    quint64 connections() const { return connections_; }  // completed connections since start
    // The generation orders and positions are tied to: a reconnect, or TWS losing and regaining its own link to IB
    // (1101 / 1102), starts a new one. IbOrderRouter::connection_generation() and the published PositionList carry it.
    quint64 connection_generation() const { return (connections_.load() << 16) + link_epoch_.load(); }
    // Feed thread only (inside post()): an order message, ahead of everything else in the outgoing limit. Never
    // retried or kept for a later connection; `written` runs once on the feed thread (false: not sent).
    // `still_valid` (feed thread) runs when the frame is dequeued for writing, after any wait in the rate limit's queue;
    // false drops the order unwritten (`written(false)`).
    void send_order(const ibproto::FieldWriter& message, std::function<void(bool written)> written,
                    std::function<bool()> still_valid = nullptr);
    // Feed thread only: orders that go out together (a bracket, B3), as one block of the outgoing limit: all written in
    // one step, never split by the rate. `written` runs once with how many were written (0 when dropped; fewer than all
    // only when the connection failed part way).
    void send_order_block(const std::vector<ibproto::FieldWriter>& messages, std::function<void(int written)> written,
                          std::function<bool()> still_valid = nullptr);
    int messages_queued() const;  // feed thread: messages waiting for the outgoing limit
    // Tests: runs before every write on the feed thread; false fails that write as a closing connection would. Set it
    // before the writes it is about.
    void set_write_fault(std::function<bool(const QByteArray& frame)> fn) {
        std::lock_guard l(fault_m_);
        write_fault_ = std::move(fn);
    }

private:
    void open_connection();
    void on_connection_ready();
    void on_closed(const QString& reason, bool protocol_error);
    void lost(const QString& reason, bool protocol_error);
    void schedule_reconnect();
    void publish(const QString& state, const QString& message);

    Config cfg_;
    hub::DataHub& hub_;
    market::FeedThread feed_{"ib"};
    std::vector<std::pair<int, ibproto::Connection::Handler>> handlers_;
    std::vector<std::function<void(ibproto::Connection&)>> ready_callbacks_;
    std::vector<std::function<void()>> lost_callbacks_;
    std::vector<std::function<void(const ibproto::ErrorMsg&)>> error_callbacks_;

    // Feed-thread state.
    ibproto::Connection* conn_{nullptr};
    QTimer* reconnect_timer_{nullptr};
    QTimer* heartbeat_timer_{nullptr};
    QTimer* heartbeat_timeout_{nullptr};
    market::MessageBucket* bucket_{nullptr};  // the outgoing limit, feed thread
    std::mutex fault_m_;                                  // tests: set on the test thread, read on the feed thread
    std::function<bool(const QByteArray&)> write_fault_;  // tests
    std::unique_ptr<market::ReconnectPolicy> reconnect_;

    std::atomic<State> state_{State::Off};
    std::atomic<bool> running_{false};
    std::atomic<int> server_version_{0};
    std::atomic<quint64> connections_{0};
    std::atomic<quint64> link_epoch_{0};  // TWS's link to IB came back (1101 / 1102): counted here, before any handler runs
    bool heartbeat_queued_{false};        // feed thread: a heartbeat waits for the outgoing limit
    std::atomic<int> lines_used_{0}, lines_capacity_{-1};
    mutable std::mutex m_;
    QStringList accounts_;
    QString last_state_, last_message_;  // what publish() last sent, for republish()
};

}  // namespace swa::ib
