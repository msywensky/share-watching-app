// SPDX-License-Identifier: Apache-2.0
#include "ibproto/ib_connection.hpp"

namespace ibproto {

Connection::Connection(QObject* parent) : QObject(parent), socket_(new QTcpSocket(this)) {
    connect(socket_, &QTcpSocket::connected, this, &Connection::on_connected);
    connect(socket_, &QTcpSocket::readyRead, this, &Connection::on_ready_read);
    connect(socket_, &QAbstractSocket::errorOccurred, this, &Connection::on_socket_error);
    connect(socket_, &QTcpSocket::disconnected, this, &Connection::on_disconnected);

    on(msg_in::Error, [this](FieldReader& r) {
        ErrorMsg e;
        if (decode_error(r, e)) Q_EMIT error_received(e);
    });
    on(msg_in::NextValidId, [this](FieldReader& r) {
        int id = 0;
        if (!decode_next_valid_id(r, id)) return;
        next_id_ = id;
        have_id_ = true;
        check_ready();
    });
    on(msg_in::ManagedAccounts, [this](FieldReader& r) {
        QStringList accts;
        if (!decode_managed_accounts(r, accts)) return;
        accounts_ = accts;
        have_accounts_ = true;
        check_ready();
    });
}

void Connection::on(int message_id, Handler handler) {
    handlers_[message_id] = std::move(handler);
}

void Connection::open(const QString& host, quint16 port, const Options& opts) {
    close();
    opts_ = opts;
    decoder_ = FrameDecoder();
    server_version_ = 0;
    server_time_.clear();
    accounts_.clear();
    next_id_ = -1;
    have_id_ = have_accounts_ = false;
    state_ = State::Connecting;
    socket_->connectToHost(host, port);
}

void Connection::close() {
    if (state_ == State::Closed) return;
    state_ = State::Closed;
    socket_->abort();
}

int Connection::next_request_id() {
    return state_ == State::Ready ? next_id_++ : -1;
}

bool Connection::send(const FieldWriter& message) {
    if (state_ != State::Ready) return false;
    if (outgoing_) {
        outgoing_(message.frame());
        return true;
    }
    socket_->write(message.frame());
    return true;
}

bool Connection::write_frame(const QByteArray& frame) {
    if (state_ != State::Ready) return false;
    socket_->write(frame);
    return true;
}

void Connection::raise_next_id(int floor) {
    if (state_ == State::Ready && floor > next_id_) next_id_ = floor;
}

void Connection::fail(const QString& reason, bool protocol_error) {
    if (state_ == State::Closed) return;
    state_ = State::Closed;
    socket_->abort();
    Q_EMIT closed(reason, protocol_error);
}

void Connection::on_connected() {
    if (state_ != State::Connecting) return;
    state_ = State::Handshake;
    socket_->write(handshake_bytes(opts_.min_version, opts_.max_version));
}

void Connection::on_socket_error() {
    if (state_ == State::Closed) return;
    fail(socket_->errorString(), false);
}

void Connection::on_disconnected() {
    if (state_ == State::Closed) return;
    fail(QStringLiteral("the server closed the connection"), false);
}

void Connection::on_ready_read() {
    decoder_.feed(socket_->readAll());
    while (state_ != State::Closed) {
        const auto frame = decoder_.next();
        if (!frame) break;
        if (state_ == State::Handshake)
            handle_handshake_reply(*frame);
        else
            handle_frame(*frame);
    }
    if (decoder_.failed()) fail(decoder_.error(), true);
}

void Connection::handle_handshake_reply(const QByteArray& body) {
    FieldReader r(body);
    const int version = r.i32();
    const QString time = r.text();
    if (r.failed() || !r.at_end()) {
        fail(QStringLiteral("malformed handshake reply"), true);
        return;
    }
    if (version < opts_.min_version || version > opts_.max_version) {
        fail(QStringLiteral("unsupported server version %1 (this client speaks %2..%3)")
                 .arg(version)
                 .arg(opts_.min_version)
                 .arg(opts_.max_version),
             true);
        return;
    }
    server_version_ = version;
    server_time_ = time;
    state_ = State::Starting;
    socket_->write(encode_start_api(opts_.client_id).frame());
}

void Connection::handle_frame(const QByteArray& body) {
    FieldReader r(body);
    const int id = r.i32();
    if (r.failed()) {
        fail(QStringLiteral("malformed frame"), true);
        return;
    }
    const auto it = handlers_.find(id);
    if (it == handlers_.end()) {
        Q_EMIT unhandled(id);
        return;
    }
    // Copy: a handler may register or replace handlers while it runs.
    const Handler handler = it->second;
    handler(r);
    if (state_ == State::Closed) return;  // the handler closed the connection
    if (r.failed()) {
        fail(QStringLiteral("malformed layout for message id %1").arg(id), true);
    } else if (!r.at_end()) {
        fail(QStringLiteral("message id %1 has %2 unread field(s): unknown layout").arg(id).arg(r.remaining()), true);
    }
}

void Connection::check_ready() {
    if (state_ != State::Starting || !have_id_ || !have_accounts_) return;
    state_ = State::Ready;
    Q_EMIT ready();
}

}  // namespace ibproto
