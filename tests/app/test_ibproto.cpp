// SPDX-License-Identifier: Apache-2.0
// SWA tests: the IB protocol core (docs/ib-alpaca-trading-plan.md, Phase 4; decision 0010). Synthetic only:
// hand-written frames against FakeIbServer, a made-up account id, no recorded IB traffic.
#include <QTcpServer>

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
