// SPDX-License-Identifier: Apache-2.0
// SWA tests: the IB protocol core (docs/ib-alpaca-trading-plan.md, Phase 4; decision 0010). Synthetic only:
// hand-written frames against FakeIbServer, a made-up account id, no recorded IB traffic.
#include <QDate>
#include <QDateTime>
#include <QSet>
#include <QTcpServer>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <vector>

#include "ibproto/ib_connection.hpp"
#include "ibproto/ib_errors.hpp"
#include "ibproto/ib_messages.hpp"
#include "ibproto/ib_wire.hpp"
#include "test_ib_support.hpp"
#include "test_support.hpp"

using namespace ibproto;

namespace {

QByteArray nul(const char* s) {
    return QByteArray(s) + QByteArray(1, '\0');
}

}  // namespace

TEST_CASE("the handshake opening is API, a length and the version range", "[ibproto]") {
    CHECK(handshake_bytes(178, 178) == QByteArray("API\0\0\0\0\tv178..178", 17));
    CHECK(handshake_bytes(157, 178) == QByteArray("API\0\0\0\0\tv157..178", 17));
}

TEST_CASE("fields are written NUL-terminated with a big-endian length and read back", "[ibproto]") {
    FieldWriter w;
    w.put_int(71).put_int(2).put_int(17).put_empty().put_double(1.0).put_double(0.25).put_bool(true).put_str("AAPL");
    CHECK(w.body() == QByteArray("71\0" "2\0" "17\0" "\0" "1.0\0" "0.25\0" "1\0" "AAPL\0", 25));
    const QByteArray frame = w.frame();
    CHECK(frame.left(4) == QByteArray("\0\0\0\x19", 4));
    CHECK(frame.mid(4) == w.body());

    FieldReader r(w.body());
    CHECK(r.i32() == 71);
    CHECK(r.i32() == 2);
    CHECK(r.i32() == 17);
    CHECK(r.i32() == 0);  // empty reads as 0
    CHECK(r.f64() == Catch::Approx(1.0));
    CHECK(r.f64() == Catch::Approx(0.25));
    CHECK(r.boolean());
    CHECK(r.text() == "AAPL");
    CHECK(r.at_end());
    CHECK_FALSE(r.failed());
}

TEST_CASE("unset sentinels read as nothing and are written as empty fields", "[ibproto]") {
    FieldWriter w;
    w.put_int_or_unset(kUnsetInt).put_double_or_unset(kUnsetDouble).put_int_or_unset(5);
    CHECK(w.body() == QByteArray("\0\0" "5\0", 4));

    FieldReader r(nul("2147483647") + nul("1.7976931348623157e+308") + nul("") + nul("") + nul("42"));
    CHECK_FALSE(r.i32_opt());
    CHECK_FALSE(r.f64_opt());
    CHECK_FALSE(r.i32_opt());
    CHECK_FALSE(r.f64_opt());
    CHECK(r.i32_opt() == 42);
    CHECK_FALSE(r.failed());
}

TEST_CASE("a reader fails on a missing or unparsable field instead of guessing", "[ibproto]") {
    SECTION("past the end") {
        FieldReader r(nul("1"));
        r.i32();
        CHECK(r.i32() == 0);
        CHECK(r.failed());
    }
    SECTION("not a number") {
        FieldReader r(nul("12x"));
        r.i32();
        CHECK(r.failed());
    }
    SECTION("not a bool") {
        FieldReader r(nul("2"));
        r.boolean();
        CHECK(r.failed());
    }
    SECTION("a body that is not NUL-terminated") {
        FieldReader r(QByteArray("12\0" "34", 5));
        CHECK(r.failed());
        CHECK(r.remaining() == 0);
    }
    SECTION("an empty body") {
        CHECK(FieldReader(QByteArray()).failed());
    }
}

TEST_CASE("frames are reassembled from split and merged reads", "[ibproto]") {
    const QByteArray a = length_prefixed(nul("9") + nul("1"));
    const QByteArray b = length_prefixed(nul("4"));
    FrameDecoder d;
    SECTION("one byte at a time") {
        QList<QByteArray> got;
        for (char c : a + b) {
            d.feed(QByteArray(1, c));
            while (auto f = d.next()) got.push_back(*f);
        }
        REQUIRE(got.size() == 2);
        CHECK(got[0] == nul("9") + nul("1"));
        CHECK(got[1] == nul("4"));
    }
    SECTION("two frames in one read") {
        d.feed(a + b);
        CHECK(d.next() == nul("9") + nul("1"));
        CHECK(d.next() == nul("4"));
        CHECK_FALSE(d.next());
        CHECK_FALSE(d.failed());
    }
    SECTION("a frame cut in the middle of the length") {
        d.feed(a.left(2));
        CHECK_FALSE(d.next());
        d.feed(a.mid(2));
        CHECK(d.next() == nul("9") + nul("1"));
    }
}

TEST_CASE("an oversize frame fails the stream", "[ibproto]") {
    FrameDecoder d;
    d.feed(QByteArray("\x7f\xff\xff\xff", 4));
    CHECK_FALSE(d.next());
    CHECK(d.failed());
    CHECK_FALSE(d.error().isEmpty());
}

TEST_CASE("error codes are classified", "[ibproto]") {
    CHECK(classify_error(2104) == ErrorClass::Informational);
    CHECK(classify_error(2158) == ErrorClass::Informational);
    CHECK(classify_error(1100) == ErrorClass::Connectivity);
    CHECK(classify_error(10349) == ErrorClass::OrderWarning);
    CHECK(classify_error(200) == ErrorClass::NoSecurityDefinition);
    CHECK(classify_error(162, "Historical Market Data Service error message: pacing violation") == ErrorClass::HistoricalPacing);
    CHECK(classify_error(162, "HMDS query returned no data") == ErrorClass::HistoricalError);
    CHECK(classify_error(99999) == ErrorClass::Other);
    CHECK(is_informational(2106));
    CHECK_FALSE(is_informational(200));
}

namespace {

struct Rig {
    swa_test::FakeIbServer server;
    Connection conn;
    // What the connection reported (no Qt Test here, so plain recorders).
    struct Count {
        int n{0};
        int count() const { return n; }
    } ready;
    QList<QPair<QString, bool>> closed_list;
    QList<ErrorMsg> error_list;
    QList<int> unhandled_list;
    Rig() {
        REQUIRE(server.listen());
        QObject::connect(&conn, &Connection::ready, &conn, [this] { ++ready.n; });
        QObject::connect(&conn, &Connection::closed, &conn,
                         [this](const QString& why, bool proto) { closed_list.push_back({why, proto}); });
        QObject::connect(&conn, &Connection::error_received, &conn, [this](const ErrorMsg& e) { error_list.push_back(e); });
        QObject::connect(&conn, &Connection::unhandled, &conn, [this](int id) { unhandled_list.push_back(id); });
    }
    void open(int client_id = 17) {
        Connection::Options o;
        o.client_id = client_id;
        conn.open("127.0.0.1", server.port(), o);
    }
};

}  // namespace

TEST_CASE("the connection negotiates the version, starts the API and becomes ready", "[ibproto]") {
    Rig rig;
    rig.open(23);
    swa_test::spin(200);
    REQUIRE(rig.ready.count() == 1);
    CHECK(rig.conn.state() == Connection::State::Ready);
    CHECK(rig.conn.server_version() == 178);
    CHECK(rig.conn.server_time() == "20261209 10:00:00 EST");
    CHECK(rig.conn.accounts() == QStringList{"DU0000001"});
    CHECK(rig.server.handshake == QByteArray("v178..178"));
    REQUIRE(rig.server.received.size() == 1);
    // startApi: id 71, version 2, client id, capabilities (empty).
    CHECK(rig.server.received[0] == QList<QByteArray>{"71", "2", "23", ""});
    CHECK(rig.closed_list.size() == 0);
}

TEST_CASE("request ids come from nextValidId and count up", "[ibproto]") {
    Rig rig;
    rig.server.first_valid_id = 500;
    CHECK(rig.conn.next_request_id() == -1);  // not ready yet
    rig.open();
    swa_test::spin(200);
    REQUIRE(rig.ready.count() == 1);
    CHECK(rig.conn.next_request_id() == 500);
    CHECK(rig.conn.next_request_id() == 501);
}

TEST_CASE("the connection is not ready until it has both nextValidId and managedAccounts", "[ibproto]") {
    Rig rig;
    rig.server.auto_start = false;
    rig.open();
    swa_test::spin(150);
    CHECK(rig.conn.state() == Connection::State::Starting);
    rig.server.send_frame({"9", "1", "7"});
    swa_test::spin(100);
    CHECK(rig.ready.count() == 0);
    rig.server.send_frame({"15", "1", "DU0000001,DU0000002"});
    swa_test::spin(100);
    REQUIRE(rig.ready.count() == 1);
    CHECK(rig.conn.accounts() == QStringList{"DU0000001", "DU0000002"});
}

TEST_CASE("a server version outside our range is refused", "[ibproto]") {
    Rig rig;
    rig.server.reply_version = 179;
    rig.open();
    swa_test::spin(200);
    REQUIRE(rig.closed_list.size() == 1);
    CHECK(rig.closed_list[0].first.contains("179"));
    CHECK(rig.closed_list[0].second);  // a protocol error
    CHECK(rig.conn.state() == Connection::State::Closed);
    CHECK(rig.ready.count() == 0);
    CHECK(rig.server.received.isEmpty());  // startApi was never sent
}

TEST_CASE("a malformed or oversize frame closes the connection", "[ibproto]") {
    Rig rig;
    rig.open();
    swa_test::spin(150);
    REQUIRE(rig.ready.count() == 1);
    SECTION("a frame whose last field has no NUL") {
        rig.server.send_raw(length_prefixed(QByteArray("4\0" "2", 3)));
    }
    SECTION("a layout that cannot be read") {
        rig.server.send_frame({"9", "1", "not-a-number"});
    }
    SECTION("fields we did not expect (unknown layout)") {
        rig.server.send_frame({"9", "1", "5", "extra"});
    }
    SECTION("an oversize length") {
        rig.server.send_raw(QByteArray("\x7f\xff\xff\xff", 4));
    }
    swa_test::spin(150);
    REQUIRE(rig.closed_list.size() == 1);
    CHECK(rig.closed_list[0].second);
    CHECK(rig.conn.state() == Connection::State::Closed);
}

TEST_CASE("errors are decoded and an unknown message id is skipped", "[ibproto]") {
    Rig rig;
    rig.open();
    swa_test::spin(150);
    REQUIRE(rig.ready.count() == 1);
    rig.server.send_frame({"4", "2", "-1", "2104", "Market data farm connection is OK:test", ""});
    rig.server.send_frame({"4", "2", "7", "10349", "Order TIF was set to DAY", ""});
    rig.server.send_frame({"999", "whatever", "fields"});
    swa_test::spin(150);
    REQUIRE(rig.error_list.size() == 2);
    const auto e0 = rig.error_list[0];
    CHECK(e0.id == -1);
    CHECK(e0.code == 2104);
    CHECK(e0.text == "Market data farm connection is OK:test");
    const auto e1 = rig.error_list[1];
    CHECK(e1.id == 7);
    CHECK(classify_error(e1.code, e1.text) == ErrorClass::OrderWarning);
    REQUIRE(rig.unhandled_list.size() == 1);
    CHECK(rig.unhandled_list[0] == 999);
    CHECK(rig.closed_list.size() == 0);  // an unknown id is not malformed
    CHECK(rig.conn.state() == Connection::State::Ready);
}

TEST_CASE("handlers receive their frame and must read every field", "[ibproto]") {
    Rig rig;
    rig.open();
    swa_test::spin(150);
    REQUIRE(rig.ready.count() == 1);
    int seen = 0;
    QString text;
    rig.conn.on(1234, [&](FieldReader& r) {
        seen = r.i32();
        text = r.text();
    });
    rig.server.send_frame({"1234", "7", "hello"});
    swa_test::spin(100);
    CHECK(seen == 7);
    CHECK(text == "hello");
    CHECK(rig.closed_list.size() == 0);
}

TEST_CASE("frames split across reads reach the handler whole", "[ibproto]") {
    Rig rig;
    rig.open();
    swa_test::spin(150);
    REQUIRE(rig.ready.count() == 1);
    QString text;
    rig.conn.on(1234, [&](FieldReader& r) { text = r.text(); });
    FieldWriter w;
    w.put_int(1234).put_str("split");
    const QByteArray frame = w.frame();
    rig.server.send_raw(frame.left(3));
    swa_test::spin(50);
    CHECK(text.isEmpty());
    rig.server.send_raw(frame.mid(3));
    swa_test::spin(100);
    CHECK(text == "split");
}

TEST_CASE("the connection reports a server that drops it, and can open again", "[ibproto]") {
    Rig rig;
    rig.open();
    swa_test::spin(150);
    REQUIRE(rig.ready.count() == 1);
    rig.server.drop();
    swa_test::spin(150);
    REQUIRE(rig.closed_list.size() == 1);
    CHECK_FALSE(rig.closed_list[0].second);  // not a protocol error
    CHECK(rig.conn.state() == Connection::State::Closed);
    CHECK_FALSE(rig.conn.send(encode_start_api(1)));

    rig.open();
    swa_test::spin(200);
    CHECK(rig.ready.count() == 2);
    CHECK(rig.server.connections == 2);
}

TEST_CASE("an unreachable server is a connection failure, not a protocol error", "[ibproto]") {
    quint16 port = 0;
    {
        QTcpServer probe;
        REQUIRE(probe.listen(QHostAddress::LocalHost, 0));
        port = probe.serverPort();
    }  // closed: nothing listens on this port now
    Connection c;
    QList<QPair<QString, bool>> closed;
    QObject::connect(&c, &Connection::closed, &c, [&](const QString& why, bool proto) { closed.push_back({why, proto}); });
    c.open("127.0.0.1", port, {});
    for (int i = 0; i < 100 && closed.isEmpty(); ++i) swa_test::spin(50);  // Windows takes about a second to refuse
    REQUIRE(closed.size() == 1);
    CHECK_FALSE(closed[0].second);
}

// Hidden: a real paper TWS or Gateway on loopback. Run with SWA_IB_LIVE_PORT=<port> and "[.ib-live]".
// Reads nothing but the handshake, the account list and the first valid id; places no order. It refuses to
// pass for anything but a paper account (ids starting DU), and prints no account id.
TEST_CASE("a real paper TWS accepts the single-version handshake", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    Connection::Options o;
    o.client_id = 93;
    conn.open("127.0.0.1", quint16(port), o);
    for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
    INFO("closed: " << why.toStdString());
    REQUIRE(is_ready);
    CHECK(conn.server_version() == kServerVersion);
    REQUIRE_FALSE(conn.accounts().isEmpty());
    for (const QString& a : conn.accounts()) CHECK(a.startsWith("DU"));
    CHECK(conn.next_request_id() >= 0);
    conn.close();
}

// Hidden: places one real limit order on a paper account, rests it for two seconds, and cancels it. Run with
// SWA_IB_LIVE_PORT=<port> and "[.ib-live]" (the name below, to run only this). It refuses anything but a DU (paper)
// account and prints no account id. The order is one AAPL share at $1.00, far below the market, so it rests and
// cannot fill. Whatever happens, an order still resting when the test ends is cancelled again on the way out.
TEST_CASE("a real paper TWS takes a limit order, rests it two seconds, and cancels it", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    int order_id = -1;
    QHash<int, QString> status;  // order id -> the latest status TWS reported for it
    ErrorMsg rejection;          // the error TWS sent for our order, if any (202 is the cancel's)
    QObject::connect(&conn, &Connection::error_received, &conn, [&](const ErrorMsg& e) {
        if (order_id > 0 && e.id == order_id) rejection = e;
    });
    conn.on(msg_in::OrderStatus, [&](FieldReader& r) {
        OrderStatus s;
        if (decode_order_status(r, s)) status[s.order_id] = s.status;
    });
    conn.on(msg_in::OpenOrder, [&](FieldReader& r) {
        OpenOrder oo;
        if (decode_open_order(r, oo)) status[oo.order.order_id] = oo.state.status;
    });
    Connection::Options o;
    o.client_id = 95;
    conn.open("127.0.0.1", quint16(port), o);
    for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
    INFO("closed: " << why.toStdString());
    REQUIRE(is_ready);
    REQUIRE_FALSE(conn.accounts().isEmpty());
    const QString account = conn.accounts().first();
    REQUIRE(account.startsWith("DU"));  // paper only

    bool cancelled = false;
    struct CancelOnExit {  // declared after conn: runs before it closes
        Connection& conn;
        int& order_id;
        bool& cancelled;
        ~CancelOnExit() {
            if (order_id > 0 && !cancelled && conn.state() == Connection::State::Ready) {
                conn.send(encode_cancel_order(order_id));
                swa_test::spin(3000);
            }
        }
    } on_exit{conn, order_id, cancelled};

    OrderParams p;
    p.action = "BUY";
    p.quantity = 1;
    p.order_type = "LMT";
    p.lmt_price = 1.00;
    p.tif = "DAY";
    p.account = account;
    p.order_ref = "swa-live-test";
    p.transmit = true;
    p.outside_rth = false;
    Contract c;
    c.con_id = 0;
    c.symbol = "AAPL";
    c.local_symbol = "AAPL";
    c.sec_type = "STK";
    c.exchange = "SMART";
    c.primary_exchange = "NASDAQ";
    c.currency = "USD";

    order_id = conn.next_request_id();
    REQUIRE(order_id > 0);
    const auto placed = encode_place_order(order_id, c, p, false);
    REQUIRE(placed);
    REQUIRE(conn.send(*placed));
    auto settled = [&] {
        const QString st = status.value(order_id);
        return (!st.isEmpty() && st != "PendingSubmit" && st != "ApiPending") || rejection.id == order_id;
    };
    for (int i = 0; i < 150 && !settled(); ++i) swa_test::spin(100);
    INFO("status " << status.value(order_id).toStdString() << ", error " << rejection.code << " " << rejection.text.toStdString());
    REQUIRE((status.value(order_id) == "PreSubmitted" || status.value(order_id) == "Submitted"));

    swa_test::spin(2000);  // rests two seconds
    REQUIRE(conn.state() == Connection::State::Ready);
    REQUIRE(conn.send(encode_cancel_order(order_id)));
    auto done_cancelling = [&] {
        const QString st = status.value(order_id);
        return st == "Cancelled" || st == "ApiCancelled" || rejection.code == 202 || rejection.code == 161;
    };
    for (int i = 0; i < 100 && !done_cancelling(); ++i) swa_test::spin(100);
    swa_test::spin(500);
    INFO("after cancel: status " << status.value(order_id).toStdString() << ", last error " << rejection.code << " "
                                 << rejection.text.toStdString());
    const QString final_status = status.value(order_id);
    CHECK((final_status == "Cancelled" || final_status == "ApiCancelled"));
    CHECK(rejection.code != 161);  // "not in a cancellable state": TWS had already ended it
    cancelled = final_status == "Cancelled" || final_status == "ApiCancelled";
}

// Hidden: a bracket on a paper account (bracket plan B3). Run with SWA_IB_LIVE_PORT=<port> and the name below, in regular
// hours. DU accounts only; no account id is printed. One AAPL share: the entry a limit buy at $1.00 (far below the market,
// so it rests and its exits stay held), a take profit sell at $2.00, a stop loss sell at $0.50. It first writes the entry
// untransmitted and reports what TWS says about such an order, and whether the open orders list it (the B3 question:
// can reconcile find an untransmitted order?). Then the two children (only the stop transmitting), checks their parent
// and OCA group, modifies the stop, and cancels the entry, which must cancel all three. Everything is cancelled on exit.
TEST_CASE("a real paper TWS takes a bracket, holds its exits, modifies the stop, and cancels it whole", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    std::array<int, 3> ids{-1, -1, -1};
    QHash<int, QString> status, by_status, by_open;  // the latest from either; from orderStatus; from openOrder
    QHash<int, OrderInfo> open;
    QHash<int, ErrorMsg> errors;
    bool open_end = false;
    QObject::connect(&conn, &Connection::error_received, &conn, [&](const ErrorMsg& e) {
        if (e.id > 0) errors[e.id] = e;
    });
    conn.on(msg_in::OrderStatus, [&](FieldReader& r) {
        OrderStatus st;
        if (decode_order_status(r, st)) status[st.order_id] = by_status[st.order_id] = st.status;
    });
    conn.on(msg_in::OpenOrder, [&](FieldReader& r) {
        OpenOrder oo;
        if (decode_open_order(r, oo)) {
            status[oo.order.order_id] = by_open[oo.order.order_id] = oo.state.status;
            open[oo.order.order_id] = oo.order;
        }
    });
    conn.on(msg_in::OpenOrderEnd, [&](FieldReader& r) { open_end = decode_open_order_end(r); });
    Connection::Options o;
    o.client_id = 96;
    conn.open("127.0.0.1", quint16(port), o);
    for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
    INFO("closed: " << why.toStdString());
    REQUIRE(is_ready);
    const QString account = conn.accounts().value(0);
    REQUIRE(account.startsWith("DU"));  // paper only

    struct CancelOnExit {
        Connection& conn;
        std::array<int, 3>& ids;
        ~CancelOnExit() {
            if (conn.state() != Connection::State::Ready) return;
            for (int id : ids)
                if (id > 0) conn.send(encode_cancel_order(id));
            swa_test::spin(3000);
        }
    } on_exit{conn, ids};

    Contract c;
    c.symbol = c.local_symbol = "AAPL";
    c.sec_type = "STK";
    c.exchange = "SMART";
    c.primary_exchange = "NASDAQ";
    c.currency = "USD";
    auto params = [&](const char* action, const char* type, double lmt, double aux) {
        OrderParams p;
        p.action = action;
        p.quantity = 1;
        p.order_type = type;
        if (lmt > 0) p.lmt_price = lmt;
        if (aux > 0) p.aux_price = aux;
        p.tif = "DAY";
        p.account = account;
        return p;
    };
    const QString oca = "swa-live-bracket-" + QString::number(QDateTime::currentMSecsSinceEpoch());
    for (auto& id : ids) id = conn.next_request_id();
    REQUIRE(ids[0] > 0);
    REQUIRE(ids[2] > ids[0]);
    auto entry = params("BUY", "LMT", 1.00, 0);
    entry.order_ref = "swa-live-entry";
    entry.transmit = false;
    auto target = params("SELL", "LMT", 2.00, 0);
    target.order_ref = "swa-live-target";
    auto stop = params("SELL", "STP", 0, 0.50);
    stop.order_ref = "swa-live-stop";
    for (auto* p : {&target, &stop}) {
        p->parent_id = ids[0];
        p->oca_group = oca;
        p->oca_type = 2;
    }
    target.transmit = false;
    stop.transmit = true;

    // 1. The entry alone, untransmitted: what TWS says about it.
    REQUIRE(conn.send(*encode_place_order(ids[0], c, entry, false)));
    swa_test::spin(2000);
    const QString untransmitted_status = QString("orderStatus '%1', openOrder '%2'").arg(by_status.value(ids[0]), by_open.value(ids[0]));
    REQUIRE(conn.send(encode_req_all_open_orders()));
    for (int i = 0; i < 50 && !open_end; ++i) swa_test::spin(100);
    const bool listed = open.contains(ids[0]);
    std::printf("[bracket] untransmitted entry: %s, %s by reqAllOpenOrders, error %d %s\n",
                qPrintable(untransmitted_status), listed ? "listed" : "NOT listed", errors.value(ids[0]).code,
                qPrintable(errors.value(ids[0]).text));

    // 2. The children; the stop's write transmits the group.
    REQUIRE(conn.send(*encode_place_order(ids[1], c, target, false)));
    REQUIRE(conn.send(*encode_place_order(ids[2], c, stop, false)));
    auto settled = [&](int id) {
        const QString st = status.value(id);
        return (!st.isEmpty() && st != "PendingSubmit" && st != "ApiPending") || errors.contains(id);
    };
    for (int i = 0; i < 150 && !(settled(ids[0]) && settled(ids[1]) && settled(ids[2])); ++i) swa_test::spin(100);
    swa_test::spin(1000);
    for (int k = 0; k < 3; ++k)
        std::printf("[bracket] leg %d: status '%s', parent %d, oca %s, error %d %s\n", k, qPrintable(status.value(ids[k])),
                    open.value(ids[k]).parent_id, open.value(ids[k]).oca_group == oca ? "ours" : qPrintable(open.value(ids[k]).oca_group),
                    errors.value(ids[k]).code, qPrintable(errors.value(ids[k]).text));
    CHECK((status.value(ids[0]) == "Submitted" || status.value(ids[0]) == "PreSubmitted"));
    CHECK(status.value(ids[1]) == "PreSubmitted");  // held until the entry fills
    CHECK(status.value(ids[2]) == "PreSubmitted");
    CHECK(open.value(ids[1]).parent_id == ids[0]);
    CHECK(open.value(ids[2]).parent_id == ids[0]);

    // 3. Modify the stop: re-sent with its id, its parent and the OCA group TWS reports for it, as the router does. IB may
    //    name the group itself: the B9 spike saw it do so for an option bracket's children, and refuse a modify that
    //    re-sent the app's name (10326, "OCA group revision is not allowed").
    std::printf("[bracket] the children's OCA group as TWS reports it: %s\n", open.value(ids[2]).oca_group == oca ? "the app's" : "IB's own");
    stop.oca_group = open.value(ids[2]).oca_group;
    stop.aux_price = 0.55;
    REQUIRE(conn.send(*encode_place_order(ids[2], c, stop, false)));
    for (int i = 0; i < 50 && !(open.value(ids[2]).aux_price && std::abs(*open.value(ids[2]).aux_price - 0.55) < 1e-6); ++i)
        swa_test::spin(100);
    CHECK(open.value(ids[2]).aux_price.value_or(0) == Catch::Approx(0.55));
    CHECK(open.value(ids[2]).parent_id == ids[0]);

    // 4. Cancel the entry: TWS cancels the children with it.
    REQUIRE(conn.send(encode_cancel_order(ids[0])));
    auto ended = [&](int id) { return status.value(id) == "Cancelled" || status.value(id) == "ApiCancelled" || errors.value(id).code == 202; };
    for (int i = 0; i < 100 && !(ended(ids[0]) && ended(ids[1]) && ended(ids[2])); ++i) swa_test::spin(100);
    for (int k = 0; k < 3; ++k) std::printf("[bracket] after the entry's cancel, leg %d: '%s'\n", k, qPrintable(status.value(ids[k])));
    CHECK(ended(ids[0]));
    CHECK(ended(ids[1]));
    CHECK(ended(ids[2]));
}

// Hidden: the bracket plan's B9 spike, on a paper account. Run with SWA_IB_LIVE_PORT=<port> and the name below; any day
// answers 1 to 4 (outside regular hours IB holds the orders), 5 is best in regular hours. DU accounts only; no account id
// is printed. It places, reads back and cancels option brackets that can't fill: the entry buys one deep in-the-money
// call (the strike about 10% under the underlying's last close, the first expiry a week or more out) at $0.05, so it
// rests and its exits stay held. The exits are option orders with a price condition on the underlying, far from its
// price (+50% and -50%). It answers, for decision 0018:
//   1. Does IB accept a price condition on an attached child, and do the children stay one OCA group?
//   2. Are the conditions read back as sent? (The connection closes on a frame it can't read: a clean run checks the
//      layout.)
//   3. Can a held child's condition be moved (the stop's level dragged on the chart)?
//   4. Market exits on IB's default trigger; a limit exit, the last-price and midpoint triggers, outside regular hours.
//   5. Market data: whether the account has real-time data for the underlying, and, with SWA_IB_SPIKE_NODATA=<US stock
//      symbol>, the same exits watching a stock the account has no real-time data for: refused, or accepted?
// SWA_IB_SPIKE_UNDERLYING picks the underlying (default SPY). Everything still open is cancelled on exit.
TEST_CASE("a real paper TWS takes an option bracket whose exits wait for the underlying's price", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    const QString und_symbol = qEnvironmentVariable("SWA_IB_SPIKE_UNDERLYING", "SPY");
    const QString nodata_symbol = qEnvironmentVariable("SWA_IB_SPIKE_NODATA");
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    QHash<int, QList<ContractDetails>> details;
    QSet<int> details_end, opt_end;
    QHash<int, QList<OptionParams>> opt_params;
    QHash<int, double> last_close;
    QHash<int, int> price_ticks, md_type;
    QHash<int, QList<ErrorMsg>> errors;  // by id, warnings included
    QHash<int, QString> status;
    QHash<int, OrderInfo> open;
    QObject::connect(&conn, &Connection::error_received, &conn, [&](const ErrorMsg& e) {
        if (e.id > 0) errors[e.id].push_back(e);
    });
    conn.on(msg_in::ContractData, [&](FieldReader& r) {
        ContractDetails d;
        if (decode_contract_data(r, d)) details[d.req_id].push_back(d);
    });
    conn.on(msg_in::ContractDataEnd, [&](FieldReader& r) {
        int id = 0;
        if (decode_contract_data_end(r, id)) details_end.insert(id);
    });
    conn.on(msg_in::SecDefOptParam, [&](FieldReader& r) {
        OptionParams p;
        if (decode_sec_def_opt_param(r, p)) opt_params[p.req_id].push_back(p);
    });
    conn.on(msg_in::SecDefOptParamEnd, [&](FieldReader& r) {
        int id = 0;
        if (decode_sec_def_opt_param_end(r, id)) opt_end.insert(id);
    });
    conn.on(msg_in::HistoricalData, [&](FieldReader& r) {
        HistoricalData h;
        if (decode_historical_data(r, h) && !h.bars.isEmpty()) last_close[h.req_id] = h.bars.back().close;
    });
    conn.on(msg_in::TickPrice, [&](FieldReader& r) {
        TickPrice t;
        if (decode_tick_price(r, t) && t.price > 0) ++price_ticks[t.req_id];
    });
    conn.on(msg_in::MarketDataType, [&](FieldReader& r) {
        MarketDataType m;
        if (decode_market_data_type(r, m)) md_type[m.req_id] = m.type;
    });
    conn.on(msg_in::OrderStatus, [&](FieldReader& r) {
        OrderStatus st;
        if (decode_order_status(r, st)) status[st.order_id] = st.status;
    });
    conn.on(msg_in::OpenOrder, [&](FieldReader& r) {
        OpenOrder oo;
        if (decode_open_order(r, oo)) {
            status[oo.order.order_id] = oo.state.status;
            open[oo.order.order_id] = oo.order;
        }
    });
    Connection::Options o;
    o.client_id = 97;
    conn.open("127.0.0.1", quint16(port), o);
    for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
    INFO("closed: " << why.toStdString());
    REQUIRE(is_ready);
    const QString account = conn.accounts().value(0);
    REQUIRE(account.startsWith("DU"));  // paper only

    std::vector<int> placed;  // every order id sent, for the cancel on exit
    struct CancelOnExit {     // declared after conn: runs before it closes
        Connection& conn;
        std::vector<int>& ids;
        QHash<int, QString>& status;
        quint16 port;
        ~CancelOnExit() {
            QList<int> left;
            for (int id : ids) {
                const QString st = status.value(id);
                if (st != "Cancelled" && st != "ApiCancelled" && st != "Filled") left << id;
            }
            if (left.isEmpty()) return;
            QStringList named;
            for (int id : left) named << QString::number(id);
            // The connection may have closed (on a frame it couldn't read, the very thing the spike probes): the orders are
            // this client's, so a new connection as the same client cancels them.
            Connection again;
            Connection* c = &conn;
            if (conn.state() != Connection::State::Ready) {
                bool ready = false;
                QObject::connect(&again, &Connection::ready, &again, [&] { ready = true; });
                Connection::Options o;
                o.client_id = 97;
                again.open("127.0.0.1", port, o);
                for (int i = 0; i < 100 && !ready; ++i) swa_test::spin(100);
                if (!ready) {
                    std::printf("[spike] couldn't reconnect: cancel these orders in TWS (client 97): %s\n", qPrintable(named.join(", ")));
                    return;
                }
                c = &again;
            }
            for (int id : left) c->send(encode_cancel_order(id));
            swa_test::spin(3000);
            std::printf("[spike] cancelled on exit: %s (check TWS if any is still open)\n", qPrintable(named.join(", ")));
            if (c == &again) again.close();
        }
    } on_exit{conn, placed, status, quint16(port)};

    auto wait_for = [&](const std::function<bool()>& done, int ms) {
        for (int i = 0; i < ms / 100 && !done() && why.isEmpty(); ++i) swa_test::spin(100);
    };
    auto codes = [&](int id) {
        QStringList out;
        for (const ErrorMsg& e : errors.value(id)) out << QString("%1 %2").arg(e.code).arg(e.text);
        return out.isEmpty() ? QString("none") : out.join(" | ");
    };
    auto resolve = [&](const Contract& c) {
        const int id = conn.next_request_id();
        conn.send(encode_req_contract_data(id, c));
        wait_for([&] { return details_end.contains(id) || errors.contains(id); }, 15000);
        if (!details.contains(id)) std::printf("[spike] no contract for %s %s: errors: %s\n", qPrintable(c.symbol), qPrintable(c.sec_type), qPrintable(codes(id)));
        return details.value(id);
    };
    auto stock = [](const QString& symbol) {
        Contract c;
        c.symbol = symbol;
        c.sec_type = "STK";
        c.exchange = "SMART";
        c.currency = "USD";
        return c;
    };
    int hist_id = 0;  // the last history request, for its errors
    auto close_of = [&](const Contract& c) {
        const int id = hist_id = conn.next_request_id();
        conn.send(encode_req_historical_data(id, c, "", "5 D", "1 day", "TRADES", true, 2, false));
        wait_for([&] { return last_close.contains(id) || errors.contains(id); }, 20000);
        return last_close.value(id);
    };
    // Real-time data: ask for type 1 only, so a stock without a subscription answers with an error, not delayed data.
    auto realtime = [&](const Contract& c) {
        conn.send(encode_req_market_data_type(1));
        const int id = conn.next_request_id();
        conn.send(encode_req_mkt_data(id, c, "", false));
        wait_for([&] { return price_ticks.value(id) > 0 && md_type.contains(id); }, 5000);
        swa_test::spin(1000);
        conn.send(encode_cancel_mkt_data(id));
        static const QSet<int> no_data{354, 10089, 10090, 10091, 10167, 10168, 10186, 10197};
        bool refused = false;
        for (const ErrorMsg& e : errors.value(id)) refused = refused || no_data.contains(e.code);
        const QString text = QString("market data type %1, %2 price ticks, errors: %3").arg(md_type.value(id)).arg(price_ticks.value(id)).arg(codes(id));
        return std::make_pair(!refused && price_ticks.value(id) > 0, text);
    };

    // The underlying, its last close and whether the account sees it live.
    const auto und_list = resolve(stock(und_symbol));
    INFO("underlying " << und_symbol.toStdString() << ": " << und_list.size() << " match(es)");
    REQUIRE_FALSE(und_list.isEmpty());
    Contract und = und_list[0].contract;
    und.exchange = "SMART";
    const double close = close_of(und);
    REQUIRE(close > 0);
    const auto [und_live, und_md] = realtime(und);
    std::printf("[spike] underlying %s: con id %lld, last close %.2f; real-time data %s (%s)\n", qPrintable(und_symbol),
                (long long)und.con_id, close, und_live ? "yes" : "NO", qPrintable(und_md));

    // The option: a deep in-the-money call, the first expiry a week or more out.
    const int pid = conn.next_request_id();
    conn.send(encode_req_sec_def_opt_params(pid, und.symbol, "", "STK", und.con_id));
    wait_for([&] { return opt_end.contains(pid); }, 15000);
    OptionParams chain;
    for (const OptionParams& p : opt_params.value(pid))
        if (p.exchange == "SMART" && p.trading_class == und.symbol) chain = p;
    REQUIRE_FALSE(chain.expirations.isEmpty());
    QStringList exps = chain.expirations;
    exps.sort();
    const QString week_out = QDate::currentDate().addDays(7).toString("yyyyMMdd");
    QString expiry;
    for (const QString& e : exps)
        if (e >= week_out) {
            expiry = e;
            break;
        }
    REQUIRE_FALSE(expiry.isEmpty());
    // Every call of that expiry (the chain's strikes are those of all expiries), then the highest strike 10% or more under
    // the close.
    Contract want;
    want.symbol = und.symbol;
    want.sec_type = "OPT";
    want.last_trade_or_month = expiry;
    want.right = "C";
    want.exchange = "SMART";
    want.currency = "USD";
    want.trading_class = chain.trading_class;
    const auto calls = resolve(want);
    INFO("calls of " << expiry.toStdString() << ": " << calls.size());
    REQUIRE_FALSE(calls.isEmpty());
    double strike = 0;
    Contract opt;
    double min_tick = 0;
    for (const ContractDetails& d : calls)
        if (d.contract.strike <= close * 0.9 && d.contract.strike > strike) {
            strike = d.contract.strike;
            opt = d.contract;
            min_tick = d.min_tick;
        }
    REQUIRE(strike > 0);
    opt.exchange = "SMART";
    std::printf("[spike] option: %s %s %.2f C (of %d calls), con id %lld, min tick %g\n", qPrintable(opt.symbol), qPrintable(expiry),
                strike, int(calls.size()), (long long)opt.con_id, min_tick);

    auto params = [&](const char* action, const char* type, double lmt) {
        OrderParams p;
        p.action = action;
        p.quantity = 1;
        p.order_type = type;
        if (lmt > 0) p.lmt_price = lmt;
        p.tif = "DAY";
        p.account = account;
        return p;
    };
    auto condition = [](qint64 con_id, bool more, double price, int method) {
        PriceCondition c;
        c.is_more = more;
        c.price = std::round(price * 100) / 100;
        c.con_id = con_id;
        c.exchange = "SMART";
        c.trigger_method = method;
        return c;
    };
    auto describe = [](const OrderInfo& oi) {
        QStringList cs;
        for (const PriceCondition& c : oi.price_conditions)
            cs << QString("%1 %2 %3 con %4 on %5 method %6")
                      .arg(QString(c.or_next ? "or" : "and"), QString(c.is_more ? ">=" : "<="))
                      .arg(c.price)
                      .arg(c.con_id)
                      .arg(c.exchange)
                      .arg(c.trigger_method);
        return QString("%1, %2 condition(s) [%3]%4, ignoreRth %5, cancelOrder %6")
            .arg(oi.order_type)
            .arg(oi.price_conditions.size())
            .arg(cs.join("; "))
            .arg(QString(oi.conditions_unread ? " UNREAD" : ""))
            .arg(int(oi.conditions_ignore_rth))
            .arg(int(oi.conditions_cancel_order));
    };
    auto ended = [&](int id) {
        const QString st = status.value(id);
        return st == "Cancelled" || st == "ApiCancelled";
    };

    // One bracket: placed, read back, optionally its stop's condition moved, then cancelled through its entry.
    struct Run {
        const char* name;
        qint64 watch;
        double watch_close;
        const char* target_type;
        int target_method, stop_method;
        bool ignore_rth, move_stop;
    };
    auto run = [&](const Run& s) {
        std::array<int, 3> ids{};
        for (auto& id : ids) {
            id = conn.next_request_id();
            placed.push_back(id);
        }
        const QString oca = QString("swa-spike-%1-%2").arg(s.name).arg(QDateTime::currentMSecsSinceEpoch());
        auto entry = params("BUY", "LMT", 0.05);
        entry.order_ref = "swa-spike-entry";
        entry.transmit = false;
        const double intrinsic = std::max(0.05, std::round((close - strike) * 20) / 20);
        auto target = params("SELL", s.target_type, QByteArray(s.target_type) == "LMT" ? intrinsic : 0);
        target.order_ref = "swa-spike-target";
        target.conditions = {condition(s.watch, true, s.watch_close * 1.5, s.target_method)};
        auto stop = params("SELL", "MKT", 0);
        stop.order_ref = "swa-spike-stop";
        stop.conditions = {condition(s.watch, false, s.watch_close * 0.5, s.stop_method)};
        for (auto* p : {&target, &stop}) {
            p->parent_id = ids[0];
            p->oca_group = oca;
            p->oca_type = 2;
            p->conditions_ignore_rth = s.ignore_rth;
        }
        target.transmit = false;
        stop.transmit = true;
        REQUIRE(conn.send(*encode_place_order(ids[0], opt, entry, false)));
        REQUIRE(conn.send(*encode_place_order(ids[1], opt, target, false)));
        REQUIRE(conn.send(*encode_place_order(ids[2], opt, stop, false)));
        auto settled = [&](int id) {
            const QString st = status.value(id);
            return (!st.isEmpty() && st != "PendingSubmit" && st != "ApiPending") || ended(id);
        };
        wait_for([&] { return (settled(ids[0]) && settled(ids[1]) && settled(ids[2]) && open.contains(ids[2])); }, 15000);
        swa_test::spin(1500);
        INFO("closed: " << why.toStdString());
        REQUIRE(why.isEmpty());  // the connection read every openOrder frame, conditions included
        const char* leg[] = {"entry", "target", "stop"};
        for (int k = 0; k < 3; ++k)
            std::printf("[spike] %s, %s: status '%s', parent %s, oca %s, %s; errors: %s\n", s.name, leg[k], qPrintable(status.value(ids[k])),
                        k == 0 ? "-" : (open.value(ids[k]).parent_id == ids[0] ? "the entry" : "OTHER"),
                        k == 0 ? "-" : (open.value(ids[k]).oca_group == oca ? "ours" : qPrintable("IB's '" + open.value(ids[k]).oca_group + "'")),
                        qPrintable(describe(open.value(ids[k]))), qPrintable(codes(ids[k])));
        CHECK((status.value(ids[0]) == "Submitted" || status.value(ids[0]) == "PreSubmitted"));
        for (int k = 1; k < 3; ++k) {
            CHECK(status.value(ids[k]) == "PreSubmitted");  // held until the entry fills
            CHECK(open.value(ids[k]).parent_id == ids[0]);
            CHECK_FALSE(open.value(ids[k]).oca_group.isEmpty());  // IB may name the group itself: one group, whatever its name
            CHECK(open.value(ids[k]).conditions_ignore_rth == s.ignore_rth);
            CHECK_FALSE(open.value(ids[k]).conditions_cancel_order);
            CHECK_FALSE(open.value(ids[k]).conditions_unread);
        }
        CHECK(open.value(ids[1]).oca_group == open.value(ids[2]).oca_group);
        CHECK(open.value(ids[1]).price_conditions == target.conditions);
        CHECK(open.value(ids[2]).price_conditions == stop.conditions);

        if (s.move_stop) {
            // As the router modifies a bracket's exit: with the parent and OCA group TWS reported for it.
            const QString ib_oca = open.value(ids[2]).oca_group;
            stop.oca_group = ib_oca;
            stop.conditions[0].price = std::round(s.watch_close * 0.55 * 100) / 100;
            REQUIRE(conn.send(*encode_place_order(ids[2], opt, stop, false)));
            wait_for([&] {
                const auto pc = open.value(ids[2]).price_conditions;
                return !pc.isEmpty() && std::abs(pc[0].price - stop.conditions[0].price) < 1e-6;
            }, 10000);
            swa_test::spin(1000);
            std::printf("[spike] %s, the stop's condition moved to %.2f: status '%s', parent %s, oca %s, %s; errors: %s\n", s.name,
                        stop.conditions[0].price, qPrintable(status.value(ids[2])),
                        open.value(ids[2]).parent_id == ids[0] ? "the entry" : "OTHER", open.value(ids[2]).oca_group == ib_oca ? "unchanged" : "CHANGED",
                        qPrintable(describe(open.value(ids[2]))), qPrintable(codes(ids[2])));
            CHECK(open.value(ids[2]).price_conditions == stop.conditions);
            CHECK(open.value(ids[2]).parent_id == ids[0]);
            CHECK(open.value(ids[2]).oca_group == ib_oca);
            CHECK(status.value(ids[2]) == "PreSubmitted");
            bool refused = false;
            for (const ErrorMsg& e : errors.value(ids[2])) refused = refused || e.code == 10326;
            CHECK_FALSE(refused);
        }

        REQUIRE(conn.send(encode_cancel_order(ids[0])));
        wait_for([&] { return ended(ids[0]) && ended(ids[1]) && ended(ids[2]); }, 10000);
        for (int k = 0; k < 3; ++k) std::printf("[spike] %s, after the entry's cancel, %s: '%s'\n", s.name, leg[k], qPrintable(status.value(ids[k])));
        CHECK(ended(ids[0]));
        CHECK(ended(ids[1]));
        CHECK(ended(ids[2]));
    };

    run({"market", und.con_id, close, "MKT", 0, 0, false, true});
    run({"limit-last-mid", und.con_id, close, "LMT", 2, 8, true, false});

    if (!nodata_symbol.isEmpty()) {
        const auto nd_list = resolve(stock(nodata_symbol));
        REQUIRE_FALSE(nd_list.isEmpty());
        Contract nd = nd_list[0].contract;
        nd.exchange = "SMART";
        double nd_close = close_of(nd);
        if (nd_close <= 0) {
            // No history either: a nominal base. The exits are held until the entry fills, which it can't.
            std::printf("[spike] no-data stock %s: no daily bars (%s); conditions set from a nominal $100\n", qPrintable(nodata_symbol),
                        qPrintable(codes(hist_id)));
            nd_close = 100;
        }
        const auto [nd_live, nd_md] = realtime(nd);
        std::printf("[spike] no-data stock %s: con id %lld, last close %.2f; real-time data %s (%s)\n", qPrintable(nodata_symbol),
                    (long long)nd.con_id, nd_close, nd_live ? "yes" : "NO", qPrintable(nd_md));
        run({"no-data", nd.con_id, nd_close, "MKT", 0, 0, false, false});
    }
    conn.close();
}

// Hidden: the Quick Trade TP / SL plan's QB1 spike (decision 0020), on a paper account. Run with SWA_IB_LIVE_PORT=<port>
// and this name only (never the whole hidden tag), in regular hours. DU accounts only; no account id is printed. It answers:
//   1. Does IB take a STP child and a STP LMT child on an option, attached to a limit parent in one OCA group, read back
//      as sent; and can the held stop be modified? Each on a deep in-the-money call (as B9's spike) bought at $0.05, so
//      the parent rests and the children stay held. What IB reports for the stop's trigger method and the OCA type.
//   2. A reconnect while they are held: does the same client read all three back, with the parent and the group?
//   3. A sell with no position, far above the market (an exit that would open a short): accepted or refused?
//   4. A market parent on a cheap call, once with each stop type: do the children activate on the fill; is the stop held
//      at IB or simulated by it (its status and why-held); can the active stop be modified? Then, with the STP: the target
//      cancelled (does the stop stay?), then the stop moved above the market so it triggers and fills; with the STP LMT:
//      the target moved through the bid so it fills (does the group cancel the stop?).
//   5. The quantities IB reports at each step. Quantity 1, so partial fills can't happen here: they stay open in 0020.
// It ends by cancelling every order it placed and selling any position it bought, then checks that neither is left; if
// it can't, it says what is left. SWA_IB_SPIKE_UNDERLYING picks the underlying (default SPY).
TEST_CASE("a real paper TWS takes an option bracket with exits on its own price", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    const QString und_symbol = qEnvironmentVariable("SWA_IB_SPIKE_UNDERLYING", "SPY");
    constexpr int kClient = 94;
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    QString account;
    QHash<int, QList<ContractDetails>> details;
    QSet<int> details_end, opt_end;
    QHash<int, QList<OptionParams>> opt_params;
    QHash<int, double> last_close, bid, ask;
    QHash<int, int> md_type;
    QHash<int, QList<ErrorMsg>> errors;  // by id, warnings included
    QHash<int, QString> status;
    QHash<int, OrderStatus> order_status;
    QHash<int, OrderInfo> open;
    QHash<qint64, double> positions;  // con id -> quantity, this account, from the last reqPositions
    bool positions_end = false, open_end = false;
    std::vector<int> placed;            // every order id sent
    QHash<qint64, Contract> traded;     // every contract a market parent bought, by con id
    QHash<qint64, double> baseline;     // what the account held of it before
    QObject::connect(&conn, &Connection::error_received, &conn, [&](const ErrorMsg& e) {
        if (e.id > 0) errors[e.id].push_back(e);
    });
    conn.on(msg_in::ContractData, [&](FieldReader& r) {
        ContractDetails d;
        if (decode_contract_data(r, d)) details[d.req_id].push_back(d);
    });
    conn.on(msg_in::ContractDataEnd, [&](FieldReader& r) {
        int id = 0;
        if (decode_contract_data_end(r, id)) details_end.insert(id);
    });
    conn.on(msg_in::SecDefOptParam, [&](FieldReader& r) {
        OptionParams p;
        if (decode_sec_def_opt_param(r, p)) opt_params[p.req_id].push_back(p);
    });
    conn.on(msg_in::SecDefOptParamEnd, [&](FieldReader& r) {
        int id = 0;
        if (decode_sec_def_opt_param_end(r, id)) opt_end.insert(id);
    });
    conn.on(msg_in::HistoricalData, [&](FieldReader& r) {
        HistoricalData h;
        if (decode_historical_data(r, h) && !h.bars.isEmpty()) last_close[h.req_id] = h.bars.back().close;
    });
    conn.on(msg_in::TickPrice, [&](FieldReader& r) {
        TickPrice t;
        if (!decode_tick_price(r, t) || !(t.price > 0)) return;
        if (t.tick_type == 1 || t.tick_type == 66) bid[t.req_id] = t.price;  // bid, delayed bid
        if (t.tick_type == 2 || t.tick_type == 67) ask[t.req_id] = t.price;  // ask, delayed ask
    });
    conn.on(msg_in::MarketDataType, [&](FieldReader& r) {
        MarketDataType m;
        if (decode_market_data_type(r, m)) md_type[m.req_id] = m.type;
    });
    conn.on(msg_in::OrderStatus, [&](FieldReader& r) {
        OrderStatus st;
        if (decode_order_status(r, st)) {
            status[st.order_id] = st.status;
            order_status[st.order_id] = st;
        }
    });
    conn.on(msg_in::OpenOrder, [&](FieldReader& r) {
        OpenOrder oo;
        if (decode_open_order(r, oo)) {
            status[oo.order.order_id] = oo.state.status;
            open[oo.order.order_id] = oo.order;
        }
    });
    conn.on(msg_in::OpenOrderEnd, [&](FieldReader& r) { open_end = decode_open_order_end(r); });
    conn.on(msg_in::Position, [&](FieldReader& r) {
        Position p;
        if (decode_position(r, p) && p.account == account) positions[p.contract.con_id] = p.quantity;
    });
    conn.on(msg_in::PositionEnd, [&](FieldReader& r) { positions_end = decode_position_end(r); });

    auto connect_once = [&] {
        is_ready = false;
        why.clear();
        Connection::Options o;
        o.client_id = kClient;
        conn.open("127.0.0.1", quint16(port), o);
        for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
        return is_ready;
    };
    const bool connected = connect_once();
    INFO("closed: " << why.toStdString());
    REQUIRE(connected);
    account = conn.accounts().value(0);
    REQUIRE(account.startsWith("DU"));  // paper only

    // The cleanup: every order still open is cancelled and every position a market parent bought is sold, on a connection
    // opened again if it closed. It uses only what is declared above, so it can run from the destructor below.
    auto ended_status = [](const QString& st) {
        return st == "Cancelled" || st == "ApiCancelled" || st == "Filled" || st == "Inactive";
    };
    std::function<bool(bool)> clean_up = [&](bool report) -> bool {
        if (conn.state() != Connection::State::Ready) {
            is_ready = false;
            Connection::Options o;
            o.client_id = kClient;
            conn.open("127.0.0.1", quint16(port), o);
            for (int i = 0; i < 100 && !is_ready; ++i) swa_test::spin(100);
            if (!is_ready) {
                std::printf("[qb1] couldn't reconnect: check TWS (client %d) for open orders and option positions\n", kClient);
                return false;
            }
        }
        QStringList cancelled;
        for (int id : placed)
            if (!ended_status(status.value(id))) {
                conn.send(encode_cancel_order(id));
                cancelled << QString::number(id);
            }
        if (!cancelled.isEmpty()) swa_test::spin(3000);
        auto read_positions = [&] {
            positions.clear();
            positions_end = false;
            conn.send(encode_req_positions());
            for (int i = 0; i < 100 && !positions_end; ++i) swa_test::spin(100);
            conn.send(encode_cancel_positions());
            return positions_end;
        };
        QStringList sold;
        if (!traded.isEmpty() && read_positions()) {
            for (auto it = traded.cbegin(); it != traded.cend(); ++it) {
                const double extra = positions.value(it.key()) - baseline.value(it.key());
                if (std::abs(extra) < 1e-9) continue;
                OrderParams p;
                p.action = extra > 0 ? "SELL" : "BUY";
                p.quantity = std::abs(extra);
                p.order_type = "MKT";
                p.tif = "DAY";
                p.account = account;
                p.order_ref = "swa-qb1-cleanup";
                const int id = conn.next_request_id();
                placed.push_back(id);
                conn.send(*encode_place_order(id, it.value(), p, false));
                sold << QString("%1 %2 of con %3").arg(p.action).arg(p.quantity).arg(it.key());
                for (int i = 0; i < 200 && status.value(id) != "Filled" && !errors.contains(id); ++i) swa_test::spin(100);
            }
        }
        bool clean = true;
        QStringList left;
        for (int id : placed)
            if (!ended_status(status.value(id))) left << QString("order %1 '%2'").arg(id).arg(status.value(id));
        if (!traded.isEmpty()) {
            if (!read_positions()) left << "positions not read";
            else
                for (auto it = traded.cbegin(); it != traded.cend(); ++it)
                    if (std::abs(positions.value(it.key()) - baseline.value(it.key())) > 1e-9)
                        left << QString("con %1 position %2").arg(it.key()).arg(positions.value(it.key()));
        }
        clean = left.isEmpty();
        if (report || !clean)
            std::printf("[qb1] cleanup: cancelled %s; closed %s; %s\n", cancelled.isEmpty() ? "none" : qPrintable(cancelled.join(", ")),
                        sold.isEmpty() ? "none" : qPrintable(sold.join(", ")),
                        clean ? "nothing left" : qPrintable("LEFT, close it in TWS: " + left.join("; ")));
        return clean;
    };
    bool cleaned = false;
    struct Finally {  // declared after everything clean_up uses: runs first
        std::function<bool(bool)>& f;
        bool& done;
        ~Finally() {
            if (!done) f(true);
        }
    } finally{clean_up, cleaned};

    auto wait_for = [&](const std::function<bool()>& done, int ms) {
        for (int i = 0; i < ms / 100 && !done() && why.isEmpty(); ++i) swa_test::spin(100);
    };
    auto codes = [&](int id) {
        QStringList out;
        for (const ErrorMsg& e : errors.value(id)) out << QString("%1 %2").arg(e.code).arg(e.text);
        return out.isEmpty() ? QString("none") : out.join(" | ");
    };
    auto quantities = [&](int id) {
        const OrderStatus st = order_status.value(id);
        return QString("filled %1, remaining %2").arg(st.filled).arg(st.remaining);
    };
    auto resolve = [&](const Contract& c) {
        const int id = conn.next_request_id();
        conn.send(encode_req_contract_data(id, c));
        wait_for([&] { return details_end.contains(id) || errors.contains(id); }, 15000);
        return details.value(id);
    };
    auto round5 = [](double x) { return std::max(0.05, std::round(x * 20) / 20); };  // a multiple of $0.05 is on every option ladder
    auto floor5 = [](double x) { return std::max(0.05, std::floor(x * 20 + 1e-9) / 20); };
    auto params = [&](const char* action, const char* type, std::optional<double> lmt, std::optional<double> aux) {
        OrderParams p;
        p.action = action;
        p.quantity = 1;
        p.order_type = type;
        p.lmt_price = lmt;
        p.aux_price = aux;
        p.tif = "DAY";
        p.account = account;
        return p;
    };
    auto settled = [&](int id) {
        const QString st = status.value(id);
        return (!st.isEmpty() && st != "PendingSubmit" && st != "ApiPending") || errors.contains(id);
    };
    auto cancelled_st = [&](int id) {
        const QString st = status.value(id);
        return st == "Cancelled" || st == "ApiCancelled";
    };
    auto describe = [&](int id) {
        const OrderInfo oi = open.value(id);
        return QString("status '%1', %2, type %3, lmt %4, aux %5, trigger method %6, oca type %7, parent %8, outsideRth %9")
            .arg(status.value(id), quantities(id), oi.order_type)
            .arg(oi.lmt_price ? QString::number(*oi.lmt_price) : QString("-"))
            .arg(oi.aux_price ? QString::number(*oi.aux_price) : QString("-"))
            .arg(oi.trigger_method)
            .arg(oi.oca_type)
            .arg(oi.parent_id)
            .arg(int(oi.outside_rth));
    };
    auto send_bracket = [&](const Contract& c, std::array<int, 3>& ids, OrderParams& entry, OrderParams& target, OrderParams& stop,
                            const QString& oca) {
        for (auto& id : ids) {
            id = conn.next_request_id();
            placed.push_back(id);
        }
        entry.transmit = false;
        for (auto* p : {&target, &stop}) {
            p->parent_id = ids[0];
            p->oca_group = oca;
            p->oca_type = 2;
        }
        target.transmit = false;
        stop.transmit = true;
        REQUIRE(conn.send(*encode_place_order(ids[0], c, entry, false)));
        REQUIRE(conn.send(*encode_place_order(ids[1], c, target, false)));
        REQUIRE(conn.send(*encode_place_order(ids[2], c, stop, false)));
        wait_for([&] { return settled(ids[0]) && settled(ids[1]) && settled(ids[2]) && open.contains(ids[2]); }, 15000);
        swa_test::spin(1500);
    };
    // A modify, as the router sends one: the order again, with its id, its parent and the OCA group TWS reports for it.
    auto modify = [&](const Contract& c, int id, OrderParams& p) {
        p.oca_group = open.value(id).oca_group;
        p.transmit = true;
        REQUIRE(conn.send(*encode_place_order(id, c, p, false)));
    };
    const char* leg[] = {"entry", "target", "stop"};

    // ---- the underlying, the chain, a deep in-the-money call (it rests) and a cheap call (it fills)
    Contract want_und;
    want_und.symbol = und_symbol;
    want_und.sec_type = "STK";
    want_und.exchange = "SMART";
    want_und.currency = "USD";
    const auto und_list = resolve(want_und);
    REQUIRE_FALSE(und_list.isEmpty());
    Contract und = und_list[0].contract;
    und.exchange = "SMART";
    const int hist = conn.next_request_id();
    conn.send(encode_req_historical_data(hist, und, "", "5 D", "1 day", "TRADES", true, 2, false));
    wait_for([&] { return last_close.contains(hist) || errors.contains(hist); }, 20000);
    const double close = last_close.value(hist);
    REQUIRE(close > 0);
    const int pid = conn.next_request_id();
    conn.send(encode_req_sec_def_opt_params(pid, und.symbol, "", "STK", und.con_id));
    wait_for([&] { return opt_end.contains(pid); }, 15000);
    OptionParams chain;
    for (const OptionParams& p : opt_params.value(pid))
        if (p.exchange == "SMART" && p.trading_class == und.symbol) chain = p;
    REQUIRE_FALSE(chain.expirations.isEmpty());
    QStringList exps = chain.expirations;
    exps.sort();
    const QString week_out = QDate::currentDate().addDays(7).toString("yyyyMMdd");
    QString expiry;
    for (const QString& e : exps)
        if (e >= week_out) {
            expiry = e;
            break;
        }
    REQUIRE_FALSE(expiry.isEmpty());
    Contract want;
    want.symbol = und.symbol;
    want.sec_type = "OPT";
    want.last_trade_or_month = expiry;
    want.right = "C";
    want.exchange = "SMART";
    want.currency = "USD";
    want.trading_class = chain.trading_class;
    auto calls = resolve(want);
    REQUIRE_FALSE(calls.isEmpty());
    std::sort(calls.begin(), calls.end(), [](const ContractDetails& a, const ContractDetails& b) { return a.contract.strike < b.contract.strike; });
    Contract deep;
    for (const ContractDetails& d : calls)
        if (d.contract.strike <= close * 0.9) deep = d.contract;
    REQUIRE(deep.strike > 0);
    deep.exchange = "SMART";
    const double intrinsic = close - deep.strike;
    std::printf("[qb1] %s %s: resting runs on the %.2f call (con %lld)\n", qPrintable(und.symbol), qPrintable(expiry), deep.strike,
                (long long)deep.con_id);

    // ---- 1 and 2: held children of each stop type on a parent that rests
    auto resting = [&](const char* name, const char* stop_type, bool reconnect) {
        std::array<int, 3> ids{};
        const QString oca = QString("swa-qb1-%1-%2").arg(name).arg(QDateTime::currentMSecsSinceEpoch());
        auto entry = params("BUY", "LMT", 0.05, std::nullopt);
        entry.order_ref = "swa-qb1-entry";
        auto target = params("SELL", "LMT", round5(intrinsic * 1.5), std::nullopt);
        target.order_ref = "swa-qb1-target";
        const double stop_at = round5(intrinsic * 0.5);
        const bool stop_limit = QByteArray(stop_type) == "STP LMT";
        auto stop = params("SELL", stop_type, stop_limit ? std::optional<double>(round5(stop_at - 0.10)) : std::nullopt, stop_at);
        stop.order_ref = "swa-qb1-stop";
        send_bracket(deep, ids, entry, target, stop, oca);
        INFO("closed: " << why.toStdString());
        REQUIRE(why.isEmpty());
        for (int k = 0; k < 3; ++k)
            std::printf("[qb1] %s, %s: %s, oca %s; errors: %s\n", name, leg[k], qPrintable(describe(ids[k])),
                        k == 0 ? "-" : (open.value(ids[k]).oca_group == oca ? "ours" : "IB's own"), qPrintable(codes(ids[k])));
        CHECK((status.value(ids[0]) == "Submitted" || status.value(ids[0]) == "PreSubmitted"));
        for (int k = 1; k < 3; ++k) {
            CHECK(status.value(ids[k]) == "PreSubmitted");  // held until the entry fills
            CHECK(open.value(ids[k]).parent_id == ids[0]);
            CHECK_FALSE(open.value(ids[k]).oca_group.isEmpty());
        }
        CHECK(open.value(ids[1]).oca_group == open.value(ids[2]).oca_group);
        CHECK(open.value(ids[2]).order_type == stop_type);
        CHECK(open.value(ids[2]).aux_price.value_or(0) == Catch::Approx(stop_at));
        if (stop_limit) CHECK(open.value(ids[2]).lmt_price.value_or(0) == Catch::Approx(*stop.lmt_price));

        // Modify the held stop.
        stop.aux_price = round5(stop_at - 0.05);
        if (stop_limit) stop.lmt_price = round5(*stop.aux_price - 0.10);
        modify(deep, ids[2], stop);
        wait_for([&] { return std::abs(open.value(ids[2]).aux_price.value_or(0) - *stop.aux_price) < 1e-6; }, 10000);
        swa_test::spin(1000);
        std::printf("[qb1] %s, the held stop modified: %s; errors: %s\n", name, qPrintable(describe(ids[2])), qPrintable(codes(ids[2])));
        CHECK(open.value(ids[2]).aux_price.value_or(0) == Catch::Approx(*stop.aux_price));
        CHECK(open.value(ids[2]).parent_id == ids[0]);
        CHECK(status.value(ids[2]) == "PreSubmitted");

        if (reconnect) {
            conn.close();
            swa_test::spin(1000);
            open.clear();
            REQUIRE(connect_once());
            open_end = false;
            conn.send(encode_req_all_open_orders());
            wait_for([&] { return open_end; }, 10000);
            swa_test::spin(500);
            for (int k = 0; k < 3; ++k)
                std::printf("[qb1] %s, after a reconnect, %s: %s\n", name, leg[k],
                            open.contains(ids[k]) ? qPrintable(describe(ids[k])) : "NOT listed");
            for (int k = 0; k < 3; ++k) CHECK(open.contains(ids[k]));
            CHECK(open.value(ids[1]).parent_id == ids[0]);
            CHECK(open.value(ids[2]).parent_id == ids[0]);
            CHECK(open.value(ids[1]).oca_group == open.value(ids[2]).oca_group);
        }

        REQUIRE(conn.send(encode_cancel_order(ids[0])));
        wait_for([&] { return cancelled_st(ids[0]) && cancelled_st(ids[1]) && cancelled_st(ids[2]); }, 10000);
        for (int k = 0; k < 3; ++k) std::printf("[qb1] %s, after the entry's cancel, %s: '%s'\n", name, leg[k], qPrintable(status.value(ids[k])));
        for (int k = 0; k < 3; ++k) CHECK(cancelled_st(ids[k]));
    };
    resting("held-stp", "STP", true);
    resting("held-stp-lmt", "STP LMT", false);

    // ---- 3: a sell with no position, far above the market: accepted (it would open a short) or refused?
    {
        const int id = conn.next_request_id();
        placed.push_back(id);
        auto p = params("SELL", "LMT", round5(intrinsic * 3), std::nullopt);
        p.order_ref = "swa-qb1-short";
        REQUIRE(conn.send(*encode_place_order(id, deep, p, false)));
        wait_for([&] { return settled(id); }, 10000);
        swa_test::spin(1000);
        std::printf("[qb1] a sell with no position (openClose '%s' as sent): status '%s', openClose read back '%s'; errors: %s\n",
                    "O", qPrintable(status.value(id)), qPrintable(open.value(id).open_close), qPrintable(codes(id)));
        if (!cancelled_st(id) && status.value(id) != "Inactive") {
            conn.send(encode_cancel_order(id));
            wait_for([&] { return cancelled_st(id); }, 10000);
        }
        CHECK((cancelled_st(id) || status.value(id) == "Inactive"));
    }

    // ---- 4: a market parent on a cheap call, once per stop type
    // The cheap call: the first strike above the close whose bid is 0.20 or more and whose ask is 2.00 or less, the spread
    // 0.15 or less. Delayed data is enough to choose it (type 3 gives real-time where the account has it).
    conn.send(encode_req_market_data_type(3));
    Contract cheap;
    double cheap_bid = 0, cheap_ask = 0;
    int scanned = 0;
    for (const ContractDetails& d : calls) {
        if (d.contract.strike <= close || scanned >= 40) continue;
        ++scanned;
        Contract c = d.contract;
        c.exchange = "SMART";
        const int id = conn.next_request_id();
        conn.send(encode_req_mkt_data(id, c, "", false));
        wait_for([&] { return bid.contains(id) && ask.contains(id); }, 4000);
        conn.send(encode_cancel_mkt_data(id));
        const double b = bid.value(id), a = ask.value(id);
        if (b >= 0.20 && a <= 2.00 && a - b <= 0.15) {
            cheap = c;
            cheap_bid = b;
            cheap_ask = a;
            std::printf("[qb1] market runs on the %.2f call (con %lld), market data type %d, spread %.2f\n", c.strike, (long long)c.con_id,
                        md_type.value(id), a - b);
            break;
        }
    }
    if (cheap.con_id == 0) {
        std::printf("[qb1] no call fit for the market runs (%d scanned): 4 is unanswered\n", scanned);
    } else {
        // What the account held of it before, so the cleanup sells only what this run bought.
        positions.clear();
        positions_end = false;
        conn.send(encode_req_positions());
        wait_for([&] { return positions_end; }, 10000);
        conn.send(encode_cancel_positions());
        REQUIRE(positions_end);
        baseline[cheap.con_id] = positions.value(cheap.con_id);
        traded[cheap.con_id] = cheap;

        auto market_run = [&](const char* name, const char* stop_type) -> bool {
            std::array<int, 3> ids{};
            const QString oca = QString("swa-qb1-%1-%2").arg(name).arg(QDateTime::currentMSecsSinceEpoch());
            auto entry = params("BUY", "MKT", std::nullopt, std::nullopt);
            entry.order_ref = "swa-qb1-entry";
            auto target = params("SELL", "LMT", round5(cheap_ask * 4), std::nullopt);
            target.order_ref = "swa-qb1-target";
            const double stop_at = floor5(cheap_bid * 0.5);
            const bool stop_limit = QByteArray(stop_type) == "STP LMT";
            auto stop = params("SELL", stop_type, stop_limit ? std::optional<double>(0.05) : std::nullopt, stop_at);
            stop.order_ref = "swa-qb1-stop";
            send_bracket(cheap, ids, entry, target, stop, oca);
            wait_for([&] { return status.value(ids[0]) == "Filled"; }, 30000);
            swa_test::spin(2000);  // the children's own status after the fill
            for (int k = 0; k < 3; ++k)
                std::printf("[qb1] %s, after the market parent, %s: %s, why held '%s'; errors: %s\n", name, leg[k], qPrintable(describe(ids[k])),
                            qPrintable(order_status.value(ids[k]).why_held), qPrintable(codes(ids[k])));
            if (status.value(ids[0]) != "Filled") {
                std::printf("[qb1] %s: the market parent didn't fill in 30 s (outside regular hours?): the rest of 4 is unanswered\n", name);
                return false;
            }
            // Active now: the target works at the exchange; the stop is held by IB ("PreSubmitted": simulated) or by the
            // exchange ("Submitted").
            CHECK(status.value(ids[1]) == "Submitted");
            CHECK((status.value(ids[2]) == "Submitted" || status.value(ids[2]) == "PreSubmitted"));

            // Modify the active stop.
            if (stop_at >= 0.10) {
                stop.aux_price = stop_at - 0.05;
                modify(cheap, ids[2], stop);
                wait_for([&] { return std::abs(open.value(ids[2]).aux_price.value_or(0) - *stop.aux_price) < 1e-6; }, 10000);
                swa_test::spin(1000);
                std::printf("[qb1] %s, the active stop modified: %s; errors: %s\n", name, qPrintable(describe(ids[2])), qPrintable(codes(ids[2])));
                CHECK(open.value(ids[2]).aux_price.value_or(0) == Catch::Approx(*stop.aux_price));
            }

            if (!stop_limit) {
                // Cancel the target: does the stop stay?
                REQUIRE(conn.send(encode_cancel_order(ids[1])));
                wait_for([&] { return cancelled_st(ids[1]); }, 10000);
                swa_test::spin(2000);
                std::printf("[qb1] %s, the target cancelled: target '%s', stop %s\n", name, qPrintable(status.value(ids[1])),
                            qPrintable(describe(ids[2])));
                CHECK(cancelled_st(ids[1]));
                CHECK_FALSE(ended_status(status.value(ids[2])));
                // Move the stop above the market: it triggers and sells.
                stop.aux_price = round5(cheap_ask + 0.50);
                modify(cheap, ids[2], stop);
                wait_for([&] { return ended_status(status.value(ids[2])) || errors.contains(ids[2]); }, 20000);
                swa_test::spin(1000);
                std::printf("[qb1] %s, the stop moved above the market: %s; errors: %s\n", name, qPrintable(describe(ids[2])),
                            qPrintable(codes(ids[2])));
            } else {
                // Move the target through the bid: it fills, and the group should cancel the stop.
                target.lmt_price = 0.05;
                modify(cheap, ids[1], target);
                wait_for([&] { return status.value(ids[1]) == "Filled" && ended_status(status.value(ids[2])); }, 20000);
                swa_test::spin(1000);
                std::printf("[qb1] %s, the target moved through the bid: target %s; stop %s; errors: %s / %s\n", name,
                            qPrintable(describe(ids[1])), qPrintable(describe(ids[2])), qPrintable(codes(ids[1])), qPrintable(codes(ids[2])));
                CHECK(status.value(ids[1]) == "Filled");
                CHECK(cancelled_st(ids[2]));
            }
            return true;
        };
        if (market_run("market-stp", "STP")) market_run("market-stp-lmt", "STP LMT");
    }

    // ---- the cleanup, checked
    cleaned = true;
    CHECK(clean_up(true));
    conn.close();
}

// ---------------------------------------------------------------- reference data and history

namespace {

QList<QByteArray> fields_of(const FieldWriter& w) {
    const QByteArray b = w.body();
    return b.left(b.size() - 1).split('\0');
}

// A reader over hand-written fields (the message id is already consumed, as in a handler).
FieldReader reader_of(const QList<QByteArray>& fields) {
    FieldWriter w;
    for (const QByteArray& f : fields) w.put_str(QString::fromLatin1(f));
    return FieldReader(w.body());
}

Contract test_stock() {
    Contract c;
    c.con_id = 111;
    c.symbol = "TESTA";
    c.sec_type = "STK";
    c.exchange = "SMART";
    c.primary_exchange = "NASDAQ";
    c.currency = "USD";
    c.local_symbol = "TESTA";
    c.trading_class = "NMS";
    return c;
}

}  // namespace

TEST_CASE("reference-data requests are encoded in the layout the server expects", "[ibproto]") {
    Contract by_symbol;
    by_symbol.symbol = "TESTA";
    by_symbol.sec_type = "STK";
    by_symbol.exchange = "SMART";
    by_symbol.currency = "USD";
    CHECK(fields_of(encode_req_contract_data(3, by_symbol)) ==
          QList<QByteArray>{"9", "8", "3", "0", "TESTA", "STK", "", "0.0", "", "", "SMART", "", "USD", "", "", "0", "", "", ""});

    Contract opt;
    opt.symbol = "TESTA";
    opt.sec_type = "OPT";
    opt.last_trade_or_month = "20261211";
    opt.strike = 200;
    opt.right = "C";
    opt.exchange = "SMART";
    CHECK(fields_of(encode_req_contract_data(15, opt)) ==
          QList<QByteArray>{"9", "8", "15", "0", "TESTA", "OPT", "20261211", "200.0", "C", "", "SMART", "", "", "", "", "0", "", "", ""});

    CHECK(fields_of(encode_req_current_time()) == QList<QByteArray>{"49", "1"});
    CHECK(fields_of(encode_req_historical_data(4, test_stock(), "", "2 D", "1 hour", "TRADES", false, 2, false)) ==
          QList<QByteArray>{"20", "4", "111", "TESTA", "STK", "", "0.0", "", "", "SMART", "NASDAQ", "USD", "TESTA", "NMS",
                            "0", "", "1 hour", "2 D", "0", "TRADES", "2", "0", ""});
    CHECK(fields_of(encode_req_historical_data(5, test_stock(), "", "1 D", "5 mins", "TRADES", true, 2, true)).mid(14) ==
          QList<QByteArray>{"0", "", "5 mins", "1 D", "1", "TRADES", "2", "1", ""});
    CHECK(fields_of(encode_cancel_historical_data(14)) == QList<QByteArray>{"25", "1", "14"});
    CHECK(fields_of(encode_req_head_timestamp(4, test_stock(), "TRADES", false, 2)) ==
          QList<QByteArray>{"87", "4", "111", "TESTA", "STK", "", "0.0", "", "", "SMART", "NASDAQ", "USD", "TESTA", "NMS",
                            "0", "0", "TRADES", "2"});
    CHECK(fields_of(encode_cancel_head_timestamp(4)) == QList<QByteArray>{"90", "4"});
    CHECK(fields_of(encode_req_matching_symbols(5, "TES")) == QList<QByteArray>{"81", "5", "TES"});
    CHECK(fields_of(encode_req_sec_def_opt_params(6, "TESTA", "", "STK", 111)) ==
          QList<QByteArray>{"78", "6", "TESTA", "", "STK", "111"});
    CHECK(fields_of(encode_req_market_rule(4563)) == QList<QByteArray>{"91", "4563"});
}

TEST_CASE("contract details decode, including the option expiry string and security ids", "[ibproto]") {
    QList<QByteArray> f{"3", "TESTA", "OPT", "20261211 16:15:00 US/Eastern", "200", "C", "SMART", "USD",
                        "TESTA  261211C00200000", "TESTA", "TESTA", "777", "0.01", "100", "LMT,MKT", "SMART,BOX",
                        "1", "111", "Test Company Inc", "", "202612", "", "", "", "US/Eastern", "tradinghours",
                        "liquidhours", "", "", "1", "ISIN", "XX0000000001", "2", "TESTA", "STK", "32,109",
                        "20261211", "", "1", "1", "1"};
    FieldReader r = reader_of(f);
    ContractDetails d;
    REQUIRE(decode_contract_data(r, d));
    CHECK(r.at_end());
    CHECK(d.req_id == 3);
    CHECK(d.contract.con_id == 777);
    CHECK(d.contract.sec_type == "OPT");
    CHECK(d.contract.strike == Catch::Approx(200));
    CHECK(d.contract.right == "C");
    CHECK(d.contract.multiplier == "100");
    CHECK(d.contract.trading_class == "TESTA");
    CHECK(d.contract.last_trade_or_month == "20261211");
    CHECK(d.last_trade_time == "16:15:00");
    CHECK(d.time_zone_id == "US/Eastern");
    CHECK(d.min_tick == Catch::Approx(0.01));
    CHECK(d.under_con_id == 111);
    CHECK(d.market_rule_ids == "32,109");
    REQUIRE(d.sec_ids.size() == 1);
    CHECK(d.sec_ids[0].first == "ISIN");
    CHECK(d.under_symbol == "TESTA");
    CHECK(d.agg_group == 2);

    FieldReader short_r = reader_of(f.mid(0, 20));
    ContractDetails d2;
    CHECK_FALSE(decode_contract_data(short_r, d2));
}

TEST_CASE("historical bars, head timestamp, symbol samples, option parameters and market rules decode", "[ibproto]") {
    SECTION("bars") {
        FieldReader r = reader_of({"14", "20261208 10:00:00 US/Eastern", "20261209 10:00:00 US/Eastern", "2",
                                   "1796781600", "10.5", "11", "10", "10.75", "6430", "10.6", "69",
                                   "1796785200", "10.75", "11.25", "10.5", "11", "-1", "-1", "-1"});
        HistoricalData h;
        REQUIRE(decode_historical_data(r, h));
        CHECK(r.at_end());
        CHECK(h.req_id == 14);
        REQUIRE(h.bars.size() == 2);
        CHECK(h.bars[0].time == "1796781600");
        CHECK(h.bars[0].high == Catch::Approx(11));
        CHECK(h.bars[0].volume == Catch::Approx(6430));
        CHECK(h.bars[0].count == 69);
        CHECK(h.bars[1].volume == Catch::Approx(-1));
        FieldReader bad = reader_of({"14", "a", "b", "2", "1796781600", "10.5"});
        HistoricalData h2;
        CHECK_FALSE(decode_historical_data(bad, h2));
        FieldReader huge = reader_of({"14", "a", "b", "99999999"});
        CHECK_FALSE(decode_historical_data(huge, h2));
    }
    SECTION("head timestamp") {
        FieldReader r = reader_of({"4", "345479400"});
        HeadTimestamp h;
        REQUIRE(decode_head_timestamp(r, h));
        CHECK(h.req_id == 4);
        CHECK(h.time == "345479400");
    }
    SECTION("symbol samples") {
        FieldReader r = reader_of({"5", "2", "111", "TESTA", "STK", "NASDAQ", "USD", "2", "OPT", "WAR", "Test A Inc", "",
                                   "222", "TESTB", "STK", "NYSE", "USD", "0", "Test B Corp", "ISS"});
        SymbolSamples s;
        REQUIRE(decode_symbol_samples(r, s));
        CHECK(r.at_end());
        REQUIRE(s.matches.size() == 2);
        CHECK(s.matches[0].contract.symbol == "TESTA");
        CHECK(s.matches[0].derivative_sec_types == QStringList{"OPT", "WAR"});
        CHECK(s.matches[1].description == "Test B Corp");
        CHECK(s.matches[1].derivative_sec_types.isEmpty());
    }
    SECTION("option parameters") {
        FieldReader r = reader_of({"6", "SMART", "111", "TESTA", "100", "2", "20261211", "20261218", "3", "90", "95.5", "100"});
        OptionParams p;
        REQUIRE(decode_sec_def_opt_param(r, p));
        CHECK(r.at_end());
        CHECK(p.exchange == "SMART");
        CHECK(p.underlying_con_id == 111);
        CHECK(p.expirations == QStringList{"20261211", "20261218"});
        CHECK(p.strikes == QList<double>{90, 95.5, 100});
    }
    SECTION("market rule") {
        FieldReader r = reader_of({"4563", "2", "0", "0.0001", "1", "0.01"});
        MarketRule m;
        REQUIRE(decode_market_rule(r, m));
        CHECK(m.rule_id == 4563);
        REQUIRE(m.increments.size() == 2);
        CHECK(m.increments[1].low_edge == Catch::Approx(1));
        CHECK(m.increments[1].increment == Catch::Approx(0.01));
    }
    SECTION("current time and end markers") {
        FieldReader r = reader_of({"1", "1796845358"});
        qint64 t = 0;
        REQUIRE(decode_current_time(r, t));
        CHECK(t == 1796845358);
        FieldReader e = reader_of({"1", "3"});
        int id = 0;
        REQUIRE(decode_contract_data_end(e, id));
        CHECK(id == 3);
    }
}

TEST_CASE("a frame the connection routes to these decoders reaches them whole", "[ibproto]") {
    Rig rig;
    rig.open();
    swa_test::spin(150);
    REQUIRE(rig.ready.count() == 1);
    HistoricalData got;
    rig.conn.on(msg_in::HistoricalData, [&](FieldReader& r) { decode_historical_data(r, got); });
    rig.server.send_frame({"17", "14", "a", "b", "1", "1796781600", "10", "11", "9", "10.5", "100", "10.2", "7"});
    swa_test::spin(100);
    CHECK(got.bars.size() == 1);
    CHECK(rig.closed_list.size() == 0);
    // The same message with a field missing is a malformed layout: the connection closes.
    rig.server.send_frame({"17", "14", "a", "b", "1", "1796781600", "10", "11", "9", "10.5", "100", "10.2"});
    swa_test::spin(100);
    CHECK(rig.closed_list.size() == 1);
}

// Hidden: every request in this group against a real paper TWS or Gateway. The connection fails closed on
// a layout mismatch, so a clean run also confirms the layouts. Needs SWA_IB_LIVE_PORT; places no order.
TEST_CASE("a real paper TWS answers the reference-data and history requests", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    ContractDetails details;
    int details_end = 0, opt_end = 0, bars = 0, opt_exchanges = 0, matches = 0, rule_incs = 0;
    qint64 now_s = 0;
    QString head;
    conn.on(msg_in::ContractData, [&](FieldReader& r) { decode_contract_data(r, details); });
    conn.on(msg_in::ContractDataEnd, [&](FieldReader& r) { decode_contract_data_end(r, details_end); });
    conn.on(msg_in::CurrentTime, [&](FieldReader& r) { decode_current_time(r, now_s); });
    conn.on(msg_in::HistoricalData, [&](FieldReader& r) {
        HistoricalData h;
        if (decode_historical_data(r, h)) bars = int(h.bars.size());
    });
    conn.on(msg_in::HeadTimestamp, [&](FieldReader& r) {
        HeadTimestamp h;
        if (decode_head_timestamp(r, h)) head = h.time;
    });
    conn.on(msg_in::SymbolSamples, [&](FieldReader& r) {
        SymbolSamples s;
        if (decode_symbol_samples(r, s)) matches = int(s.matches.size());
    });
    conn.on(msg_in::SecDefOptParam, [&](FieldReader& r) {
        OptionParams p;
        if (decode_sec_def_opt_param(r, p) && !p.expirations.isEmpty() && !p.strikes.isEmpty()) ++opt_exchanges;
    });
    conn.on(msg_in::SecDefOptParamEnd, [&](FieldReader& r) { decode_sec_def_opt_param_end(r, opt_end); });
    conn.on(msg_in::MarketRule, [&](FieldReader& r) {
        MarketRule m;
        if (decode_market_rule(r, m)) rule_incs = int(m.increments.size());
    });
    Connection::Options o;
    o.client_id = 95;
    conn.open("127.0.0.1", quint16(port), o);
    for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
    REQUIRE(is_ready);
    for (const QString& a : conn.accounts()) REQUIRE(a.startsWith("DU"));

    Contract aapl;
    aapl.symbol = "AAPL";
    aapl.sec_type = "STK";
    aapl.exchange = "SMART";
    aapl.currency = "USD";
    const int id_details = conn.next_request_id();
    conn.send(encode_req_contract_data(id_details, aapl));
    conn.send(encode_req_current_time());
    for (int i = 0; i < 100 && (details_end == 0 || now_s == 0) && why.isEmpty(); ++i) swa_test::spin(100);
    INFO("closed: " << why.toStdString());
    REQUIRE(why.isEmpty());
    REQUIRE(details.contract.con_id > 0);
    CHECK(details.contract.symbol == "AAPL");
    CHECK(details.min_tick > 0);
    CHECK_FALSE(details.market_rule_ids.isEmpty());
    CHECK(qAbs(now_s - QDateTime::currentSecsSinceEpoch()) < 300);

    const Contract c = details.contract;
    const int id_hist = conn.next_request_id();
    conn.send(encode_req_historical_data(id_hist, c, "", "2 D", "1 hour", "TRADES", false, 2, false));
    const int id_head = conn.next_request_id();
    conn.send(encode_req_head_timestamp(id_head, c, "TRADES", false, 2));
    const int id_sym = conn.next_request_id();
    conn.send(encode_req_matching_symbols(id_sym, "AAP"));
    const int id_opt = conn.next_request_id();
    conn.send(encode_req_sec_def_opt_params(id_opt, "AAPL", "", "STK", c.con_id));
    conn.send(encode_req_market_rule(details.market_rule_ids.split(',').value(0).toInt()));
    for (int i = 0; i < 150 && (bars == 0 || head.isEmpty() || matches == 0 || opt_end == 0 || rule_incs == 0) && why.isEmpty(); ++i)
        swa_test::spin(100);
    INFO("closed: " << why.toStdString());
    CHECK(why.isEmpty());
    CHECK(bars > 0);
    CHECK_FALSE(head.isEmpty());
    CHECK(matches > 0);
    CHECK(opt_exchanges > 0);
    CHECK(rule_incs > 0);
    conn.close();
}

// ---------------------------------------------------------------- market data

TEST_CASE("market-data requests are encoded in the layout the server expects", "[ibproto]") {
    CHECK(fields_of(encode_req_mkt_data(11, test_stock(), "233,236", false)) ==
          QList<QByteArray>{"1", "11", "11", "111", "TESTA", "STK", "", "0.0", "", "", "SMART", "NASDAQ", "USD", "TESTA", "NMS",
                            "0", "233,236", "0", "0", ""});
    CHECK(fields_of(encode_req_mkt_data(12, test_stock(), "", true)).mid(15) ==
          QList<QByteArray>{"0", "", "1", "0", ""});
    CHECK(fields_of(encode_cancel_mkt_data(11)) == QList<QByteArray>{"2", "2", "11"});
    CHECK(fields_of(encode_req_market_data_type(3)) == QList<QByteArray>{"59", "1", "3"});
    CHECK(fields_of(encode_req_tick_by_tick(12, test_stock(), "Last", 0, false)) ==
          QList<QByteArray>{"97", "12", "111", "TESTA", "STK", "", "0.0", "", "", "SMART", "NASDAQ", "USD", "TESTA", "NMS",
                            "Last", "0", "0"});
    CHECK(fields_of(encode_cancel_tick_by_tick(12)) == QList<QByteArray>{"98", "12"});
}

TEST_CASE("ticks decode, and greeks the server did not compute read as missing", "[ibproto]") {
    SECTION("price, size, generic, string") {
        FieldReader p = reader_of({"6", "11", "72", "353.85", "0", "0"});
        TickPrice tp;
        REQUIRE(decode_tick_price(p, tp));
        CHECK(p.at_end());
        CHECK(tp.req_id == 11);
        CHECK(tp.tick_type == 72);
        CHECK(tp.price == Catch::Approx(353.85));
        FieldReader s = reader_of({"6", "11", "74", "13511321.064443"});
        TickSize ts;
        REQUIRE(decode_tick_size(s, ts));
        CHECK(ts.size == Catch::Approx(13511321.064443));
        FieldReader g = reader_of({"6", "16", "24", "3.1657"});
        TickGeneric tg;
        REQUIRE(decode_tick_generic(g, tg));
        CHECK(tg.value == Catch::Approx(3.1657));
        FieldReader st = reader_of({"6", "11", "88", "1796844459"});
        TickString tstr;
        REQUIRE(decode_tick_string(st, tstr));
        CHECK(tstr.value == "1796844459");
    }
    SECTION("greeks with real values, with the E exponent form") {
        FieldReader r = reader_of({"16", "13", "0", "0.68", "1.0000013607", "149.002", "-1", "0.0", "1.42E-13", "-0.0247", "-1"});
        OptionComputation o;
        REQUIRE(decode_tick_option_computation(r, o));
        CHECK(r.at_end());
        CHECK(o.tick_type == 13);
        REQUIRE(o.implied_vol);
        CHECK(*o.implied_vol == Catch::Approx(0.68));
        CHECK(*o.delta == Catch::Approx(1.0000013607));
        CHECK(*o.vega == Catch::Approx(1.42e-13));
        CHECK(*o.theta == Catch::Approx(-0.0247));
        CHECK_FALSE(o.und_price);   // -1: not given
        CHECK(*o.opt_price == Catch::Approx(149.002));
    }
    SECTION("a quote tick with nothing computed") {
        FieldReader r = reader_of({"16", "10", "0", "-1", "-2", "148.05", "0.0", "-2", "-2", "-2", "-1"});
        OptionComputation o;
        REQUIRE(decode_tick_option_computation(r, o));
        CHECK_FALSE(o.implied_vol);
        CHECK_FALSE(o.delta);
        CHECK_FALSE(o.gamma);
        CHECK_FALSE(o.vega);
        CHECK_FALSE(o.theta);
        CHECK_FALSE(o.und_price);
        REQUIRE(o.opt_price);
    }
    SECTION("a real put delta of -1 is a value, not a marker") {
        FieldReader r = reader_of({"16", "13", "0", "0.5", "-1", "10.0", "0.0", "0.01", "0.02", "-0.03", "100"});
        OptionComputation o;
        REQUIRE(decode_tick_option_computation(r, o));
        REQUIRE(o.delta);
        CHECK(*o.delta == Catch::Approx(-1));
    }
    SECTION("market data type, request parameters, snapshot end") {
        FieldReader m = reader_of({"1", "11", "3"});
        MarketDataType mt;
        REQUIRE(decode_market_data_type(m, mt));
        CHECK(mt.type == 3);
        FieldReader q = reader_of({"16", "0.01", "c70003", "3"});
        TickReqParams tp;
        REQUIRE(decode_tick_req_params(q, tp));
        CHECK(tp.min_tick == Catch::Approx(0.01));
        CHECK(tp.bbo_exchange == "c70003");
        FieldReader e = reader_of({"1", "11"});
        int id = 0;
        REQUIRE(decode_tick_snapshot_end(e, id));
        CHECK(id == 11);
    }
    SECTION("tick by tick: last, bid/ask, mid; an unknown kind is refused") {
        FieldReader l = reader_of({"12", "2", "1796844459", "353.5", "100", "2", "NSDQ", "T"});
        TickByTick t;
        REQUIRE(decode_tick_by_tick(l, t));
        CHECK(l.at_end());
        CHECK(t.kind == TickByTick::Kind::AllLast);
        CHECK(t.price == Catch::Approx(353.5));
        CHECK(t.exchange == "NSDQ");
        FieldReader b = reader_of({"13", "3", "1796844459", "353.4", "353.6", "200", "300", "1"});
        REQUIRE(decode_tick_by_tick(b, t));
        CHECK(t.kind == TickByTick::Kind::BidAsk);
        CHECK(t.ask_size == Catch::Approx(300));
        FieldReader m = reader_of({"14", "4", "1796844459", "353.5"});
        REQUIRE(decode_tick_by_tick(m, t));
        CHECK(t.mid == Catch::Approx(353.5));
        FieldReader bad = reader_of({"15", "9", "1796844459", "1"});
        CHECK_FALSE(decode_tick_by_tick(bad, t));
    }
}

// Hidden: live market data (delayed is enough). Needs SWA_IB_LIVE_PORT; places no order.
TEST_CASE("a real paper TWS streams and cancels market data", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    int price_ticks = 0, size_ticks = 0, types = 0, greeks = 0, params = 0;
    conn.on(msg_in::TickPrice, [&](FieldReader& r) {
        TickPrice t;
        if (decode_tick_price(r, t)) ++price_ticks;
    });
    conn.on(msg_in::TickSize, [&](FieldReader& r) {
        TickSize t;
        if (decode_tick_size(r, t)) ++size_ticks;
    });
    conn.on(msg_in::TickGeneric, [&](FieldReader& r) {
        TickGeneric t;
        decode_tick_generic(r, t);
    });
    conn.on(msg_in::TickString, [&](FieldReader& r) {
        TickString t;
        decode_tick_string(r, t);
    });
    conn.on(msg_in::MarketDataType, [&](FieldReader& r) {
        MarketDataType t;
        if (decode_market_data_type(r, t)) ++types;
    });
    conn.on(msg_in::TickReqParams, [&](FieldReader& r) {
        TickReqParams t;
        if (decode_tick_req_params(r, t)) ++params;
    });
    conn.on(msg_in::TickOptionComputation, [&](FieldReader& r) {
        OptionComputation t;
        if (decode_tick_option_computation(r, t)) ++greeks;
    });
    ContractDetails stock, option;
    int ends = 0;
    conn.on(msg_in::ContractData, [&](FieldReader& r) {
        ContractDetails d;
        if (!decode_contract_data(r, d)) return;
        (d.contract.sec_type == "OPT" ? option : stock) = d;
    });
    conn.on(msg_in::ContractDataEnd, [&](FieldReader& r) {
        int id = 0;
        if (decode_contract_data_end(r, id)) ++ends;
    });
    Connection::Options o;
    o.client_id = 96;
    conn.open("127.0.0.1", quint16(port), o);
    for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
    REQUIRE(is_ready);
    for (const QString& a : conn.accounts()) REQUIRE(a.startsWith("DU"));

    Contract aapl;
    aapl.symbol = "AAPL";
    aapl.sec_type = "STK";
    aapl.exchange = "SMART";
    aapl.currency = "USD";
    conn.send(encode_req_contract_data(conn.next_request_id(), aapl));
    for (int i = 0; i < 100 && ends < 1 && why.isEmpty(); ++i) swa_test::spin(100);
    REQUIRE(stock.contract.con_id > 0);
    // The nearest weekly option near a round strike: ask the server by symbol, expiry, strike and right.
    Contract opt;
    opt.symbol = "AAPL";
    opt.sec_type = "OPT";
    opt.exchange = "SMART";
    opt.currency = "USD";
    opt.right = "C";
    opt.strike = 200;
    opt.last_trade_or_month = QDate::currentDate().addDays(10).toString("yyyyMM");
    conn.send(encode_req_contract_data(conn.next_request_id(), opt));
    for (int i = 0; i < 100 && ends < 2 && why.isEmpty(); ++i) swa_test::spin(100);

    conn.send(encode_req_market_data_type(3));  // delayed: the paper account has no live API data
    const int id_stock = conn.next_request_id();
    conn.send(encode_req_mkt_data(id_stock, stock.contract, "233,236", false));
    int id_opt = -1;
    if (option.contract.con_id > 0) {
        id_opt = conn.next_request_id();
        conn.send(encode_req_mkt_data(id_opt, option.contract, "101,106", false));
    }
    for (int i = 0; i < 80 && why.isEmpty(); ++i) swa_test::spin(100);
    conn.send(encode_cancel_mkt_data(id_stock));
    if (id_opt >= 0) conn.send(encode_cancel_mkt_data(id_opt));
    swa_test::spin(300);
    INFO("closed: " << why.toStdString());
    CHECK(why.isEmpty());
    CHECK(price_ticks + size_ticks > 0);
    CHECK(types > 0);
    CHECK(params > 0);
    if (id_opt >= 0) CHECK(greeks > 0);
    conn.close();
}

// ---------------------------------------------------------------- account, positions and P&L

TEST_CASE("account requests are encoded in the layout the server expects", "[ibproto]") {
    CHECK(fields_of(encode_req_positions()) == QList<QByteArray>{"61", "1"});
    CHECK(fields_of(encode_cancel_positions()) == QList<QByteArray>{"64", "1"});
    CHECK(fields_of(encode_req_account_updates(true, "DU0000001")) == QList<QByteArray>{"6", "2", "1", "DU0000001"});
    CHECK(fields_of(encode_req_account_updates(false, "DU0000001")) == QList<QByteArray>{"6", "2", "0", "DU0000001"});
    CHECK(fields_of(encode_req_account_summary(7, "All", "NetLiquidation,TotalCashValue")) ==
          QList<QByteArray>{"62", "1", "7", "All", "NetLiquidation,TotalCashValue"});
    CHECK(fields_of(encode_cancel_account_summary(7)) == QList<QByteArray>{"63", "1", "7"});
    CHECK(fields_of(encode_req_pnl(8, "DU0000001")) == QList<QByteArray>{"92", "8", "DU0000001", ""});
    CHECK(fields_of(encode_cancel_pnl(8)) == QList<QByteArray>{"93", "8"});
    CHECK(fields_of(encode_req_pnl_single(9, "DU0000001", "", 111)) == QList<QByteArray>{"94", "9", "DU0000001", "", "111"});
    CHECK(fields_of(encode_cancel_pnl_single(9)) == QList<QByteArray>{"95", "9"});
}

TEST_CASE("account values, summaries, positions, portfolio lines and P&L decode", "[ibproto]") {
    SECTION("account value, time, download end") {
        FieldReader v = reader_of({"2", "NetLiquidation", "1000.5", "USD", "DU0000001"});
        AccountValue a;
        REQUIRE(decode_account_value(v, a));
        CHECK(v.at_end());
        CHECK(a.key == "NetLiquidation");
        CHECK(a.value == "1000.5");
        CHECK(a.currency == "USD");
        FieldReader t = reader_of({"1", "13:08"});
        QString time;
        REQUIRE(decode_account_time(t, time));
        CHECK(time == "13:08");
        FieldReader e = reader_of({"1", "DU0000001"});
        QString acct;
        REQUIRE(decode_account_download_end(e, acct));
        CHECK(acct == "DU0000001");
    }
    SECTION("account summary") {
        FieldReader r = reader_of({"1", "7", "DU0000001", "Cushion", "1", ""});
        AccountSummaryRow row;
        REQUIRE(decode_account_summary(r, row));
        CHECK(r.at_end());
        CHECK(row.req_id == 7);
        CHECK(row.tag == "Cushion");
        FieldReader e = reader_of({"1", "7"});
        int id = 0;
        REQUIRE(decode_account_summary_end(e, id));
        CHECK(id == 7);
    }
    SECTION("position") {
        FieldReader r = reader_of({"3", "DU0000001", "777", "TESTA", "OPT", "20261211", "200", "C", "100", "SMART", "USD",
                                   "TESTA  261211C00200000", "TESTA", "-2", "1234.5"});
        Position p;
        REQUIRE(decode_position(r, p));
        CHECK(r.at_end());
        CHECK(p.contract.con_id == 777);
        CHECK(p.contract.right == "C");
        CHECK(p.quantity == Catch::Approx(-2));
        CHECK(p.avg_cost == Catch::Approx(1234.5));
        FieldReader e = reader_of({"1"});
        CHECK(decode_position_end(e));
        CHECK(e.at_end());
    }
    SECTION("portfolio line") {
        FieldReader r = reader_of({"8", "111", "TESTA", "STK", "", "0", "", "", "NASDAQ", "USD", "TESTA", "NMS", "10", "11.5",
                                   "115", "10.2", "13", "5", "DU0000001"});
        PortfolioItem p;
        REQUIRE(decode_portfolio_value(r, p));
        CHECK(r.at_end());
        CHECK(p.contract.primary_exchange == "NASDAQ");
        CHECK(p.quantity == Catch::Approx(10));
        CHECK(p.market_value == Catch::Approx(115));
        CHECK(p.unrealized_pnl == Catch::Approx(13));
        CHECK(p.account == "DU0000001");
    }
    SECTION("P&L, with the unset marker read as missing") {
        FieldReader r = reader_of({"8", "12.5", "1.7976931348623157E308", "-3"});
        Pnl p;
        REQUIRE(decode_pnl(r, p));
        CHECK(r.at_end());
        REQUIRE(p.daily);
        CHECK(*p.daily == Catch::Approx(12.5));
        CHECK_FALSE(p.unrealized);
        CHECK(*p.realized == Catch::Approx(-3));
        FieldReader s = reader_of({"9", "5", "1", "2", "3", "500"});
        PnlSingle ps;
        REQUIRE(decode_pnl_single(s, ps));
        CHECK(s.at_end());
        CHECK(ps.position == Catch::Approx(5));
        CHECK(ps.value == Catch::Approx(500));
    }
}

// Hidden: account data from a real paper TWS. Needs SWA_IB_LIVE_PORT; read-only; prints no account data.
TEST_CASE("a real paper TWS answers the account requests", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    int values = 0, summary_rows = 0, summary_end = 0, pos_end = 0, dl_end = 0, positions = 0, portfolio = 0, pnls = 0;
    conn.on(msg_in::AccountValue, [&](FieldReader& r) {
        AccountValue a;
        if (decode_account_value(r, a)) ++values;
    });
    conn.on(msg_in::AccountTime, [&](FieldReader& r) {
        QString t;
        decode_account_time(r, t);
    });
    conn.on(msg_in::AccountDownloadEnd, [&](FieldReader& r) {
        QString a;
        if (decode_account_download_end(r, a)) ++dl_end;
    });
    conn.on(msg_in::AccountSummary, [&](FieldReader& r) {
        AccountSummaryRow a;
        if (decode_account_summary(r, a)) ++summary_rows;
    });
    conn.on(msg_in::AccountSummaryEnd, [&](FieldReader& r) {
        int id;
        if (decode_account_summary_end(r, id)) ++summary_end;
    });
    conn.on(msg_in::Position, [&](FieldReader& r) {
        Position p;
        if (decode_position(r, p)) ++positions;
    });
    conn.on(msg_in::PositionEnd, [&](FieldReader& r) {
        if (decode_position_end(r)) ++pos_end;
    });
    conn.on(msg_in::PortfolioValue, [&](FieldReader& r) {
        PortfolioItem p;
        if (decode_portfolio_value(r, p)) ++portfolio;
    });
    conn.on(msg_in::Pnl, [&](FieldReader& r) {
        Pnl p;
        if (decode_pnl(r, p)) ++pnls;
    });
    Connection::Options o;
    o.client_id = 97;
    conn.open("127.0.0.1", quint16(port), o);
    for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
    REQUIRE(is_ready);
    REQUIRE_FALSE(conn.accounts().isEmpty());
    const QString acct = conn.accounts().first();
    REQUIRE(acct.startsWith("DU"));

    conn.send(encode_req_positions());
    const int id_sum = conn.next_request_id();
    conn.send(encode_req_account_summary(id_sum, "All", "NetLiquidation,TotalCashValue,Cushion"));
    conn.send(encode_req_account_updates(true, acct));
    const int id_pnl = conn.next_request_id();
    conn.send(encode_req_pnl(id_pnl, acct));
    for (int i = 0; i < 80 && (pos_end == 0 || summary_end == 0 || dl_end == 0) && why.isEmpty(); ++i) swa_test::spin(100);
    conn.send(encode_cancel_positions());
    conn.send(encode_cancel_account_summary(id_sum));
    conn.send(encode_req_account_updates(false, acct));
    conn.send(encode_cancel_pnl(id_pnl));
    swa_test::spin(300);
    INFO("closed: " << why.toStdString());
    CHECK(why.isEmpty());
    CHECK(pos_end > 0);
    CHECK(summary_end > 0);
    CHECK(dl_end > 0);
    CHECK(values > 0);
    CHECK(summary_rows > 0);
    conn.close();
}

// ---------------------------------------------------------------- orders and executions

namespace {

OrderParams test_limit_buy() {
    OrderParams o;
    o.action = "BUY";
    o.quantity = 1;
    o.order_type = "LMT";
    o.lmt_price = 1.0;
    o.tif = "DAY";
    return o;
}

// An openOrder frame for a plain limit order on a stock, in the layout seen at v178 (synthetic values).
// `with_dn` adds the eight delta-neutral fields that follow the literal "None" order type.
QList<QByteArray> open_order_fields(bool what_if, bool with_dn = true, int n_conditions = 0) {
    QList<QByteArray> f{"4", "111", "TESTA", "STK", "", "0", "?", "", "SMART", "USD", "TESTA", "NMS",   // order id, contract
                        "BUY", "1", "LMT", "1.0", "0.0", "DAY", "", "DU0000001", "", "0", "", "92", "5551234",
                        "0", "0", "0", "", "5551234.0/DU0000001/100",                                       // ... permId, alloc
                        "", "", "",                                                                         // fa*
                        "", "", "", "", "", "0", "", "-1",                                                  // modelCode ... exemptCode
                        "0", "", "", "", "", "",                                                            // auction ... stockRange
                        "2147483647", "0", "0", "0", "", "3", "0", "0", "", "0", "0", "", "0",              // displaySize ... volatilityType
                        "None", ""};                                                                        // delta-neutral type, aux
    if (with_dn) f += QList<QByteArray>{"0", "", "", "", "?", "0", "0", ""};
    f += QList<QByteArray>{"0", "0", "", "", "", "", "",   // continuousUpdate ... comboLegsDescrip
                           "0", "0", "0",                  // legs, order legs, params
                           "2147483647", "2147483647", "", // scale
                           "",                             // hedgeType
                           "0", "", "IB", "0", "0",        // optOut, clearing, notHeld, dnc
                           "",                             // algoStrategy
                           "0", what_if ? "1" : "0", "PreSubmitted",
                           "0.0", "0.0", "1033147.92", "115.03", "104.57", "114.01", "115.03", "104.57", "1033261.93",
                           "", "0.010003", "0.013003", "USD", "", "0", "0",
                           QByteArray::number(n_conditions)};
    if (n_conditions == 0)
        f += QList<QByteArray>{"None", "1.7976931348623157E308", "2.0", "1.7976931348623157E308", "1.7976931348623157E308",
                               "1.7976931348623157E308", "1.7976931348623157E308", "0", "", "", "", "0", "1", "0", "0", "0",
                               "", "", "0", "", "100", "0.02", "", ""};
    else
        f += QList<QByteArray>{"3", "x", "y"};  // condition fields we do not decode
    return f;
}

}  // namespace

TEST_CASE("order requests are encoded in the layout the server expects", "[ibproto]") {
    const auto frame = encode_place_order(4, test_stock(), test_limit_buy(), true);
    REQUIRE(frame);
    const QList<QByteArray> expected{
        "3", "4", "111", "TESTA", "STK", "", "0.0", "", "", "SMART", "NASDAQ", "USD", "TESTA", "NMS", "", "",
        "BUY", "1", "LMT", "1.0", "", "DAY", "", "", "O", "0", "", "1", "0", "0", "0", "0", "0", "0", "0",
        "", "0.0", "", "", "", "", "", "", "0", "", "-1", "0", "", "", "0", "", "", "0", "0", "", "0", "", "", "", "", "", "0",
        "", "", "", "", "0", "", "", "", "", "", "", "", "", "", "", "0", "", "", "0", "0", "", "", "1", "", "0", "0", "0", "0",
        "", "", "", "", "", "", "0", "", "", "", "", "", "", "", "", "0", "0", "0", "0", "", "", "0", "", ""};
    CHECK(fields_of(*frame).size() == 114);
    CHECK(fields_of(*frame) == expected);
    CHECK(fields_of(*frame).value(84) == "1");  // whatIf

    auto live = fields_of(*encode_place_order(7, test_stock(), test_limit_buy(), false));
    CHECK(live.value(84) == "0");
    CHECK(live.value(1) == "7");

    OrderParams mkt;
    mkt.action = "SELL";
    mkt.quantity = 3;
    mkt.order_type = "MKT";
    mkt.tif = "DAY";
    mkt.account = "DU0000001";
    mkt.order_ref = "abc";
    mkt.outside_rth = true;
    const auto m = fields_of(*encode_place_order(8, test_stock(), mkt, false));
    CHECK(m.value(16) == "SELL");
    CHECK(m.value(17) == "3");
    CHECK(m.value(18) == "MKT");
    CHECK(m.value(19) == "");   // no limit price
    CHECK(m.value(23) == "DU0000001");
    CHECK(m.value(26) == "abc");
    CHECK(m.value(33) == "1");  // outsideRth

    Contract bag = test_stock();
    bag.sec_type = "BAG";
    CHECK_FALSE(encode_place_order(9, bag, test_limit_buy(), false));

    CHECK(fields_of(encode_cancel_order(7)) == QList<QByteArray>{"4", "1", "7", ""});
    CHECK(fields_of(encode_req_ids()) == QList<QByteArray>{"8", "1", "1"});
    CHECK(fields_of(encode_req_all_open_orders()) == QList<QByteArray>{"16", "1"});
    CHECK(fields_of(encode_req_completed_orders(false)) == QList<QByteArray>{"99", "0"});
    ExecutionFilter ef;
    ef.account = "DU0000001";
    CHECK(fields_of(encode_req_executions(5, ef)) == QList<QByteArray>{"7", "3", "5", "0", "DU0000001", "", "", "", "", ""});
}

TEST_CASE("an open order frame decodes in full, including the margin preview", "[ibproto]") {
    SECTION("a what-if preview") {
        const auto f = open_order_fields(true);
        CHECK(f.size() == 134);  // the 135-field frame minus the message id
        FieldReader r = reader_of(f);
        OpenOrder o;
        REQUIRE(decode_open_order(r, o));
        CHECK(r.at_end());
        CHECK(o.order.order_id == 4);
        CHECK(o.order.contract.con_id == 111);
        CHECK(o.order.action == "BUY");
        CHECK(o.order.quantity == Catch::Approx(1));
        CHECK(o.order.order_type == "LMT");
        REQUIRE(o.order.lmt_price);
        CHECK(*o.order.lmt_price == Catch::Approx(1.0));
        CHECK(o.order.tif == "DAY");
        CHECK(o.order.account == "DU0000001");
        CHECK(o.order.client_id == 92);
        CHECK(o.order.perm_id == 5551234);
        CHECK(o.order.what_if);
        CHECK_FALSE(o.order.has_conditions);
        CHECK(o.state.status == "PreSubmitted");
        REQUIRE(o.state.init_margin_change);
        CHECK(*o.state.init_margin_change == Catch::Approx(115.03));
        CHECK_FALSE(o.state.commission);  // unset
        REQUIRE(o.state.min_commission);
        CHECK(o.state.commission_currency == "USD");
    }
    SECTION("an order that is really live") {
        FieldReader r = reader_of(open_order_fields(false));
        OpenOrder o;
        REQUIRE(decode_open_order(r, o));
        CHECK_FALSE(o.order.what_if);
    }
    SECTION("the OCA type and the trigger method are read (QB1 records what IB holds for an option's stop)") {
        auto f = open_order_fields(false);
        REQUIRE(f.value(52) == "3");  // ocaType
        REQUIRE(f.value(57) == "0");  // triggerMethod, after parentId
        f[57] = "4";
        FieldReader r = reader_of(f);
        OpenOrder o;
        REQUIRE(decode_open_order(r, o));
        CHECK(r.at_end());
        CHECK(o.order.oca_type == 3);
        CHECK(o.order.trigger_method == 4);
        CHECK(o.order.parent_id == 0);
    }
    SECTION("an empty delta-neutral type carries no extra fields") {
        FieldReader r = reader_of([] {
            auto f = open_order_fields(false, false);
            f[61 - 1] = "";  // the order type field (index 61 in the frame, 60 without the message id)
            return f;
        }());
        OpenOrder o;
        REQUIRE(decode_open_order(r, o));
        CHECK(r.at_end());
    }
    SECTION("an order with conditions keeps its state and flags the rest") {
        FieldReader r = reader_of(open_order_fields(false, true, 2));
        OpenOrder o;
        REQUIRE(decode_open_order(r, o));
        CHECK(o.order.has_conditions);
        CHECK(o.state.status == "PreSubmitted");
        CHECK(r.at_end());
    }
    SECTION("a frame that is a field short is refused") {
        auto f = open_order_fields(true);
        f.removeLast();
        FieldReader r = reader_of(f);
        OpenOrder o;
        CHECK_FALSE(decode_open_order(r, o));
    }
    SECTION("a frame with an extra field is left unread, so the connection will refuse it") {
        auto f = open_order_fields(true);
        f.push_back("extra");
        FieldReader r = reader_of(f);
        OpenOrder o;
        REQUIRE(decode_open_order(r, o));
        CHECK_FALSE(r.at_end());
    }
}

TEST_CASE("price conditions are encoded after the order's options and read back from open and completed orders", "[ibproto]") {
    const QList<QByteArray> plain = fields_of(*encode_place_order(10, test_stock(), test_limit_buy(), false));
    REQUIRE(plain.value(89) == "0");  // the condition count, after solicited, randomizeSize and randomizePrice
    OrderParams p = test_limit_buy();
    p.conditions = {PriceCondition{true, 585.5, 900001, "SMART", 2, false}, PriceCondition{false, 582, 900001, "SMART", 8, true}};
    p.conditions_ignore_rth = true;
    const QList<QByteArray> f = fields_of(*encode_place_order(10, test_stock(), p, false));
    CHECK(f.size() == plain.size() + 16);
    CHECK(f.mid(0, 89) == plain.mid(0, 89));
    CHECK(f.mid(89, 17) == QList<QByteArray>{"2",                                          // count
                                             "1", "a", "1", "585.5", "900001", "SMART", "2",  // type, and, at or above
                                             "1", "o", "0", "582.0", "900001", "SMART", "8",  // or, at or below
                                             "1", "0"});                                  // ignoreRth, cancelOrder
    CHECK(f.mid(106) == plain.mid(90));  // the adjusted-order fields and the rest are unchanged

    // openOrder: the conditions replace the count; the 24 fields after them are read as before.
    auto with_conditions = [](QList<QByteArray> frame, int at, const QList<QByteArray>& conds) {
        frame.removeAt(at);
        for (int i = 0; i < conds.size(); ++i) frame.insert(at + i, conds[i]);
        return frame;
    };
    const auto base = open_order_fields(false);
    const int at = int(base.size()) - 25;
    REQUIRE(base.value(at) == "0");
    SECTION("two price conditions, read in full") {
        FieldReader r = reader_of(with_conditions(base, at, {"2", "1", "a", "1", "585.5", "900001", "SMART", "2",
                                                             "1", "o", "0", "582.0", "900001", "SMART", "8", "1", "0"}));
        OpenOrder o;
        REQUIRE(decode_open_order(r, o));
        CHECK(r.at_end());
        CHECK(o.order.has_conditions);
        CHECK_FALSE(o.order.conditions_unread);
        REQUIRE(o.order.price_conditions.size() == 2);
        CHECK(o.order.price_conditions[0] == PriceCondition{true, 585.5, 900001, "SMART", 2, false});
        CHECK(o.order.price_conditions[1] == PriceCondition{false, 582, 900001, "SMART", 8, true});
        CHECK(o.order.conditions_ignore_rth);
        CHECK_FALSE(o.order.conditions_cancel_order);
        CHECK(o.state.status == "PreSubmitted");
    }
    SECTION("a condition of another kind after a price condition: the rest is unread, as before") {
        FieldReader r = reader_of(with_conditions(base, at, {"2", "1", "a", "1", "585.5", "900001", "SMART", "2", "3", "a", "1", "x"}));
        OpenOrder o;
        REQUIRE(decode_open_order(r, o));
        CHECK(r.at_end());
        CHECK(o.order.has_conditions);
        CHECK(o.order.conditions_unread);
        CHECK(o.order.price_conditions.size() == 1);
    }
    SECTION("a price condition whose price isn't a number is a corrupt frame") {
        FieldReader r = reader_of(with_conditions(base, at, {"1", "1", "a", "1", "abc", "900001", "SMART", "2", "0", "0"}));
        OpenOrder o;
        CHECK_FALSE(decode_open_order(r, o));
    }
    SECTION("a price condition a field short leaves the frame unreadable") {
        FieldReader r = reader_of(with_conditions(base, at, {"1", "1", "a", "1", "585.5", "900001", "SMART", "0", "0"}));
        OpenOrder o;
        const bool ok = decode_open_order(r, o);
        CHECK((!ok || !r.at_end()));  // either way the connection refuses the frame
    }
}

TEST_CASE("order status, executions, commissions and completed orders decode", "[ibproto]") {
    SECTION("order status") {
        FieldReader r = reader_of({"7", "Filled", "10", "0", "11.25", "5551234", "0", "11.25", "92", "", "0.0"});
        OrderStatus s;
        REQUIRE(decode_order_status(r, s));
        CHECK(r.at_end());
        CHECK(s.order_id == 7);
        CHECK(s.status == "Filled");
        CHECK(s.filled == Catch::Approx(10));
        CHECK(s.avg_fill_price == Catch::Approx(11.25));
        CHECK(s.perm_id == 5551234);
    }
    SECTION("execution") {
        FieldReader r = reader_of({"5", "7", "111", "TESTA", "STK", "", "0", "?", "", "SMART", "USD", "TESTA", "NMS",
                                   "0001.01.01", "20261209  10:15:00", "DU0000001", "NASDAQ", "BOT", "10", "11.25",
                                   "5551234", "92", "0", "10", "11.25", "ref", "", "", "", "1", ""});
        Execution e;
        REQUIRE(decode_exec_details(r, e));
        CHECK(r.at_end());
        CHECK(e.order_id == 7);
        CHECK(e.exec_id == "0001.01.01");
        CHECK(e.side == "BOT");
        CHECK(e.shares == Catch::Approx(10));
        CHECK(e.cum_qty == Catch::Approx(10));
        CHECK(e.last_liquidity == 1);
        FieldReader end = reader_of({"1", "5"});
        int id = 0;
        REQUIRE(decode_exec_details_end(end, id));
        CHECK(id == 5);
    }
    SECTION("commission report") {
        FieldReader r = reader_of({"1", "0001.01.01", "1.05", "USD", "1.7976931348623157E308", "1.7976931348623157E308", "0"});
        CommissionReport c;
        REQUIRE(decode_commission_report(r, c));
        CHECK(r.at_end());
        CHECK(c.commission == Catch::Approx(1.05));
        CHECK_FALSE(c.realized_pnl);
    }
    SECTION("completed order") {
        const QList<QByteArray> cf{"111", "TESTA", "STK", "", "0", "?", "", "SMART", "USD", "TESTA", "NMS",
                                   "BUY", "10", "LMT", "11.5", "0.0", "DAY", "", "DU0000001", "", "0", "", "5551234",
                                   "0", "0", "0", "",              // outsideRth, hidden, discretionary, goodAfterTime
                                   "", "", "",                     // fa*
                                   "", "", "", "", "", "0", "", "-1",  // modelCode, goodTillDate, rule80A, percentOffset, settlingFirm, slot, loc, exempt
                                   "", "", "", "", "",             // startingPrice ... stockRangeUpper
                                   "2147483647", "0", "0", "", "3", "0", "", "0",  // displaySize, sweep, allOrNone, minQty, ocaType, trigger, vol, volType
                                   "", "",                         // delta-neutral type, aux (none)
                                   "0", "0", "", "",               // continuousUpdate, referencePriceType, trailStopPrice, trailingPercent
                                   "",                             // comboLegsDescrip
                                   "0", "0", "0",                  // legs
                                   "2147483647", "2147483647", "", // scale
                                   "",                             // hedge
                                   "", "IB", "0", "0",             // clearingAccount, clearingIntent, notHeld, dnc
                                   "",                             // algo
                                   "0", "Filled", "0", "0",        // solicited, status, randomizeSize, randomizePrice
                                   "0",                            // conditions
                                   "", "", "", "0", "0", "", "10", "", "0", "", "0", "0", "", "20261209 10:15:00 UTC", "Filled",
                                   "", "100", "0.02", "", ""};
        FieldReader r = reader_of(cf);
        OpenOrder o;
        REQUIRE(decode_completed_order(r, o));
        CHECK(r.at_end());
        CHECK(o.order.action == "BUY");
        CHECK(o.order.perm_id == 5551234);
        CHECK(o.order.filled_quantity == Catch::Approx(10));
        CHECK(o.state.status == "Filled");
        CHECK(o.state.completed_status == "Filled");
        CHECK_FALSE(o.order.has_conditions);

        // The same order with a price condition: read in full, and the fill and completion that follow it too.
        QList<QByteArray> with_cond = cf;
        const int at = int(with_cond.indexOf("Filled")) + 3;  // status, randomizeSize, randomizePrice, then the count
        REQUIRE(with_cond.value(at) == "0");
        with_cond.removeAt(at);
        const QList<QByteArray> cond{"1", "1", "a", "0", "99.25", "222", "SMART", "0", "0", "0"};
        for (int i = 0; i < cond.size(); ++i) with_cond.insert(at + i, cond[i]);
        FieldReader rc = reader_of(with_cond);
        OpenOrder oc;
        REQUIRE(decode_completed_order(rc, oc));
        CHECK(rc.at_end());
        REQUIRE(oc.order.price_conditions.size() == 1);
        CHECK(oc.order.price_conditions[0] == PriceCondition{false, 99.25, 222, "SMART", 0, false});
        CHECK_FALSE(oc.order.conditions_unread);
        CHECK(oc.order.filled_quantity == Catch::Approx(10));
        CHECK(oc.state.completed_status == "Filled");
    }
}

// Hidden: a what-if order preview and the order/execution queries on a real paper TWS. Needs
// SWA_IB_LIVE_PORT. It refuses a non-paper account, sends the order only after checking that the encoded
// frame has the what-if flag set, and checks that no order is open afterwards.
TEST_CASE("a real paper TWS previews an order and answers the order queries", "[.ib-live]") {
    const int port = qEnvironmentVariableIntValue("SWA_IB_LIVE_PORT");
    if (port <= 0) SKIP("SWA_IB_LIVE_PORT is not set");
    Connection conn;
    bool is_ready = false;
    QString why;
    QObject::connect(&conn, &Connection::ready, &conn, [&] { is_ready = true; });
    QObject::connect(&conn, &Connection::closed, &conn, [&](const QString& r, bool) { why = r; });
    ContractDetails stock;
    int details_end = 0, open_end = 0, completed_end = 0, exec_end = 0, open_orders = 0, previews = 0;
    int completed_with_conditions = 0, completed_unread = 0;  // B9: completed orders read past their price conditions
    OpenOrder preview;
    conn.on(msg_in::ContractData, [&](FieldReader& r) { decode_contract_data(r, stock); });
    conn.on(msg_in::ContractDataEnd, [&](FieldReader& r) {
        int id = 0;
        if (decode_contract_data_end(r, id)) ++details_end;
    });
    conn.on(msg_in::OpenOrder, [&](FieldReader& r) {
        OpenOrder o;
        if (!decode_open_order(r, o)) return;
        if (o.order.what_if) {
            preview = o;
            ++previews;
        } else {
            ++open_orders;
        }
    });
    conn.on(msg_in::OpenOrderEnd, [&](FieldReader& r) {
        if (decode_open_order_end(r)) ++open_end;
    });
    conn.on(msg_in::OrderStatus, [&](FieldReader& r) {
        OrderStatus s;
        decode_order_status(r, s);
    });
    conn.on(msg_in::CompletedOrder, [&](FieldReader& r) {
        OpenOrder o;
        if (!decode_completed_order(r, o)) return;
        if (o.order.conditions_unread) ++completed_unread;
        // Read past the conditions to the end of the frame: the completed status is near the end (the connection closes
        // on a frame with fields left over or missing, which the REQUIRE below catches).
        else if (!o.order.price_conditions.isEmpty() && !o.state.completed_status.isEmpty()) ++completed_with_conditions;
    });
    conn.on(msg_in::CompletedOrdersEnd, [&](FieldReader& r) {
        if (decode_completed_orders_end(r)) ++completed_end;
    });
    conn.on(msg_in::ExecDetails, [&](FieldReader& r) {
        Execution e;
        decode_exec_details(r, e);
    });
    conn.on(msg_in::ExecDetailsEnd, [&](FieldReader& r) {
        int id;
        if (decode_exec_details_end(r, id)) ++exec_end;
    });
    conn.on(msg_in::CommissionReport, [&](FieldReader& r) {
        CommissionReport c;
        decode_commission_report(r, c);
    });
    Connection::Options o;
    o.client_id = 98;
    conn.open("127.0.0.1", quint16(port), o);
    for (int i = 0; i < 100 && !is_ready && why.isEmpty(); ++i) swa_test::spin(100);
    REQUIRE(is_ready);
    REQUIRE_FALSE(conn.accounts().isEmpty());
    for (const QString& a : conn.accounts()) REQUIRE(a.startsWith("DU"));

    Contract aapl;
    aapl.symbol = "AAPL";
    aapl.sec_type = "STK";
    aapl.exchange = "SMART";
    aapl.currency = "USD";
    conn.send(encode_req_contract_data(conn.next_request_id(), aapl));
    conn.send(encode_req_all_open_orders());
    conn.send(encode_req_completed_orders(false));
    ExecutionFilter filter;
    conn.send(encode_req_executions(conn.next_request_id(), filter));
    for (int i = 0; i < 100 && (details_end == 0 || open_end == 0 || completed_end == 0 || exec_end == 0) && why.isEmpty(); ++i)
        swa_test::spin(100);
    INFO("closed: " << why.toStdString());
    REQUIRE(why.isEmpty());
    REQUIRE(stock.contract.con_id > 0);
    // A completed order with price conditions is there after a B9 spike run the same day; with none, nothing is shown.
    std::printf("[orders] completed orders read with price conditions: %d (other conditions, unread: %d)\n",
                completed_with_conditions, completed_unread);
    const int open_before = open_orders;

    OrderParams p = test_limit_buy();  // a limit far from the market, DAY
    p.lmt_price = 1.0;
    const auto frame = encode_place_order(conn.next_request_id(), stock.contract, p, true);
    REQUIRE(frame);
    REQUIRE(fields_of(*frame).value(84) == "1");  // the what-if flag: this is a preview, not an order
    conn.send(*frame);
    for (int i = 0; i < 100 && previews == 0 && why.isEmpty(); ++i) swa_test::spin(100);
    CHECK(why.isEmpty());
    REQUIRE(previews > 0);
    CHECK(preview.order.what_if);
    CHECK(preview.order.action == "BUY");
    CHECK(preview.state.init_margin_change.has_value());

    open_orders = 0;
    open_end = 0;
    conn.send(encode_req_all_open_orders());
    for (int i = 0; i < 50 && open_end == 0 && why.isEmpty(); ++i) swa_test::spin(100);
    CHECK(open_orders == open_before);  // the preview left nothing open
    conn.close();
}
