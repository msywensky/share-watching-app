// SPDX-License-Identifier: Apache-2.0
// Test support for swa_ibproto: a fake TWS/Gateway that speaks the framing with hand-written scripted
// replies (synthetic: made-up account id, made-up time). Qt Core and Network only.
#pragma once

#include <functional>

#include <QByteArray>
#include <QList>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>

#include "ibproto/ib_wire.hpp"

namespace swa_test {

class FakeIbServer : public QObject {
public:
    explicit FakeIbServer(QObject* parent = nullptr) : QObject(parent) {
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            sock_ = server_.nextPendingConnection();
            buf_.clear();
            dec_ = ibproto::FrameDecoder();
            got_prefix_ = got_handshake_ = false;
            connect(sock_, &QTcpSocket::readyRead, this, [this] { on_read(); });
            connect(sock_, &QTcpSocket::disconnected, this, [this] { ++disconnects; });
            ++connections;
        });
    }
    bool listen() { return server_.listen(QHostAddress::LocalHost, 0); }
    // On another address of this computer (a LAN one): the way to reach a host the app calls remote.
    bool listen_on(const QHostAddress& a) { return server_.listen(a, 0); }
    quint16 port() const { return server_.serverPort(); }

    // What the fake does by itself.
    int reply_version{178};            // the version it answers the handshake with; 0 = don't answer
    QByteArray reply_time{"20261209 10:00:00 EST"};
    bool auto_start{true};             // after startApi, send nextValidId and managedAccounts
    bool answer_heartbeat{false};      // reply to reqCurrentTime (49)
    int heartbeats{0};
    int first_valid_id{100};
    QByteArray accounts{"DU0000001"};  // synthetic

    // What it saw.
    QByteArray handshake;                       // the bytes after "API\0", length prefix removed
    QList<QList<QByteArray>> received;          // client frames after the handshake, as field lists
    std::function<void(const QList<QByteArray>&)> on_frame;  // called for every client frame after the handshake
    int connections{0};
    int disconnects{0};

    void send_frame(const QList<QByteArray>& fields) {
        ibproto::FieldWriter w;
        for (const QByteArray& f : fields) w.put_str(QString::fromLatin1(f));
        send_raw(w.frame());
    }
    void send_raw(const QByteArray& bytes) {
        if (sock_) {
            sock_->write(bytes);
            sock_->flush();
        }
    }
    void drop() {
        if (sock_) sock_->disconnectFromHost();
    }

private:
    void on_read() {
        buf_ += sock_->readAll();
        if (!got_prefix_) {
            if (buf_.size() < 4) return;
            if (buf_.left(4) != QByteArray("API\0", 4)) return;
            buf_.remove(0, 4);
            got_prefix_ = true;
        }
        dec_.feed(buf_);
        buf_.clear();
        while (auto f = dec_.next()) {
            if (!got_handshake_) {
                got_handshake_ = true;
                handshake = *f;
                if (reply_version) {
                    ibproto::FieldWriter w;
                    w.put_int(reply_version).put_str(QString::fromLatin1(reply_time));
                    send_raw(w.frame());
                }
                continue;
            }
            QByteArray body = *f;
            QList<QByteArray> fields = body.left(body.size() - 1).split('\0');
            received.push_back(fields);
            if (on_frame) on_frame(fields);
            if (fields.value(0) == "49") {
                ++heartbeats;
                if (answer_heartbeat) send_frame({"49", "1", "1796845358"});
            }
            if (fields.value(0) == "71" && auto_start) {
                send_frame({"9", "1", QByteArray::number(first_valid_id)});
                send_frame({"15", "1", accounts});
            }
        }
    }

    QTcpServer server_;
    QTcpSocket* sock_{nullptr};
    QByteArray buf_;
    ibproto::FrameDecoder dec_;
    bool got_prefix_{false};
    bool got_handshake_{false};
};

// An openOrder message: a limit buy of 10 TESTA at 1.5 (field 14 is the quantity, 16 the limit price).
inline QList<QByteArray> open_order_frame(int order_id, int client_id, const QByteArray& ref, const QByteArray& status, bool what_if = false,
                                          qint64 perm_id = 5551234) {
    QList<QByteArray> f{QByteArray::number(order_id), "111", "TESTA", "STK", "", "0", "?", "", "SMART", "USD", "TESTA", "NMS",
                        "BUY", "10", "LMT", "1.5", "0.0", "DAY", "", "DU0000001", "", "0", ref, QByteArray::number(client_id), QByteArray::number(perm_id),
                        "0", "0", "0", "", "5551234.0/DU0000001/100",
                        "", "", "",
                        "", "", "", "", "", "0", "", "-1",
                        "0", "", "", "", "", "",
                        "2147483647", "0", "0", "0", "", "3", "0", "0", "", "0", "0", "", "0",
                        "None", "",
                        "0", "", "", "", "?", "0", "0", ""};
    f += QList<QByteArray>{"0", "0", "", "", "", "", "",
                           "0", "0", "0",
                           "2147483647", "2147483647", "",
                           "",
                           "0", "", "IB", "0", "0",
                           "",
                           "0", what_if ? "1" : "0", status,
                           "0.0", "0.0", "1033147.92", "115.03", "104.57", "114.01", "115.03", "104.57", "1033261.93",
                           "", "1.0", "1.3", "USD", "", "0", "0",
                           "0"};
    f += QList<QByteArray>{"None", "1.7976931348623157E308", "2.0", "1.7976931348623157E308", "1.7976931348623157E308",
                           "1.7976931348623157E308", "1.7976931348623157E308", "0", "", "", "", "0", "1", "0", "0", "0",
                           "", "", "0", "", "100", "0.02", "", ""};
    return QList<QByteArray>{"5"} + f;
}

}  // namespace swa_test
