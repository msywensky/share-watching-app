// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: one TCP connection to TWS or IB Gateway. Connects, offers the protocol version, sends
// startApi, and waits for nextValidId and managedAccounts. Incoming frames go to handlers registered by
// message id. It owns no timers, threads or reconnect logic: the caller (swa_ib's IbClient) puts it on a
// thread, runs the heartbeat and decides when to reconnect.
//
// Fails closed (decision 0009): an oversize frame, a frame that is not NUL-terminated, a handler that
// cannot read its layout or leaves fields unread, and a server version other than ours all close the
// connection with `closed(reason, true)`. A message id nobody handles is not malformed: it is reported by
// `unhandled()` and skipped, because the server sends notices we never asked for.
#pragma once

#include <QObject>
#include <QStringList>
#include <QTcpSocket>

#include <functional>
#include <unordered_map>

#include "ibproto/ib_messages.hpp"
#include "ibproto/ib_wire.hpp"

namespace ibproto {

class Connection : public QObject {
    Q_OBJECT
public:
    struct Options {
        int client_id{17};
        int min_version{kServerVersion};
        int max_version{kServerVersion};
    };
    enum class State { Closed, Connecting, Handshake, Starting, Ready };

    explicit Connection(QObject* parent = nullptr);

    void open(const QString& host, quint16 port, const Options& opts);
    void close();  // quiet: no closed() signal for a close the caller asked for

    State state() const { return state_; }
    int server_version() const { return server_version_; }
    QString server_time() const { return server_time_; }
    QStringList accounts() const { return accounts_; }

    // The next request or order id, taken from the server's nextValidId. -1 until Ready. Request and order ids share
    // this one counter.
    int next_request_id();
    // Raises the next id to at least `floor` (order ids observed in open orders, statuses and executions).
    void raise_next_id(int floor);
    // Sends one frame. False if the connection is not past the handshake. With an outgoing hook, the frame goes to
    // the hook (the caller's rate limit), which writes it later with write_frame().
    bool send(const FieldWriter& message);
    using Outgoing = std::function<void(QByteArray frame)>;
    void set_outgoing(Outgoing hook) { outgoing_ = std::move(hook); }
    bool write_frame(const QByteArray& frame);  // writes now; false unless Ready

    // The handler reads the frame's fields (the message id is already consumed). It must read every field.
    using Handler = std::function<void(FieldReader&)>;
    void on(int message_id, Handler handler);

Q_SIGNALS:
    void ready();                                   // nextValidId and managedAccounts have arrived
    void closed(const QString& reason, bool protocol_error);
    void error_received(const ibproto::ErrorMsg& error);
    void unhandled(int message_id);

private:
    void on_connected();
    void on_ready_read();
    void on_socket_error();
    void on_disconnected();
    void handle_frame(const QByteArray& body);
    void handle_handshake_reply(const QByteArray& body);
    void fail(const QString& reason, bool protocol_error);
    void check_ready();

    QTcpSocket* socket_;
    Options opts_;
    State state_{State::Closed};
    FrameDecoder decoder_;
    std::unordered_map<int, Handler> handlers_;
    int server_version_{0};
    QString server_time_;
    QStringList accounts_;
    int next_id_{-1};
    Outgoing outgoing_;
    bool have_id_{false};
    bool have_accounts_{false};
};

}  // namespace ibproto
