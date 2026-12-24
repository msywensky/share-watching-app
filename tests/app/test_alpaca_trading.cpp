// SPDX-License-Identifier: Apache-2.0
// Phases A0 and A1 of docs/alpaca-trading-plan.md: the parsers, the order lane's refusal rules, the trade_updates handshake,
// the account reads, and the router that refuses every order. Every response here is synthetic, written from Alpaca's
// public documentation.
#include "test_support.hpp"
#include <array>

#include "broker_conformance.hpp"
#include "restart_equivalence.hpp"

#include "alpaca/alpaca_providers.hpp"
#include "alpaca/alpaca_trading.hpp"

#include <QUrlQuery>
#include <QWebSocket>
#include <QWebSocketServer>

#include <algorithm>
#include <map>
#include <mutex>

using namespace swa;
using namespace swa_test;
namespace mp_ = swa::market::msgpack;
namespace alp_trading = swa::alpaca::trading;

namespace {

alpaca::Config paper_config() {
    alpaca::Config c;
    c.key_id = "PKTESTKEY";
    c.secret = "test-secret";
    c.trading_host_override = "https://paper-api.alpaca.markets";
    return c;
}

const char* kAccountJson = R"({"account_number":"PA1234567","status":"ACTIVE","currency":"USD",
    "trading_blocked":false,"account_blocked":false,"pattern_day_trader":false,
    "buying_power":"50000.00","cash":"25000.00","equity":"50100.00","options_buying_power":"25000",
    "options_approved_level":2,"options_trading_level":2})";

const char* kPositionsJson = R"([
  {"symbol":"AAPL","asset_class":"us_equity","qty":"10","side":"long","avg_entry_price":"190.5",
   "current_price":"195.0","market_value":"1950","unrealized_pl":"45","unrealized_intraday_pl":"5"},
  {"symbol":"AAPL991218C00250000","asset_class":"us_option","qty":"-2","side":"short",
   "avg_entry_price":"6.05","market_value":"-1210"}])";

}  // namespace

// ================================================================ parsers
TEST_CASE("the account reply gives the number, status, buying power and options levels", "[alpaca][trading][parse]") {
    const auto a = alp_trading::parse_account(kAccountJson);
    REQUIRE(a.valid);
    CHECK(a.account_number == "PA1234567");
    CHECK(a.status == "ACTIVE");
    CHECK(a.buying_power == 50000.0);
    CHECK(a.cash == 25000.0);
    CHECK(a.options_buying_power == 25000.0);
    CHECK(a.options_approved_level == "2");
    CHECK_FALSE(a.trading_blocked);
    CHECK_FALSE(alp_trading::parse_account("{}").valid);
}

TEST_CASE("positions: shorts are negative, option cost is per premium point, options use multiplier 100", "[alpaca][trading][parse]") {
    const auto list = alp_trading::parse_positions(kPositionsJson, "PA1234567", 42);
    REQUIRE(list.size() == 2);
    CHECK(list[0].symbol == "AAPL");
    CHECK(list[0].kind == InstrumentKind::Stock);
    CHECK(list[0].qty == 10.0);
    CHECK(list[0].avg_cost == 190.5);
    CHECK(list[0].multiplier == 1.0);
    CHECK(list[0].account == "PA1234567");
    CHECK(list[0].time == 42);

    CHECK(list[1].kind == InstrumentKind::Option);
    CHECK(list[1].qty == -2.0);
    CHECK(list[1].avg_cost == 6.05);      // per share of premium, as the docs' example: 2 x 6.05 x 100 = 1210
    CHECK(list[1].multiplier == 100.0);
    CHECK(list[1].market_value.value_or(0) == -1210.0);
}

TEST_CASE("positions without a symbol or quantity are skipped; an unknown class is shown by name", "[alpaca][trading][parse]") {
    const auto list = alp_trading::parse_positions(
        R"([{"symbol":"","asset_class":"us_equity","qty":"1"},{"symbol":"BTCUSD","asset_class":"crypto","qty":"0.5"},{"symbol":"X","asset_class":"us_equity"}])",
        "PA1", 0);
    REQUIRE(list.size() == 1);
    CHECK(list[0].symbol == "BTCUSD");
    CHECK_FALSE(list[0].kind.has_value());
    CHECK(list[0].description == "crypto");
}

TEST_CASE("only a 4xx with a parseable Alpaca code is a refusal; 429, 5xx and unreadable bodies are not", "[alpaca][trading][errors]") {
    const auto refused = alp_trading::parse_error(422, R"({"code":42210000,"message":"position intent mismatch, inferred: sell_to_open, specified: buy_to_open"})");
    CHECK(refused.definite());
    CHECK(refused.code == 42210000);
    CHECK(refused.message.contains("position intent mismatch"));

    CHECK(alp_trading::parse_error(403, R"({"code":40310000,"message":"insufficient buying power"})").definite());
    CHECK(alp_trading::parse_error(404, R"({"code":40410000,"message":"order not found"})").definite());
    CHECK_FALSE(alp_trading::parse_error(429, R"({"code":42910000,"message":"too many requests"})").definite());
    CHECK_FALSE(alp_trading::parse_error(500, R"({"code":50010000,"message":"internal"})").definite());
    CHECK_FALSE(alp_trading::parse_error(422, "not json at all").definite());
    CHECK_FALSE(alp_trading::parse_error(0, {}).definite());
}

TEST_CASE("the paper flag comes from the trading host", "[alpaca][trading][parse]") {
    CHECK(alp_trading::paper_of_host("https://paper-api.alpaca.markets") == hub::BrokerPaper::Paper);
    CHECK(alp_trading::paper_of_host("https://api.alpaca.markets") == hub::BrokerPaper::Live);
    CHECK(alp_trading::paper_of_host("http://127.0.0.1:8080") == hub::BrokerPaper::Unknown);
    CHECK(alp_trading::paper_of_host("https://api.alpaca.markets.example.com") == hub::BrokerPaper::Unknown);
}

TEST_CASE("a stream frame reads as JSON text and as MessagePack, to the same object", "[alpaca][trading][parse]") {
    CHECK(alp_trading::frame_json(R"({"stream":"listening","data":{"streams":["trade_updates"]}})").value("stream").toString() == "listening");

    mp_::Writer w;
    w.map(2).str("stream").str("trade_updates").str("data").map(1).str("event").str("new");
    const auto obj = alp_trading::frame_json(w.bytes());
    CHECK(obj.value("stream").toString() == "trade_updates");
    CHECK(obj.value("data").toObject().value("event").toString() == "new");

    CHECK(alp_trading::frame_json("\x01garbage").isEmpty());
}

TEST_CASE("the trade stream URL follows the trading host", "[alpaca][trading][parse]") {
    CHECK(alp_trading::AlpacaTradeStream::url_for("https://paper-api.alpaca.markets") == "wss://paper-api.alpaca.markets/stream");
    CHECK(alp_trading::AlpacaTradeStream::url_for("http://127.0.0.1:9000") == "ws://127.0.0.1:9000/stream");
}

// ================================================================ order lane
TEST_CASE("the order lane sends a POST with its method and body, then reports the reply", "[alpaca][trading][lane]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest&) { return http(200, "{\"id\":\"o1\"}"); };
    alp_trading::AlpacaOrderLane lane(std::move(t), 60);

    market::HttpRequest req;
    req.url = QUrl("https://paper-api.alpaca.markets/v2/orders");
    req.method = "POST";
    req.body = R"({"symbol":"AAPL"})";
    int written_sent = -1;
    int replies = 0;
    int reply_status = 0;
    lane.send(req, 0, nullptr, [&](bool sent, QString) { written_sent = sent ? 1 : 0; },
              [&](const market::HttpResponse& r) { ++replies; reply_status = r.status; });
    CHECK(written_sent == 1);  // written before the reply, from the transport's point of view
    wait_until([&] { return replies == 1; });
    REQUIRE(shared->count() == 1);
    const auto sent = shared->all().first();
    CHECK(sent.method == "POST");
    CHECK(sent.body == R"({"symbol":"AAPL"})");
    CHECK(reply_status == 200);
}

TEST_CASE("the order lane never sends a request whose check fails, and says why", "[alpaca][trading][lane]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest&) { return http(200, "{}"); };
    alp_trading::AlpacaOrderLane lane(std::move(t), 60);

    market::HttpRequest req;
    req.url = QUrl("https://paper-api.alpaca.markets/v2/orders");
    req.method = "POST";
    QString reason;
    bool sent = true;
    lane.send(req, 0, [] { return QString("the connection is not the current one"); },
              [&](bool s, QString m) { sent = s; reason = m; }, [](const market::HttpResponse&) {});
    CHECK_FALSE(sent);
    CHECK(reason == "the connection is not the current one");
    spin(50);
    CHECK(shared->count() == 0);
}

TEST_CASE("the order lane refuses a request whose deadline has passed, without sending it", "[alpaca][trading][lane]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    alp_trading::AlpacaOrderLane lane(std::move(t), 60);
    market::HttpRequest req;
    req.url = QUrl("https://paper-api.alpaca.markets/v2/orders/x");
    req.method = "DELETE";
    bool sent = true;
    lane.send(req, now_ms() - 1000, nullptr, [&](bool s, QString) { sent = s; }, [](const market::HttpResponse&) {});
    CHECK_FALSE(sent);
    spin(50);
    CHECK(shared->count() == 0);
}

TEST_CASE("the order lane's bucket holds a request back when it is empty", "[alpaca][trading][lane]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest&) { return http(200, "{}"); };
    alp_trading::AlpacaOrderLane lane(std::move(t), 2);  // two tokens; the refill is 30 s away, so the third waits
    market::HttpRequest req;
    req.url = QUrl("https://paper-api.alpaca.markets/v2/orders");
    req.method = "POST";
    for (int i = 0; i < 3; ++i) lane.send(req, 0, nullptr, [](bool, QString) {}, [](const market::HttpResponse&) {});
    spin(100);
    CHECK(shared->count() == 2);
    CHECK(lane.queued() == 1);
}

// ================================================================ trade_updates handshake (a local stand-in for Alpaca)
namespace {
// Answers the auth message with "authorized", the listen message with "listening", and then one trade_updates frame.
// Frames are JSON text, as the docs' examples are. Synthetic.
class FakeTradeUpdates : public QObject {
public:
    FakeTradeUpdates() : server("fake-trade-updates", QWebSocketServer::NonSecureMode) {
        REQUIRE(server.listen(QHostAddress::LocalHost, 0));
        connect(&server, &QWebSocketServer::newConnection, this, [this] {
            socket = server.nextPendingConnection();
            connect(socket, &QWebSocket::textMessageReceived, this, [this](const QString& text) {
                const QJsonObject m = QJsonDocument::fromJson(text.toUtf8()).object();
                const QString action = m.value("action").toString();
                if (action == "auth") {
                    auths += m.value("key").toString() == "PKTESTKEY" ? 1 : 0;
                    socket->sendTextMessage(R"({"stream":"authorization","data":{"status":"authorized","action":"authenticate"}})");
                } else if (action == "listen") {
                    socket->sendTextMessage(R"({"stream":"listening","data":{"streams":["trade_updates"]}})");
                    socket->sendTextMessage(R"({"stream":"trade_updates","data":{"event":"new","execution_id":"","order":{"id":"o1","symbol":"AAPL"}}})");
                }
            });
        });
    }
    quint16 port() const { return server.serverPort(); }
    QWebSocketServer server;
    QWebSocket* socket{nullptr};
    int auths{0};
};
}  // namespace

TEST_CASE("the trade stream authenticates, listens to trade_updates, and hands the frames over", "[alpaca][trading][stream]") {
    FakeTradeUpdates fake;
    alpaca::Config cfg = paper_config();
    cfg.trading_host_override = QString("http://127.0.0.1:%1").arg(fake.port());

    std::mutex m;
    std::vector<alp_trading::AlpacaTradeStream::State> states;
    QStringList events;
    alp_trading::AlpacaTradeStream::Callbacks cb;
    cb.state = [&](alp_trading::AlpacaTradeStream::State s, QString) {
        std::lock_guard l(m);
        states.push_back(s);
    };
    cb.frame = [&](const QJsonObject& f) {
        std::lock_guard l(m);
        events.push_back(f.value("data").toObject().value("event").toString());
    };
    alp_trading::AlpacaTradeStream stream(cfg, cb);
    stream.start();
    const bool listening = wait_until([&] {
        std::lock_guard l(m);
        return std::find(states.begin(), states.end(), alp_trading::AlpacaTradeStream::State::Listening) != states.end();
    });
    const bool got_event = wait_until([&] {
        std::lock_guard l(m);
        return !events.isEmpty();
    });
    stream.stop();
    CHECK(listening);
    CHECK(got_event);
    CHECK(fake.auths == 1);
    std::lock_guard l(m);
    REQUIRE(!events.isEmpty());
    CHECK(events.first() == "new");
}

// ================================================================ account (A1, read-only)
TEST_CASE("the account reads the account and positions, and publishes a complete list", "[alpaca][trading][account]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/account") return http(200, kAccountJson);
        if (r.url.path() == "/v2/positions") return http(200, kPositionsJson);
        return http(404, "{}");
    };
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    std::vector<market::PositionList> lists;
    auto sub = hub.subscribe_direct(market::PositionsTopic{"alpaca"}, [&](const market::PositionList& l) { lists.push_back(l); });
    int accounts_seen = 0;
    account.set_on_account([&](const alp_trading::AccountInfo& info) { accounts_seen += info.valid ? 1 : 0; });

    account.reload();
    const bool done = wait_until([&] { return !lists.empty() && lists.back().complete; });
    CHECK(done);
    CHECK(accounts_seen == 1);
    CHECK(shared->count_path("/v2/account") == 1);
    CHECK(shared->count_path("/v2/positions") == 1);
    REQUIRE(!lists.empty());
    CHECK(lists.back().positions.size() == 2);
    CHECK(account.held("AAPL") == std::optional<double>(10.0));
    CHECK(account.held("AAPL991218C00250000") == std::optional<double>(-2.0));
    CHECK(account.held("MSFT") == std::optional<double>(0.0));
}

// A read sent on one connection and answered after a reconnect may predate fills reported while the stream was down: its
// list carries the connection it was read on (so the order service doesn't trust it), and the positions are read again.
TEST_CASE("a positions read that straddles a reconnect carries its own connection, and is read again", "[alpaca][trading][account]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/account") return http(200, kAccountJson);
        if (r.url.path() == "/v2/positions") return http(200, kPositionsJson);
        return http(404, "{}");
    };
    shared->delay = [](const market::HttpRequest&) { return 150; };
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    quint64 generation = 1;
    account.set_generation_source([&] { return generation; });
    std::vector<market::PositionList> lists;
    auto sub = hub.subscribe_direct(market::PositionsTopic{"alpaca"}, [&](const market::PositionList& l) { lists.push_back(l); });

    account.reload();
    REQUIRE(wait_until([&] { return shared->count_path("/v2/positions") == 1; }));
    ++generation;  // the stream reconnected while the read was out
    REQUIRE(wait_until([&] { return !lists.empty(); }));
    CHECK(lists.front().complete);
    CHECK(lists.front().generation == 1);  // not the new connection's
    REQUIRE(wait_until([&] { return lists.size() >= 2; }));
    CHECK(shared->count_path("/v2/positions") == 2);
    CHECK(lists.back().complete);
    CHECK(lists.back().generation == 2);
}

TEST_CASE("the account summary carries the day's P&L and the positions' unrealised total", "[alpaca][trading][account]") {
    SECTION("the figures") {
        alp_trading::AccountInfo a;
        a.equity = 50100;
        a.last_equity = 49850.5;
        CHECK(alp_trading::day_pnl_of(a) == std::optional<double>(249.5));
        a.last_equity = kNaN;  // not reported: no figure, never 0
        CHECK_FALSE(alp_trading::day_pnl_of(a));

        CHECK_FALSE(alp_trading::unrealised_of(std::nullopt));  // positions not read
        CHECK(alp_trading::unrealised_of(QVector<market::Position>{}) == std::optional<double>(0.0));
        const auto list = alp_trading::parse_positions(kPositionsJson, "PA1234567", 1);
        CHECK_FALSE(alp_trading::unrealised_of(list));  // the option position reports no unrealized_pl
        auto all = list;
        all[1].unrealised = -60;
        CHECK(alp_trading::unrealised_of(all) == std::optional<double>(-15.0));  // 45 - 60
    }
    SECTION("published with the account") {
        auto t = std::make_unique<FakeHttp>();
        t->shared->handler = [](const market::HttpRequest& r) {
            if (r.url.path() == "/v2/account")
                return http(200, R"({"account_number":"PA1234567","status":"ACTIVE","currency":"USD","cash":"25000",)"
                                 R"("equity":"50100.00","last_equity":"50000.00","buying_power":"50000"})");
            if (r.url.path() == "/v2/positions")
                return http(200, R"([{"symbol":"AAPL","asset_class":"us_equity","qty":"10","side":"long",)"
                                 R"("avg_entry_price":"190.5","unrealized_pl":"45","unrealized_intraday_pl":"5"}])");
            return http(404, "{}");
        };
        alpaca::AlpacaRest rest(paper_config(), std::move(t));
        hub::DataHub hub;
        alp_trading::AlpacaAccount account(rest, hub);
        account.reload();
        REQUIRE(wait_until([&] { return hub.last(market::AccountSummaryTopic{"alpaca", "PA1234567"}).has_value(); }));
        const auto s = *hub.last(market::AccountSummaryTopic{"alpaca", "PA1234567"});
        CHECK(s.day_pnl == std::optional<double>(100.0));
        CHECK(s.unrealised == std::optional<double>(45.0));
        CHECK_FALSE(s.realised);  // Alpaca doesn't report it
    }
}

TEST_CASE("a failed positions read leaves the list incomplete, so nothing counts as a close", "[alpaca][trading][account]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/account") return http(200, kAccountJson);
        return http(500, R"({"code":50010000,"message":"unavailable"})");
    };
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    std::vector<market::PositionList> lists;
    auto sub = hub.subscribe_direct(market::PositionsTopic{"alpaca"}, [&](const market::PositionList& l) { lists.push_back(l); });

    account.reload();
    const bool done = wait_until([&] { return !lists.empty(); });
    CHECK(done);
    REQUIRE(!lists.empty());
    CHECK_FALSE(lists.back().complete);
    CHECK(lists.back().positions.isEmpty());
    CHECK_FALSE(account.complete_positions().has_value());
    CHECK_FALSE(account.held("AAPL").has_value());  // nullopt: a close can't be sized against it
}

// ================================================================ A1 rules: restart, empty list, fractions, timer, gates
TEST_CASE("a fresh account has no complete list, so nothing counts as a close before a read", "[alpaca][trading][account]") {
    // Positions from an earlier run are never loaded as complete (plan A1, item 8): a new account starts with none.
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    CHECK_FALSE(account.complete_positions().has_value());
    CHECK_FALSE(account.held("AAPL").has_value());
    CHECK_FALSE(account.info().has_value());
    CHECK(shared->count() == 0);  // nothing is read until start()
}

TEST_CASE("an empty positions reply is a complete list with no positions, not a list that isn't loaded", "[alpaca][trading][account]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/account") return http(200, kAccountJson);
        return http(200, "[]");
    };
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    std::vector<market::PositionList> lists;
    auto sub = hub.subscribe_direct(market::PositionsTopic{"alpaca"}, [&](const market::PositionList& l) { lists.push_back(l); });
    account.reload();
    CHECK(wait_until([&] { return !lists.empty() && lists.back().complete; }));
    CHECK(lists.back().positions.isEmpty());
    CHECK(account.held("AAPL") == std::optional<double>(0.0));
}

TEST_CASE("a fractional stock position is parsed with its available quantity", "[alpaca][trading][parse]") {
    const auto list = alp_trading::parse_positions(
        R"([{"symbol":"NVDA","asset_class":"us_equity","qty":"0.5","side":"long","avg_entry_price":"120","qty_available":"0.5"}])",
        "PA1", 0);
    REQUIRE(list.size() == 1);
    CHECK(list[0].qty == 0.5);
    CHECK(list[0].kind == InstrumentKind::Stock);
    CHECK(list[0].available == std::optional<double>(0.5));
}

TEST_CASE("an option's available quantity is read from qty_available; a missing one stays empty", "[alpaca][trading][parse]") {
    const auto list = alp_trading::parse_positions(
        R"([{"symbol":"AAPL991218C00250000","asset_class":"us_option","qty":"-2","side":"short","avg_entry_price":"6.05","qty_available":"0"},
            {"symbol":"MSFT","asset_class":"us_equity","qty":"3","side":"long","avg_entry_price":"300"}])",
        "PA1", 0);
    REQUIRE(list.size() == 2);
    CHECK(list[0].available == std::optional<double>(0.0));
    CHECK_FALSE(list[1].available.has_value());
}

TEST_CASE("the account refresh runs every 30 seconds only while trading is on for the account", "[alpaca][trading][account]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/account") return http(200, kAccountJson);
        return http(200, "[]");
    };
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    CHECK(account.refresh_interval_ms() == 30000);
    account.start();  // the portfolio calls this: one read now, no timer while trading is off
    CHECK(wait_until([&] { return shared->count_path("/v2/account") == 1; }));
    CHECK_FALSE(account.refresh_running());
    account.set_trading_enabled(true);
    CHECK(account.refresh_running());
    account.set_trading_enabled(false);
    CHECK_FALSE(account.refresh_running());
    account.set_trading_enabled(true);
    account.stop();  // the portfolio stops the account when the app closes
    CHECK_FALSE(account.refresh_running());
}

TEST_CASE("switching trading on before start() waits for start(), and stop() ends the refresh", "[alpaca][trading][account]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/account") return http(200, kAccountJson);
        return http(200, "[]");
    };
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    account.set_trading_enabled(true);
    CHECK_FALSE(account.refresh_running());  // not started yet: no reads, no timer
    account.start();
    CHECK(account.refresh_running());
    account.stop();
    CHECK_FALSE(account.refresh_running());
}

TEST_CASE("a failed account read keeps the account number, so the trading switch still applies", "[alpaca][trading][account]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    bool fail = false;
    shared->handler = [&fail](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/account") return fail ? http(403, R"({"code":40310000,"message":"forbidden"})") : http(200, kAccountJson);
        return http(200, "[]");
    };
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    account.set_trading_enabled(true);
    account.start();
    CHECK(wait_until([&] { return account.info().has_value(); }));
    CHECK(account.account_number() == "PA1234567");
    fail = true;
    account.reload();
    CHECK(wait_until([&] { return shared->count_path("/v2/account") == 2; }));
    spin(50);
    CHECK_FALSE(account.info().has_value());        // the read failed: the status is not known
    CHECK(account.account_number() == "PA1234567");       // but the number is the same account's
    CHECK(account.refresh_running());               // and the refresh keeps running
    account.stop();
}

TEST_CASE("the router reports the account gates as the reason it can't trade", "[alpaca][trading][router]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/account") {
            return http(200, R"({"account_number":"PA1","status":"ACTIVE","trading_blocked":true,"account_blocked":false})");
        }
        return http(200, "[]");
    };
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    alp_trading::AlpacaOrderRouter router(account, rest, hub, nullptr, std::make_unique<FakeHttp>());
    CHECK(router.trading_blocked().contains("not been read"));  // before the read
    account.reload();
    CHECK(wait_until([&] { return account.info().has_value(); }));
    CHECK(router.trading_blocked().contains("blocked trading"));
}

// ================================================================ router (A0: refuses every order)
TEST_CASE("an op from no current connection is refused and nothing is sent", "[alpaca][trading][router]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    alpaca::AlpacaRest rest(paper_config(), std::move(t));
    hub::DataHub hub;
    alp_trading::AlpacaAccount account(rest, hub);
    alp_trading::AlpacaOrderRouter router(account, rest, hub, nullptr, std::make_unique<FakeHttp>());
    CHECK(router.capabilities().options);  // single-leg options from A4
    CHECK_FALSE(router.capabilities().multi_leg);
    CHECK_FALSE(router.capabilities().modify_keeps_id);
    // The account has not been read: trading is blocked, whatever the op says.
    CHECK_FALSE(router.trading_blocked().isEmpty());

    bool refused = false;
    router.dispatch(market::OrderOp{}, [&](market::DispatchResult r) { refused = !r.sent; });
    CHECK(refused);
    CHECK(shared->count() == 0);  // nothing went to Alpaca
}

// ================================================================ A2: contracts and ticket quotes (plan A2)
namespace {

const char* kAssetJson = R"({"id":"b0b6dd9d-8b9b-48a9-ba46-b9d54906e420","class":"us_equity","exchange":"NASDAQ",
    "symbol":"AAPL","name":"Apple Inc. Common Stock","status":"active","tradable":true})";

// A synthetic option record: 250 call expiring 18 December 2099, standard, not in the penny program. The expiry is far
// out because the router refuses a contract that expired before today (it read 2026-12-18 until that date passed).
const char* kOptionJson = R"({"id":"a1b2c3d4-0000-4000-8000-000000000001","symbol":"AAPL991218C00250000",
    "name":"AAPL Dec 2099 250 Call","status":"active","tradable":true,"expiration_date":"2099-12-18",
    "root_symbol":"AAPL","underlying_symbol":"AAPL","type":"call","style":"american","strike_price":"250",
    "multiplier":"100","size":"100","ppind":false})";

const char* kOCC = "AAPL991218C00250000";

Instrument stock_instrument(const QString& code) {
    Instrument in;
    in.code = code;
    in.kind = InstrumentKind::Stock;
    in.exchange = "NASDAQ";
    return in;
}

Instrument option_instrument(const QString& code) {
    Instrument in;
    in.code = code;
    in.kind = InstrumentKind::Option;
    in.exchange = "USOPT";
    in.expiry = QDate(2099, 12, 18);
    in.strike = 250;
    in.right = QChar('C');
    in.multiplier = 100;
    in.option_root = "AAPL";
    return in;
}

// A router over a scripted Alpaca and a temporary user store (the contract cache).
struct RouterRig {
    std::shared_ptr<FakeHttp::Shared> shared;
    std::unique_ptr<alpaca::AlpacaRest> rest;
    hub::DataHub hub;
    std::unique_ptr<alp_trading::AlpacaAccount> account;
    TempStores stores;
    std::unique_ptr<alp_trading::AlpacaOrderRouter> router;

    explicit RouterRig(std::function<market::HttpResponse(const market::HttpRequest&)> handler, bool cache = true) {
        auto t = std::make_unique<FakeHttp>();
        shared = t->shared;
        shared->handler = std::move(handler);
        rest = std::make_unique<alpaca::AlpacaRest>(paper_config(), std::move(t));
        account = std::make_unique<alp_trading::AlpacaAccount>(*rest, hub);
        router = std::make_unique<alp_trading::AlpacaOrderRouter>(*account, *rest, hub, cache ? stores.user.get() : nullptr, std::make_unique<FakeHttp>());
    }
};

market::BrokerContract resolve_now(alp_trading::AlpacaOrderRouter& router, const Instrument& in) {
    std::optional<market::BrokerContract> out;
    router.resolve(in, [&](market::BrokerContract c) { out = c; });
    wait_until([&] { return out.has_value(); }, 3000);
    return out.value_or(market::BrokerContract{});
}

// Answers the two contract endpoints from the given bodies, with the status given for a path.
market::HttpResponse answer_contracts(const market::HttpRequest& r, const QByteArray& asset, const QByteArray& option) {
    const QString path = r.url.path();
    if (path.startsWith("/v2/assets/")) return http(200, asset);
    if (path.startsWith("/v2/options/contracts/")) return http(200, option);
    return http(404, "{}");
}

}  // namespace

TEST_CASE("an asset record keeps its class and status", "[alpaca][trading][parse]") {
    alpaca::Asset a;
    REQUIRE(alpaca::parse_asset(kAssetJson, a));
    CHECK(a.id == "b0b6dd9d-8b9b-48a9-ba46-b9d54906e420");
    CHECK(a.symbol == "AAPL");
    CHECK(a.asset_class == "us_equity");
    CHECK(a.status == "active");
    CHECK(a.tradable);
    alpaca::Asset none;
    CHECK_FALSE(alpaca::parse_asset("[]", none));
}

TEST_CASE("an option contract record is standard unless its size, multiplier or root says otherwise", "[alpaca][trading][parse]") {
    bool ok = false;
    const auto standard = alpaca::parse_option_contract(kOptionJson, &ok);
    REQUIRE(ok);
    CHECK(standard.standard());
    CHECK_FALSE(standard.adjusted());
    CHECK_FALSE(standard.penny);
    CHECK(standard.status == "active");
    CHECK(standard.contract.instrument.expiry == QDate(2099, 12, 18));

    const auto penny = alpaca::parse_option_contract(QByteArray(kOptionJson).replace("\"ppind\":false", "\"ppind\":true"), &ok);
    CHECK(penny.penny);

    const auto small = alpaca::parse_option_contract(QByteArray(kOptionJson).replace("\"size\":\"100\"", "\"size\":\"10\""), &ok);
    CHECK_FALSE(small.standard());

    const auto adjusted = alpaca::parse_option_contract(QByteArray(kOptionJson).replace("\"root_symbol\":\"AAPL\"", "\"root_symbol\":\"AAPL1\""), &ok);
    CHECK(adjusted.adjusted());
    CHECK_FALSE(adjusted.standard());

    alpaca::parse_option_contract("{}", &ok);
    CHECK_FALSE(ok);
}

TEST_CASE("a stock resolves to its Alpaca asset with the stock tick rule, and is stored for a day", "[alpaca][trading][contracts]") {
    RouterRig rig([](const market::HttpRequest& r) { return answer_contracts(r, kAssetJson, kOptionJson); });
    const auto c = resolve_now(*rig.router, stock_instrument("AAPL"));
    CHECK(c.tradable);
    CHECK(c.message.isEmpty());
    CHECK(c.ref == "b0b6dd9d-8b9b-48a9-ba46-b9d54906e420");
    CHECK(c.multiplier == 1);
    CHECK(c.ladder.increment_at(0.5) == Catch::Approx(0.0001));
    CHECK(c.ladder.increment_at(10) == Catch::Approx(0.01));
    CHECK(rig.stores.user->broker_contract("alpaca", "AAPL").has_value());

    // The second lookup is served from the store: one request to Alpaca.
    const auto again = resolve_now(*rig.router, stock_instrument("AAPL"));
    CHECK(again.tradable);
    CHECK(rig.shared->count_path("/v2/assets/AAPL") == 1);
}

TEST_CASE("a standard option resolves by its OCC symbol with the ladder for its penny flag", "[alpaca][trading][contracts]") {
    RouterRig rig([](const market::HttpRequest& r) { return answer_contracts(r, kAssetJson, kOptionJson); });
    const auto c = resolve_now(*rig.router, option_instrument(kOCC));
    CHECK(c.tradable);
    CHECK(c.standard);
    CHECK(c.multiplier == 100);
    CHECK(c.ref == "a1b2c3d4-0000-4000-8000-000000000001");
    CHECK(c.ladder.increment_at(2) == Catch::Approx(0.05));
    CHECK(c.ladder.increment_at(3.5) == Catch::Approx(0.10));
    CHECK(rig.shared->count_path(QString("/v2/options/contracts/") + kOCC) == 1);

    RouterRig penny([](const market::HttpRequest& r) {
        return answer_contracts(r, kAssetJson, QByteArray(kOptionJson).replace("\"ppind\":false", "\"ppind\":true"));
    });
    const auto p = resolve_now(*penny.router, option_instrument(kOCC));
    CHECK(p.ladder.increment_at(2.5) == Catch::Approx(0.01));
    CHECK(p.ladder.increment_at(3.5) == Catch::Approx(0.05));
}

TEST_CASE("the ticket is refused, with the reason, for a contract Alpaca won't trade", "[alpaca][trading][contracts]") {
    SECTION("an inactive option") {
        RouterRig rig([](const market::HttpRequest& r) {
            return answer_contracts(r, kAssetJson, QByteArray(kOptionJson).replace("\"status\":\"active\"", "\"status\":\"inactive\""));
        });
        const auto c = resolve_now(*rig.router, option_instrument(kOCC));
        CHECK_FALSE(c.tradable);
        CHECK(c.message.contains("inactive"));
    }
    SECTION("an expired option") {
        RouterRig rig([](const market::HttpRequest& r) {
            return answer_contracts(r, kAssetJson, QByteArray(kOptionJson).replace("2099-12-18", "2020-01-17"));
        });
        Instrument in = option_instrument(kOCC);
        in.expiry = QDate(2020, 1, 17);
        const auto c = resolve_now(*rig.router, in);
        CHECK_FALSE(c.tradable);
        CHECK(c.message.contains("expired on 2020-01-17"));
    }
    SECTION("a non-standard option is declined") {
        RouterRig rig([](const market::HttpRequest& r) {
            return answer_contracts(r, kAssetJson, QByteArray(kOptionJson).replace("\"size\":\"100\"", "\"size\":\"10\""));
        });
        const auto c = resolve_now(*rig.router, option_instrument(kOCC));
        CHECK_FALSE(c.tradable);
        CHECK_FALSE(c.standard);
        CHECK(c.message.contains("not a standard contract"));
    }
    SECTION("a stock Alpaca won't trade") {
        RouterRig rig([](const market::HttpRequest& r) {
            return answer_contracts(r, QByteArray(kAssetJson).replace("\"tradable\":true", "\"tradable\":false"), kOptionJson);
        });
        const auto c = resolve_now(*rig.router, stock_instrument("AAPL"));
        CHECK_FALSE(c.tradable);
        CHECK(c.message == "Alpaca does not allow trading AAPL.");
    }
    SECTION("an inactive stock") {
        RouterRig rig([](const market::HttpRequest& r) {
            return answer_contracts(r, QByteArray(kAssetJson).replace("\"status\":\"active\"", "\"status\":\"inactive\""), kOptionJson);
        });
        const auto c = resolve_now(*rig.router, stock_instrument("AAPL"));
        CHECK_FALSE(c.tradable);
        CHECK(c.message.contains("inactive"));
    }
    SECTION("a crypto asset is not a stock") {
        RouterRig rig([](const market::HttpRequest& r) {
            return answer_contracts(r, QByteArray(kAssetJson).replace("us_equity", "crypto"), kOptionJson);
        });
        const auto c = resolve_now(*rig.router, stock_instrument("AAPL"));
        CHECK_FALSE(c.tradable);
        CHECK(c.message.contains("not a US stock or ETF"));
    }
}

TEST_CASE("a symbol Alpaca doesn't know is refused and not stored; a failed lookup likewise", "[alpaca][trading][contracts]") {
    SECTION("the mixed case: an option from another broker's chain, not found at Alpaca") {
        RouterRig rig([](const market::HttpRequest&) { return http(404, R"({"code":40410000,"message":"not found"})"); });
        const auto c = resolve_now(*rig.router, option_instrument("AAPL250101C00001000"));
        CHECK_FALSE(c.tradable);
        CHECK(c.message.contains("no contract or asset with the symbol AAPL250101C00001000"));
        CHECK_FALSE(rig.stores.user->broker_contract("alpaca", "AAPL250101C00001000").has_value());
    }
    SECTION("a failed request refuses the order and caches nothing") {
        RouterRig rig([](const market::HttpRequest&) { return http(401, R"({"message":"unauthorized"})"); });
        const auto c = resolve_now(*rig.router, stock_instrument("AAPL"));
        CHECK_FALSE(c.tradable);
        CHECK(c.message.contains("Could not check AAPL with Alpaca"));
        CHECK_FALSE(rig.stores.user->broker_contract("alpaca", "AAPL").has_value());
    }
}

TEST_CASE("concurrent lookups of one symbol share one request", "[alpaca][trading][contracts]") {
    RouterRig rig([](const market::HttpRequest& r) { return answer_contracts(r, kAssetJson, kOptionJson); }, false);
    int answered = 0;
    for (int i = 0; i < 3; ++i) rig.router->resolve(stock_instrument("AAPL"), [&](market::BrokerContract c) { answered += c.tradable ? 1 : 0; });
    CHECK(wait_until([&] { return answered == 3; }));
    CHECK(rig.shared->count_path("/v2/assets/AAPL") == 1);
}

TEST_CASE("a chain's cached contract is complete: its ticket resolves from the cache, standard and with its ladder", "[alpaca][trading][contracts]") {
    // The list endpoint answers the chain; any single-contract lookup is counted (there should be none).
    RouterRig rig([](const market::HttpRequest& r) {
        if (r.url.path() == "/v2/options/contracts")
            return http(200, QByteArray(R"({"option_contracts":[)") +
                                 QByteArray(kOptionJson).replace("\"ppind\":false", "\"ppind\":true") + R"(],"next_page_token":null})");
        return answer_contracts(r, kAssetJson, kOptionJson);
    });
    market::MarketCalendar cal(*rig.stores.market, SWA_TEST_TZDATA);
    alpaca::AlpacaOptionChainProvider chain(*rig.rest, cal, rig.stores.user.get());
    Instrument aapl = stock_instrument("AAPL");
    std::optional<market::ChainContracts> got;
    chain.contracts(aapl, QDate(2099, 12, 18), "AAPL", 1, [&](market::ChainContracts c) { got = c; });
    REQUIRE(wait_until([&] { return got.has_value(); }, 3000));
    REQUIRE(got->contracts.size() == 1);
    REQUIRE(wait_until([&] { return rig.stores.user->broker_contract("alpaca", kOCC).has_value(); }, 3000));

    const auto row = rig.stores.user->broker_contract("alpaca", kOCC);
    CHECK(row->detail.value("size").toDouble() == 100);
    CHECK(row->detail.value("status").toString() == "active");
    CHECK(row->detail.value("penny").toBool());

    const auto c = resolve_now(*rig.router, option_instrument(kOCC));
    CHECK(c.tradable);
    CHECK(c.standard);
    CHECK(c.message.isEmpty());
    CHECK(c.ladder.increment_at(2.5) == Catch::Approx(0.01));  // the penny flag came through the cache
    CHECK(rig.shared->count_path(QString("/v2/options/contracts/") + kOCC) == 0);
}

TEST_CASE("an option row cached without its size is looked up again, not refused as non-standard", "[alpaca][trading][contracts]") {
    RouterRig rig([](const market::HttpRequest& r) { return answer_contracts(r, kAssetJson, kOptionJson); });
    // The shape the chain cached before it stored the full detail: no size, status or penny flag.
    rig.stores.user->put_broker_contracts({{"alpaca", kOCC, "a1b2c3d4-0000-4000-8000-000000000001", true,
                                            QJsonObject{{"root", "AAPL"}, {"underlying", "AAPL"}, {"standard", true}}, 0}});
    REQUIRE(wait_until([&] { return rig.stores.user->broker_contract("alpaca", kOCC).has_value(); }, 3000));

    const auto c = resolve_now(*rig.router, option_instrument(kOCC));
    CHECK(c.tradable);
    CHECK(c.standard);
    CHECK(c.message.isEmpty());
    CHECK(rig.shared->count_path(QString("/v2/options/contracts/") + kOCC) == 1);
    // The answer replaced the partial row: the next lookup is served from the cache.
    REQUIRE(wait_until([&] { return rig.stores.user->broker_contract("alpaca", kOCC)->detail.contains("size"); }, 3000));
    CHECK(resolve_now(*rig.router, option_instrument(kOCC)).tradable);
    CHECK(rig.shared->count_path(QString("/v2/options/contracts/") + kOCC) == 1);
}

TEST_CASE("a market order on a live account needs the SIP feed; paper accepts any feed", "[alpaca][trading][quotes]") {
    CHECK(alp_trading::market_order_feed_ok("sip", false));
    CHECK(alp_trading::market_order_feed_ok("SIP", false));
    CHECK_FALSE(alp_trading::market_order_feed_ok("iex", false));
    CHECK_FALSE(alp_trading::market_order_feed_ok("delayed_sip", false));
    CHECK(alp_trading::market_order_feed_ok("iex", true));
    CHECK(alp_trading::market_order_feed_ok("delayed_sip", true));
}

// ================================================================ A3: orders, on a fake order book (plan A3, item 9)
namespace {

constexpr const char* kOrderTs = "2026-12-14T14:30:00Z";

// A fake Alpaca order book: answers the order writes and reads over HTTP, and pushes trade_updates frames over its own
// WebSocket server, which the router's stream connects to. The test switches one write to a refusal, or to a lost reply
// (the order is created, the answer is a 500).
struct FakeOrderBook {
    enum class Trick { None, Refuse, LoseReply };

    FakeOrderBook() : server("fake-order-book", QWebSocketServer::NonSecureMode) {
        REQUIRE(server.listen(QHostAddress::LocalHost, 0));
        QObject::connect(&server, &QWebSocketServer::newConnection, &server, [this] {
            socket = server.nextPendingConnection();
            QObject::connect(socket, &QWebSocket::textMessageReceived, &server, [this](const QString& text) {
                const QJsonObject m = QJsonDocument::fromJson(text.toUtf8()).object();
                const QString action = m.value("action").toString();
                if (action == "auth") socket->sendTextMessage(R"({"stream":"authorization","data":{"status":"authorized","action":"authenticate"}})");
                if (action == "listen") socket->sendTextMessage(R"({"stream":"listening","data":{"streams":["trade_updates"]}})");
            });
        });
    }
    quint16 port() const { return server.serverPort(); }

    // Writes and reads from the router (through its lane and its REST scheduler).
    market::HttpResponse answer(const market::HttpRequest& r) {
        const QString path = r.url.path();
        const QString method = QString::fromLatin1(r.method);
        const QUrlQuery q(r.url);
        if (method == "POST" && path == "/v2/orders") return post(QJsonDocument::fromJson(r.body).object());
        if (method == "PATCH" && path.startsWith("/v2/orders/")) return patch(path.mid(11), QJsonDocument::fromJson(r.body).object());
        if (method == "DELETE" && path.startsWith("/v2/orders/")) return cancel(path.mid(11));
        if (method != "GET") return http(404, "{}");
        if (path == "/v2/account") return http(200, kAccountJson);
        if (path == "/v2/positions") return http(200, positions_body);
        if (path == "/v2/assets/AAPL") return http(200, kAssetJson);
        if (path == QString("/v2/options/contracts/") + kOCC) return http(200, kOptionJson);
        if (path.startsWith("/v2/orders/") && path != "/v2/orders:by_client_order_id") {
            ++id_reads;
            const auto it = orders.find(path.mid(11));
            return it == orders.end() ? http(404, R"({"code":40410000,"message":"order not found"})") : http(200, json(it->second));
        }
        if (path == "/v2/orders:by_client_order_id") {
            if (lookup_status) return http(lookup_status, "{}");
            for (const auto& [id, o] : orders)
                if (o.value("client_order_id").toString() == q.queryItemValue("client_order_id")) return http(200, json(o));
            return http(404, R"({"code":40410000,"message":"order not found"})");
        }
        if (path == "/v2/orders") {
            const bool open = q.queryItemValue("status") == "open";
            // As Alpaca reads closed orders: by submit time, after `after` (an order with no submitted_at always shows).
            const QDateTime after = QDateTime::fromString(q.queryItemValue("after", QUrl::FullyDecoded), Qt::ISODate);
            QJsonArray out;
            for (const auto& [id, o] : orders) {
                const QString s = o.value("status").toString();
                const bool is_open = s == "new" || s == "partially_filled" || s == "accepted" || s == "pending_cancel" || s == "held";
                if (is_open != open) continue;
                const QDateTime submitted = QDateTime::fromString(o.value("submitted_at").toString(), Qt::ISODate);
                if (!open && after.isValid() && submitted.isValid() && submitted < after) continue;
                out.append(o);
            }
            return http(200, QJsonDocument(out).toJson(QJsonDocument::Compact));
        }
        if (path == "/v2/account/activities/FILL") {
            // Oldest first, a page at a time, the next page after the id given as its token (direction=asc).
            ++fill_reads;
            const int size = q.hasQueryItem("page_size") ? q.queryItemValue("page_size").toInt() : 100;
            const QString token = q.queryItemValue("page_token");
            QJsonArray out;
            bool started = token.isEmpty();
            for (const auto& v : activities) {
                if (!started) {
                    started = v.toObject().value("id").toString() == token;
                    continue;
                }
                if (out.size() >= size) break;
                out.append(v);
            }
            return http(200, QJsonDocument(out).toJson(QJsonDocument::Compact));
        }
        return http(404, "{}");
    }

    // Trade updates: pushed to the router's stream.
    void push(const QJsonObject& frame) {
        last = frame;
        if (socket) socket->sendTextMessage(QString::fromUtf8(QJsonDocument(frame).toJson(QJsonDocument::Compact)));
    }
    void event(const QString& name, const QJsonObject& order, const QString& exec_id = {}, double qty = 0, double price = 0) {
        push(QJsonObject{{"stream", "trade_updates"},
                         {"data", QJsonObject{{"event", name},
                                              {"execution_id", exec_id},
                                              {"order", order},
                                              {"qty", QString::number(qty)},
                                              {"price", QString::number(price)},
                                              {"position_qty", "0"},
                                              {"timestamp", kOrderTs}}}});
    }
    void resend_last() {
        if (socket) socket->sendTextMessage(QString::fromUtf8(QJsonDocument(last).toJson(QJsonDocument::Compact)));
    }

    // The conformance target's fill: a partial or a full fill of an acknowledged order, reported as trade updates.
    void fill(const QString& broker_order_id, double qty, double price) {
        auto it = orders.find(broker_order_id);
        if (it == orders.end()) return;
        QJsonObject& o = it->second;
        const double filled = o.value("filled_qty").toString().toDouble() + qty;
        const double total = o.value("qty").toString().toDouble();
        o["filled_qty"] = QString::number(filled);
        o["filled_avg_price"] = QString::number(price);
        o["status"] = filled >= total ? "filled" : "partially_filled";
        const QString exec = QStringLiteral("exec-%1").arg(++execs);
        // As Alpaca keeps it: the activity has its own id (not the stream's execution id) and the order's cumulative quantity.
        activities.append(QJsonObject{{"id", "act-" + exec}, {"activity_type", "FILL"}, {"order_id", broker_order_id},
                                      {"symbol", "AAPL"}, {"side", o.value("side")}, {"qty", QString::number(qty)},
                                      {"cum_qty", QString::number(filled)}, {"price", QString::number(price)},
                                      {"transaction_time", kOrderTs}});
        event(filled >= total ? "fill" : "partial_fill", o, exec, qty, price);
        // A bracket, as Alpaca documents it: the legs become active once the entry is completely filled; once one exit
        // fills, the other is canceled.
        const QString group = o.value("group_id").toString();
        if (group.isEmpty() || filled < total) return;
        const bool entry = o.value("group_role").toString() == "entry";
        for (auto& [lid, leg] : orders) {
            if (lid == broker_order_id || leg.value("group_id").toString() != group) continue;
            const QString st = leg.value("status").toString();
            if (entry && st == "held") {
                leg["status"] = "new";
                event("new", leg);
            } else if (!entry && (st == "new" || st == "held" || st == "partially_filled")) {
                leg["status"] = "canceled";
                event("canceled", leg);
            }
        }
    }

    // Adds an order the app didn't place (entered in Alpaca's own app), as the book holds it.
    void add_outside(const QString& id, const QString& status) {
        orders[id] = record(id, {}, status, 1, 0, 0, 150.0, "buy", "limit");
    }

    static QJsonObject record(const QString& id, const QString& cid, const QString& status, double qty, double filled, double avg,
                              double limit, const QString& side, const QString& type, const QString& symbol = "AAPL") {
        QJsonObject o{{"id", id},
                      {"client_order_id", cid},
                      {"symbol", symbol},
                      {"asset_class", symbol.size() > 15 ? "us_option" : "us_equity"},
                      {"side", side},
                      {"type", type},
                      {"order_type", type},
                      {"time_in_force", "day"},
                      {"qty", QString::number(qty)},
                      {"filled_qty", QString::number(filled)},
                      {"status", status},
                      {"updated_at", kOrderTs}};
        o.insert("filled_avg_price", avg > 0 ? QJsonValue(QString::number(avg)) : QJsonValue(QJsonValue::Null));
        o.insert("limit_price", limit > 0 ? QJsonValue(QString::number(limit)) : QJsonValue(QJsonValue::Null));
        o.insert("stop_price", QJsonValue(QJsonValue::Null));
        return o;
    }

    Trick next_write{Trick::None};
    QByteArray refusal{R"({"code":42210000,"message":"insufficient buying power"})"};
    QJsonObject last;
    QJsonArray activities;
    std::map<QString, QJsonObject> orders;  // by broker id, in id order
    int seq{0}, execs{0}, posts{0}, patches{0}, deletes{0}, fill_reads{0}, id_reads{0}, groups{0};
    bool bracket_legs_in_reply{true};  // false: the reply has no legs (they are only in the stream and the reads)
    bool bracket_leg_events_first{false};  // the stream sends the legs before the entry
    bool bracket_entry_event{true};        // false: the stream never sends the entry's "new"
    int lookup_status{0};  // nonzero: every lookup by client order id answers with it
    QByteArray positions_body{"[]"};  // what /v2/positions answers
    QWebSocketServer server;
    QWebSocket* socket{nullptr};

private:
    static QByteArray json(const QJsonObject& o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
    Trick take_trick() {
        const Trick t = next_write;
        next_write = Trick::None;
        return t;
    }
    market::HttpResponse post(const QJsonObject& b) {
        if (take_trick() == Trick::Refuse) return http(422, refusal);
        const QString id = QStringLiteral("ord-%1").arg(++seq);
        ++posts;
        QJsonObject o = record(id, b.value("client_order_id").toString(), "new", b.value("qty").toString().toDouble(), 0, 0,
                               b.value("limit_price").toString().toDouble(), b.value("side").toString(), b.value("type").toString(),
                               b.value("symbol").toString("AAPL"));
        if (b.contains("position_intent")) o["position_intent"] = b.value("position_intent");
        if (b.value("order_class").toString() == "bracket") return post_bracket(id, o, b);
        orders[id] = o;
        event("new", o);
        if (lost_reply_) {
            lost_reply_ = false;
            return http(500, "{}");
        }
        return http(200, json(o));
    }
    market::HttpResponse post_bracket(const QString& id, QJsonObject o, const QJsonObject& b) {
        const QString group = QStringLiteral("grp-%1").arg(++groups);
        o["order_class"] = "bracket";
        o["group_id"] = group;
        o["group_role"] = "entry";
        const QString exit_side = o.value("side").toString() == "buy" ? "sell" : "buy";
        const double qty = o.value("qty").toString().toDouble();
        auto leg = [&](const QString& role, const QString& type, double limit, double stop) {
            const QString lid = QStringLiteral("ord-%1").arg(++seq);
            // Alpaca names a leg itself: its client id is not the app's.
            QJsonObject l = record(lid, QUuid::createUuid().toString(QUuid::WithoutBraces), "held", qty, 0, 0, limit, exit_side, type,
                                   o.value("symbol").toString());
            if (stop > 0) l["stop_price"] = QString::number(stop);
            l["order_class"] = "bracket";
            l["group_id"] = group;
            l["group_role"] = role;
            l["legs"] = QJsonValue(QJsonValue::Null);
            orders[lid] = l;
            return l;
        };
        const QJsonObject tp = b.value("take_profit").toObject(), sl = b.value("stop_loss").toObject();
        const QJsonObject tpl = leg("take_profit", "limit", tp.value("limit_price").toString().toDouble(), 0);
        const QJsonObject sll = leg("stop_loss", sl.contains("limit_price") ? "stop_limit" : "stop", sl.value("limit_price").toString().toDouble(),
                                    sl.value("stop_price").toString().toDouble());
        orders[id] = o;
        last_bracket = {id, tpl.value("id").toString(), sll.value("id").toString()};
        if (bracket_leg_events_first) {
            event("new", tpl);
            event("new", sll);
        }
        if (bracket_entry_event) event("new", o);
        QJsonObject reply = o;
        if (bracket_legs_in_reply) reply["legs"] = QJsonArray{tpl, sll};
        if (lost_reply_) {
            lost_reply_ = false;
            return http(500, "{}");
        }
        return http(200, json(reply));
    }

public:
    QStringList last_bracket;  // entry, take profit, stop loss ids

private:
    market::HttpResponse patch(const QString& old_id, const QJsonObject& b) {
        if (orders.count(old_id) == 0) return http(404, R"({"code":40410000,"message":"order not found"})");
        const Trick t = take_trick();
        if (t == Trick::Refuse) return http(422, refusal);
        if (t == Trick::LoseReply) return http(500, "{}");  // the change is not made at Alpaca and the answer is lost
        const QString id = QStringLiteral("ord-%1").arg(++seq);
        ++patches;
        QJsonObject old = orders[old_id];
        QJsonObject n = record(id, b.value("client_order_id").toString(), "new", b.value("qty").toString().toDouble(), 0, 0,
                               b.value("limit_price").toString().toDouble(), old.value("side").toString(), old.value("type").toString(),
                               old.value("symbol").toString());
        if (old.contains("position_intent")) n["position_intent"] = old.value("position_intent");  // a replacement keeps it
        QJsonObject n2 = n;
        n2["replaces"] = old_id;
        old["status"] = "replaced";
        old["replaced_by"] = id;
        orders[old_id] = old;
        orders[id] = n2;
        event("replaced", old);
        event("new", n2);
        return http(200, json(n2));
    }
    market::HttpResponse cancel(const QString& id) {
        auto it = orders.find(id);
        if (it == orders.end()) return http(404, R"({"code":40410000,"message":"order not found"})");
        const QString s = it->second.value("status").toString();
        if (s == "filled" || s == "canceled") return http(422, R"({"code":42210000,"message":"order is already in a terminal state"})");
        if (take_trick() == Trick::Refuse) return http(422, refusal);
        ++deletes;
        it->second.insert("status", "canceled");
        event("canceled", it->second);
        // "If any one of the orders is canceled, any remaining open order in the group is canceled."
        if (const QString group = it->second.value("group_id").toString(); !group.isEmpty())
            for (auto& [lid, leg] : orders) {
                const QString st = leg.value("status").toString();
                if (lid == id || leg.value("group_id").toString() != group) continue;
                if (st == "new" || st == "held" || st == "accepted" || st == "partially_filled") {
                    leg["status"] = "canceled";
                    event("canceled", leg);
                }
            }
        return http(204, {});
    }

public:
    // Set by the lost-reply trick: the next accepted POST is created and then answered with a 500.
    bool lost_reply_{false};
};

// A router over the fake book, with the account read and the stream connected: trading is open and the generation current.
struct OrderRig {
    FakeOrderBook book;
    std::shared_ptr<FakeHttp::Shared> rest_shared, lane_shared;
    std::unique_ptr<alpaca::AlpacaRest> rest;
    hub::DataHub hub;
    std::unique_ptr<alp_trading::AlpacaAccount> account;
    std::unique_ptr<alp_trading::AlpacaOrderRouter> router;

    // `plan` decides the feed: algo_trader_plus reads SIP, basic reads IEX.
    explicit OrderRig(const QString& plan = "algo_trader_plus") {
        auto handler = [this](const market::HttpRequest& r) { return book.answer(r); };
        auto rt = std::make_unique<FakeHttp>();
        rest_shared = rt->shared;
        rest_shared->handler = handler;
        alpaca::Config cfg = paper_config();
        cfg.plan = plan;
        cfg.trading_host_override = QString("http://127.0.0.1:%1").arg(book.port());
        rest = std::make_unique<alpaca::AlpacaRest>(cfg, std::move(rt));
        auto lt = std::make_unique<FakeHttp>();
        lane_shared = lt->shared;
        lane_shared->handler = handler;
        account = std::make_unique<alp_trading::AlpacaAccount>(*rest, hub);
        router = std::make_unique<alp_trading::AlpacaOrderRouter>(*account, *rest, hub, nullptr, std::move(lt));
    }
    void open() {
        router->start_stream();
        account->reload();
        // The read back after the stream connects holds writes until it ends: a send before then is refused.
        REQUIRE(wait_until([&] { return router->listening() && !router->reconciling() && account->info().has_value(); }, 4000));
    }
};

market::OrderOp place_op(OrderRig& rig, double qty, double price, const QString& ref = {}) {
    market::OrderOp op;
    op.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    op.kind = market::OrderOp::Place;
    op.request.broker = alpaca::kId;
    op.request.account = "PA1234567";
    op.request.instrument.code = "AAPL";
    op.request.instrument.kind = InstrumentKind::Stock;
    op.request.instrument.exchange = "NASDAQ";
    op.request.side = market::Side::Buy;
    op.request.quantity = qty;
    op.request.type = market::OrderType::Limit;
    op.request.limit_price = price;
    op.request.tif = market::Tif::Day;
    op.request.order_ref = ref.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : ref;
    op.account = "PA1234567";
    op.connection_generation = rig.router->connection_generation();
    return op;
}

market::DispatchResult dispatch_now(OrderRig& rig, const market::OrderOp& op) {
    std::optional<market::DispatchResult> r;
    rig.router->dispatch(op, [&](market::DispatchResult d) { r = d; });
    REQUIRE(wait_until([&] { return r.has_value(); }, 4000));
    return *r;
}

}  // namespace

TEST_CASE("a place is posted with its fields and client order id, and acknowledged under the app's ref", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    const auto r = dispatch_now(rig, op);
    CHECK(r.sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    CHECK(rec.broker_id_of(op.request.order_ref) == "ord-1");
    CHECK(rig.book.posts == 1);
    const auto posted = rig.lane_shared->all().last();
    CHECK(posted.method == "POST");
    CHECK(posted.url.path() == "/v2/orders");
    const auto body = QJsonDocument::fromJson(posted.body).object();
    CHECK(body.value("symbol").toString() == "AAPL");
    CHECK(body.value("qty").toString() == "2");
    CHECK(body.value("side").toString() == "buy");
    CHECK(body.value("type").toString() == "limit");
    CHECK(body.value("time_in_force").toString() == "day");
    CHECK(body.value("limit_price").toString() == "150.2500");
    CHECK(body.value("client_order_id").toString() == "swa-" + op.request.order_ref);
}

TEST_CASE("an unclear answer to a place is looked up by client order id, never resent", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    rig.book.lost_reply_ = true;  // the order is created at Alpaca; the answer is a 500
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    CHECK(rig.book.posts == 1);                                                              // one POST, never resent
    CHECK(rig.rest_shared->count_path("/v2/orders:by_client_order_id") == 1);               // looked up instead
    CHECK(rec.broker_id_of(op.request.order_ref) == "ord-1");
}

TEST_CASE("a refusal from Alpaca rejects the order at once, with its reason, and nothing is resent", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    rig.book.next_write = FakeOrderBook::Trick::Refuse;
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Rejected; }));
    bool reason = false;
    for (const auto& u : rec.updates)
        if (u.handle.order_ref == op.request.order_ref && u.state == market::OrderState::Rejected) reason = u.message.contains("insufficient buying power");
    CHECK(reason);
    CHECK(rig.lane_shared->count() == 1);  // the one POST
    CHECK(rig.rest_shared->count_path("/v2/orders:by_client_order_id") == 0);
}

TEST_CASE("a cancel is a DELETE, and the order ends Cancelled from Alpaca's canceled event", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    auto cancel = op;
    cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    cancel.kind = market::OrderOp::Cancel;
    cancel.broker_order_id = "ord-1";
    CHECK(dispatch_now(rig, cancel).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Cancelled; }));
    CHECK(rig.book.deletes == 1);
    const auto sent = rig.lane_shared->all().last();
    CHECK(sent.method == "DELETE");
    CHECK(sent.url.path() == "/v2/orders/ord-1");
}

TEST_CASE("an amend is a replace: the old order is Replaced and the new one carries the change", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    auto amend = op;
    amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id = "ord-1";
    amend.replaces_ref = op.request.order_ref;
    amend.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    amend.request.quantity = 3;
    amend.request.limit_price = 151.0;
    CHECK(dispatch_now(rig, amend).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Replaced; }));
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(amend.request.order_ref) == market::OrderState::Working; }));
    CHECK(rec.broker_id_of(amend.request.order_ref) == "ord-2");
    CHECK(rig.book.patches == 1);
    const auto sent = rig.lane_shared->all().last();
    CHECK(sent.method == "PATCH");
    CHECK(sent.url.path() == "/v2/orders/ord-1");
    const auto body = QJsonDocument::fromJson(sent.body).object();
    CHECK(body.value("qty").toString() == "3");
    CHECK(body.value("limit_price").toString() == "151.0000");
    CHECK(body.value("client_order_id").toString() == "swa-" + amend.request.order_ref);
}

TEST_CASE("a refused amend leaves the order as it was, with the reason, as a change refused", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    rig.book.next_write = FakeOrderBook::Trick::Refuse;
    rig.book.refusal = R"({"code":42210000,"message":"order_replace_rejected: already filled"})";
    auto amend = op;
    amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id = "ord-1";
    amend.replaces_ref = op.request.order_ref;
    amend.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    CHECK(dispatch_now(rig, amend).sent);
    REQUIRE(swa_test::conformance::wait([&] {
        for (const auto& u : rec.updates)
            if (u.change_refused) return true;
        return false;
    }));
    bool refused_here = false;
    for (const auto& u : rec.updates)
        if (u.change_refused) {
            refused_here = u.warning_only && u.handle.order_ref == op.request.order_ref && u.message.contains("already filled");
        }
    CHECK(refused_here);
    CHECK(rec.state(op.request.order_ref) == market::OrderState::Working);  // the order stands
}

TEST_CASE("a fill arrives as an execution once, even when the frame is sent twice", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    rig.book.fill("ord-1", 1, 150.25);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::PartiallyFilled; }));
    rig.book.resend_last();  // a duplicate of the partial fill
    spin(50);
    int exec1 = 0;
    for (const auto& x : rec.execs) exec1 += x.exec_id == "exec-1" ? 1 : 0;
    CHECK(exec1 == 1);
    rig.book.fill("ord-1", 1, 150.50);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Filled; }));
    CHECK(rec.execs.size() == 2);
}

TEST_CASE("a stream order the app didn't place is an outside order, read-only", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    rig.book.event("new", FakeOrderBook::record("ext-7", {}, "new", 5, 0, 0, 149.0, "sell", "limit"));
    REQUIRE(swa_test::conformance::wait([&] { return !rec.updates.empty(); }));
    const auto& u = rec.updates.back();
    CHECK_FALSE(u.app_owned);
    REQUIRE(u.details.has_value());
    CHECK(u.details->symbol == "AAPL");
    CHECK(u.details->side == market::Side::Sell);
    CHECK(u.details->quantity == 5);
}

TEST_CASE("a live market order is refused at the write on an IEX plan; paper takes it", "[alpaca][trading][orders][quotes]") {
    OrderRig rig("basic");
    rig.open();
    REQUIRE(rig.router->listening());
    REQUIRE(rig.rest->config().effective_feed() == "iex");
    auto live = place_op(rig, 2, 0);
    live.request.type = market::OrderType::Market;
    live.request.limit_price = kNaN;
    live.paper = market::PaperFlag::Live;
    const auto refused = dispatch_now(rig, live);
    CHECK_FALSE(refused.sent);
    CHECK(refused.message.contains("SIP feed"));
    CHECK(rig.lane_shared->count() == 0);
    auto paper = live;
    paper.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    paper.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    paper.paper = market::PaperFlag::Paper;
    CHECK(dispatch_now(rig, paper).sent);
    CHECK(rig.lane_shared->count() == 1);
}

TEST_CASE("a live stop needs the SIP feed at the write; a live stop-limit and a paper stop don't", "[alpaca][trading][orders][quotes][stop]") {
    OrderRig rig("basic");
    rig.open();
    REQUIRE(rig.router->listening());
    REQUIRE(rig.rest->config().effective_feed() == "iex");
    auto live = place_op(rig, 2, 0);
    live.request.type = market::OrderType::Stop;
    live.request.limit_price = kNaN;
    live.request.stop_price = 160.00;
    live.paper = market::PaperFlag::Live;
    const auto refused = dispatch_now(rig, live);
    CHECK_FALSE(refused.sent);
    CHECK(refused.message.contains("live stop order needs the SIP feed"));
    CHECK(rig.lane_shared->count() == 0);
    // A stop-limit becomes a limit order when touched: no feed rule.
    auto sl = live;
    sl.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    sl.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    sl.request.type = market::OrderType::StopLimit;
    sl.request.limit_price = 160.50;
    CHECK(dispatch_now(rig, sl).sent);
    auto paper = live;
    paper.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    paper.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    paper.paper = market::PaperFlag::Paper;
    CHECK(dispatch_now(rig, paper).sent);
    CHECK(rig.lane_shared->count() == 2);
}

TEST_CASE("an amend of a live stop needs the SIP feed too: Alpaca replaces it with a new order", "[alpaca][trading][orders][quotes][stop]") {
    OrderRig rig("basic");
    rig.open();
    REQUIRE(rig.router->listening());
    auto op = place_op(rig, 2, 0);
    op.kind = market::OrderOp::Amend;
    op.broker_order_id = "alpaca-order-1";
    op.replaces_ref = op.request.order_ref;
    op.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    op.request.type = market::OrderType::Stop;
    op.request.limit_price = kNaN;
    op.request.stop_price = 159.00;
    op.paper = market::PaperFlag::Live;
    const auto r = dispatch_now(rig, op);
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("live stop order needs the SIP feed"));
    CHECK(rig.lane_shared->count() == 0);
}

TEST_CASE("an op prepared before a reconnect is refused and nothing is sent", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    const quint64 current = rig.router->connection_generation();
    auto op = place_op(rig, 2, 150.25);
    op.connection_generation = current - 1;  // from the connection before
    const auto r = dispatch_now(rig, op);
    CHECK_FALSE(r.sent);
    CHECK(rig.book.posts == 0);
    CHECK(rig.lane_shared->count() == 0);
}

TEST_CASE("reconcile reads open and closed orders and the fills, publishing each once", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    rig.book.add_outside("ext-9", "new");
    // A fill Alpaca has but the stream didn't deliver (it was down): only the activity has it.
    rig.book.activities.append(QJsonObject{{"id", "act-42"}, {"activity_type", "FILL"}, {"order_id", "ord-1"}, {"symbol", "AAPL"},
                                           {"side", "buy"}, {"qty", "1"}, {"price", "150.25"}, {"transaction_time", kOrderTs}});
    std::optional<market::ReconcileResult> r1;
    rig.router->reconcile([&](market::ReconcileResult r) { r1 = r; });
    REQUIRE(swa_test::conformance::wait([&] { return r1.has_value(); }));
    CHECK(r1->ok);
    CHECK(r1->sources.size() == 3);
    CHECK(swa_test::conformance::wait([&] { return rec.exec_for({}, "ord-1") != nullptr; }));
    CHECK(rec.exec_for({}, "ord-1")->exec_id == "act-42");
    bool outside = false;
    for (const auto& u : rec.updates) outside = outside || (u.handle.broker_order_id == "ext-9" && !u.app_owned);
    CHECK(outside);

    std::optional<market::ReconcileResult> r2;
    rig.router->reconcile([&](market::ReconcileResult r) { r2 = r; });
    REQUIRE(swa_test::conformance::wait([&] { return r2.has_value(); }));
    int act = 0;
    for (const auto& x : rec.execs) act += x.exec_id == "act-42" ? 1 : 0;
    CHECK(act == 1);  // not published again
}

TEST_CASE("reconcile publishes the fills after the order records, under the app's order ref", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    REQUIRE(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    const QString id = rec.broker_id_of(op.request.order_ref);  // Alpaca's id for the order, from its record
    REQUIRE_FALSE(id.isEmpty());
    rig.book.activities.append(QJsonObject{{"id", "act-7"}, {"activity_type", "FILL"}, {"order_id", id}, {"symbol", "AAPL"},
                                           {"side", "buy"}, {"qty", "1"}, {"price", "150.25"}, {"transaction_time", kOrderTs}});
    // The order reads answer after the fills read: the fills must still wait for them (DEF-07).
    auto orders_late = [](const market::HttpRequest& r) { return r.url.path() == "/v2/orders" ? 60 : 0; };
    rig.rest_shared->delay = orders_late;
    rig.lane_shared->delay = orders_late;
    // Whether the order's record had been published when its fill was.
    QObject ctx;
    bool record_seen = false;
    std::optional<bool> record_before_fill;
    auto s1 = rig.hub.subscribe(market::OrdersTopic{alpaca::kId}, &ctx, [&](const market::OrderUpdate& u) {
        if (u.handle.broker_order_id == id) record_seen = true;
    }, hub::Throttle::ordered());
    auto s2 = rig.hub.subscribe(market::ExecutionsTopic{alpaca::kId}, &ctx, [&](const market::Execution& x) {
        if (x.exec_id == "act-7") record_before_fill = record_seen;
    }, hub::Throttle::ordered());
    std::optional<market::ReconcileResult> r;
    rig.router->reconcile([&](market::ReconcileResult res) { r = res; });
    REQUIRE(swa_test::conformance::wait([&] { return r.has_value() && record_before_fill.has_value(); }));
    CHECK(r->ok);
    CHECK(*record_before_fill);
    const auto* x = rec.exec_for({}, id);
    REQUIRE(x);
    CHECK(x->order_ref == op.request.order_ref);  // matched to the app's order, not made an outside one
}

namespace {

void run_alpaca(void (*suite)(swa_test::BrokerTarget&)) {
    OrderRig rig;
    rig.open();
    // The paper flag comes with the live provider's status in the app (alpaca_entry.cpp).
    hub::BrokerStatus st;
    st.broker = alpaca::kId;
    st.state = "connected";
    hub::BrokerAccountStatus paper;
    paper.account = "PA1234567";
    paper.paper = hub::BrokerPaper::Paper;
    st.accounts = {paper};
    rig.hub.publish(hub::BrokerStatusTopic{alpaca::kId}, st);
    swa_test::BrokerTarget t;
    t.hub = &rig.hub;
    t.router = rig.router.get();
    t.account = "PA1234567";
    t.stock.code = "AAPL";
    t.stock.kind = InstrumentKind::Stock;
    t.stock.exchange = "NASDAQ";
    t.working_price = 150.00;
    t.stop_working_price = 190.00;
    t.option = option_instrument(kOCC);
    t.option_working_price = 2.00;
    t.fill = [&rig](const QString& id, const QString&, double qty, double price) { rig.book.fill(id, qty, price); };
    suite(t);
}

}  // namespace

TEST_CASE("the Alpaca router passes the broker conformance suite over its fake", "[alpaca][trading][conformance]") {
    run_alpaca(swa_test::broker_conformance);
}

TEST_CASE("Alpaca orders are the same after a restart, over the fake", "[alpaca][trading][conformance][equivalence]") {
    run_alpaca(swa_test::restart_equivalence);
}

// ================================================================ A4: single-leg options
namespace {

market::OrderOp option_op(OrderRig& rig, market::Side side, market::PositionEffect effect, double qty = 1, double price = 2.00) {
    auto op = place_op(rig, qty, price);
    op.request.instrument = option_instrument(kOCC);
    op.request.side = side;
    op.request.effect = effect;
    return op;
}

}  // namespace

TEST_CASE("an option order's position intent comes from its side and the open or close decided for it", "[alpaca][trading][options]") {
    using market::PositionEffect;
    using market::Side;
    market::OrderRequest r;
    r.instrument = option_instrument(kOCC);
    auto intent = [&](Side side, PositionEffect e) {
        r.side = side;
        r.effect = e;
        return alp_trading::position_intent(r);
    };
    CHECK(intent(Side::Buy, PositionEffect::Open) == "buy_to_open");
    CHECK(intent(Side::Sell, PositionEffect::Open) == "sell_to_open");
    CHECK(intent(Side::Buy, PositionEffect::Close) == "buy_to_close");
    CHECK(intent(Side::Sell, PositionEffect::Close) == "sell_to_close");
    CHECK(intent(Side::Buy, PositionEffect::Unset).isEmpty());  // none decided: refused at the write
    r.instrument = stock_instrument("AAPL");
    CHECK(intent(Side::Buy, PositionEffect::Open).isEmpty());   // a stock order carries none
}

TEST_CASE("an option order is posted by its OCC symbol with its position intent; a stock order without one", "[alpaca][trading][options]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = option_op(rig, market::Side::Sell, market::PositionEffect::Close);
    REQUIRE(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    const auto body = QJsonDocument::fromJson(rig.lane_shared->all().last().body).object();
    CHECK(body.value("symbol").toString() == kOCC);
    CHECK(body.value("position_intent").toString() == "sell_to_close");
    CHECK(body.value("qty").toString() == "1");
    CHECK(body.value("time_in_force").toString() == "day");

    REQUIRE(dispatch_now(rig, place_op(rig, 1, 150.00)).sent);
    CHECK_FALSE(QJsonDocument::fromJson(rig.lane_shared->all().last().body).object().contains("position_intent"));
}

TEST_CASE("an option order with no open or close decided is refused at the write, and nothing is sent", "[alpaca][trading][options]") {
    OrderRig rig;
    rig.open();
    const auto r = dispatch_now(rig, option_op(rig, market::Side::Buy, market::PositionEffect::Unset));
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("opens or closes"));
    CHECK(rig.book.posts == 0);
}

TEST_CASE("a live option market order needs the OPRA feed; paper takes the indicative feed", "[alpaca][trading][options][quotes]") {
    CHECK(alp_trading::market_order_feed_ok("opra", false, true));
    CHECK_FALSE(alp_trading::market_order_feed_ok("indicative", false, true));
    CHECK_FALSE(alp_trading::market_order_feed_ok("sip", false, true));  // a stock feed is not an option feed
    CHECK(alp_trading::market_order_feed_ok("indicative", true, true));

    OrderRig rig("basic");  // Basic reads the indicative option feed
    rig.open();
    auto op = option_op(rig, market::Side::Buy, market::PositionEffect::Open);
    op.request.type = market::OrderType::Market;
    op.request.limit_price = kNaN;
    op.paper = market::PaperFlag::Live;
    const auto r = dispatch_now(rig, op);
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("OPRA"));
    CHECK(rig.book.posts == 0);
}

TEST_CASE("an order that ended while the stream was down, and that the closed read misses, is looked up", "[alpaca][trading][reconcile]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 1, 150.00);
    REQUIRE(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    const QString id = rec.broker_id_of(op.request.order_ref);
    // Alpaca cancelled it while no event reached the app, and it was submitted before the window the closed read covers.
    auto& o = rig.book.orders[id];
    o["status"] = "canceled";
    o["submitted_at"] = "2020-01-02T15:00:00Z";
    std::optional<market::ReconcileResult> r;
    rig.router->reconcile([&](market::ReconcileResult res) { r = res; });
    REQUIRE(swa_test::conformance::wait([&] { return r.has_value(); }));
    CHECK(r->ok);
    CHECK(r->sources.contains("order lookups"));
    CHECK(rec.state(op.request.order_ref) == market::OrderState::Cancelled);
    CHECK(rig.rest_shared->count_path("/v2/orders:by_client_order_id") == 1);

    SECTION("the order service's open orders are looked up after a restart too") {
        // A new router (a restart) has published nothing: the service gives it the journal's open refs.
        rig.router->watch_orders({{op.request.order_ref, "PA1234567", false}});
        std::optional<market::ReconcileResult> again;
        rig.router->reconcile([&](market::ReconcileResult res) { again = res; });
        REQUIRE(swa_test::conformance::wait([&] { return again.has_value(); }));
        CHECK(rig.rest_shared->count_path("/v2/orders:by_client_order_id") == 2);
    }
}

TEST_CASE("review fixes: lookups that fail, find nothing new, belong elsewhere, or find fills", "[alpaca][trading][reconcile]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 1, 150.00);
    REQUIRE(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    const QString id = rec.broker_id_of(op.request.order_ref);
    auto& o = rig.book.orders[id];
    o["submitted_at"] = "2020-01-02T15:00:00Z";  // outside the closed read's window
    auto run = [&] {
        std::optional<market::ReconcileResult> r;
        rig.router->reconcile([&](market::ReconcileResult res) { r = res; });
        REQUIRE(swa_test::conformance::wait([&] { return r.has_value(); }));
        return *r;
    };
    auto unknowns = [&] {
        int n = 0;
        for (const auto& u : rec.updates)
            if (u.handle.order_ref == op.request.order_ref && u.state == market::OrderState::Unknown) ++n;
        return n;
    };
    SECTION("a failed lookup doesn't fail the pass, and the order keeps its state") {
        o["status"] = "canceled";
        rig.book.lookup_status = 503;
        const auto r = run();
        CHECK(r.ok);
        CHECK(r.sources.contains("order lookups (1 failed)"));
        CHECK(rec.state(op.request.order_ref) == market::OrderState::Working);
        CHECK(unknowns() == 0);
    }
    SECTION("not found: Unknown once; an order already Unknown isn't published again") {
        o["status"] = "canceled";
        rig.book.lookup_status = 404;
        run();
        CHECK(unknowns() == 1);
        rig.router->watch_orders({{op.request.order_ref, "PA1234567", true}});
        run();
        CHECK(unknowns() == 1);
    }
    SECTION("another account's order isn't looked up") {
        o["status"] = "canceled";
        rig.router->watch_orders({{op.request.order_ref, "PA0000000", false}});
        const int before = rig.rest_shared->count_path("/v2/orders:by_client_order_id");
        run();
        CHECK(rig.rest_shared->count_path("/v2/orders:by_client_order_id") == before);
    }
    SECTION("a fill of an order found only by its lookup takes the order's ref") {
        o["status"] = "filled";
        o["filled_qty"] = "1";
        rig.book.activities.append(QJsonObject{{"id", "act-lk"}, {"activity_type", "FILL"}, {"order_id", id}, {"symbol", "AAPL"},
                                               {"side", "buy"}, {"qty", "1"}, {"cum_qty", "1"}, {"price", "150"},
                                               {"transaction_time", kOrderTs}});
        REQUIRE(run().ok);
        REQUIRE_FALSE(rec.execs.empty());
        CHECK(rec.execs.back().order_ref == op.request.order_ref);
    }
}

TEST_CASE("a full page of fills that ends without an id fails the read rather than stop early", "[alpaca][trading][reconcile]") {
    OrderRig rig;
    rig.open();
    for (int i = 1; i <= 100; ++i)
        rig.book.activities.append(QJsonObject{{"id", i == 100 ? QString() : QString("act-%1").arg(i, 4, 10, QChar('0'))},
                                               {"activity_type", "FILL"}, {"order_id", QString("outside-%1").arg(i)}, {"symbol", "AAPL"},
                                               {"side", "buy"}, {"qty", "1"}, {"cum_qty", "1"}, {"price", "150"}, {"transaction_time", kOrderTs}});
    std::optional<market::ReconcileResult> r;
    rig.router->reconcile([&](market::ReconcileResult res) { r = res; });
    REQUIRE(swa_test::conformance::wait([&] { return r.has_value(); }, 6000));
    CHECK_FALSE(r->ok);
    CHECK(r->message.contains("without an id"));
}

TEST_CASE("the fills read takes every page, not only the first hundred", "[alpaca][trading][reconcile]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    for (int i = 1; i <= 250; ++i)
        rig.book.activities.append(QJsonObject{{"id", QString("act-%1").arg(i, 4, 10, QChar('0'))}, {"activity_type", "FILL"},
                                               {"order_id", QString("outside-%1").arg(i)}, {"symbol", "AAPL"}, {"side", "buy"},
                                               {"qty", "1"}, {"cum_qty", "1"}, {"price", "150"}, {"transaction_time", kOrderTs}});
    const int reads_before = rig.book.fill_reads;
    std::optional<market::ReconcileResult> r;
    rig.router->reconcile([&](market::ReconcileResult res) { r = res; });
    REQUIRE(swa_test::conformance::wait([&] { return r.has_value(); }, 6000));
    CHECK(r->ok);
    CHECK(rig.book.fill_reads - reads_before == 3);  // 100 + 100 + 50
    swa_test::conformance::wait([&] { return rec.execs.size() >= 250; });  // they are delivered after the answer
    CHECK(rec.execs.size() == 250);
}

TEST_CASE("a status outside the table is Unknown, visible, never guessed; done_for_day is Unknown and labelled", "[alpaca][trading][orders]") {
    using market::OrderState;
    CHECK(alp_trading::state_for_status("held") == OrderState::Working);  // a bracket's leg until its entry fills (B4)
    CHECK(alp_trading::state_for_status("stopped") == OrderState::Unknown);
    CHECK(alp_trading::state_for_status("pending_review") == OrderState::Unknown);
    CHECK(alp_trading::state_for_status("suspended") == OrderState::Unknown);
    CHECK(alp_trading::state_for_status("calculated") == OrderState::Unknown);
    CHECK(alp_trading::state_for_status("something_new") == OrderState::Unknown);
    CHECK(alp_trading::state_for_status("done_for_day") == OrderState::Unknown);
    const auto dfd = alp_trading::map_trade_event(QJsonObject{{"event", "done_for_day"}, {"order", QJsonObject{{"id", "o9"}, {"client_order_id", "c9"}}}}, "PA1", now_ms());
    REQUIRE(dfd.update.has_value());
    CHECK(dfd.update->broker_status == "done_for_day");
    CHECK(dfd.update->message.contains("Ended for the day"));
}

TEST_CASE("the trade events map to the neutral states, with the executions from fills", "[alpaca][trading][parse]") {
    using market::OrderState;
    const QJsonObject order{{"id", "o1"}, {"client_order_id", "swa-1f6f0d5c-0000-4000-8000-000000000001"}, {"symbol", "AAPL"},
                            {"side", "buy"}, {"type", "limit"}, {"qty", "2"}, {"filled_qty", "2"}, {"filled_avg_price", "150.25"},
                            {"status", "filled"}, {"updated_at", kOrderTs}};
    const auto fill = alp_trading::map_trade_event(QJsonObject{{"stream", "trade_updates"},
                                                               {"data", QJsonObject{{"event", "fill"}, {"execution_id", "e1"}, {"order", order},
                                                                                    {"qty", "2"}, {"price", "150.25"}, {"timestamp", kOrderTs}}}},
                                                   "PA1", now_ms());
    REQUIRE(fill.update.has_value());
    CHECK(fill.update->state == OrderState::Filled);
    CHECK(fill.update->filled == Catch::Approx(2));
    CHECK(fill.update->avg_fill == Catch::Approx(150.25));
    CHECK(fill.update->app_owned);
    REQUIRE(fill.exec.has_value());
    CHECK(fill.exec->exec_id == "e1");
    CHECK(fill.exec->qty == Catch::Approx(2));
    CHECK(fill.exec->order_ref == "1f6f0d5c-0000-4000-8000-000000000001");
    CHECK(fill.exec->broker_order_id == "o1");

    const auto accepted = alp_trading::map_trade_event(QJsonObject{{"event", "accepted"}, {"order", QJsonObject{{"id", "o2"}, {"client_order_id", "c2"}}}}, "PA1", now_ms());
    CHECK(accepted.update->state == OrderState::Working);  // held by Alpaca: acknowledged, not Submitting
    const auto replaced = alp_trading::map_trade_event(QJsonObject{{"event", "replaced"}, {"order", QJsonObject{{"id", "o1"}, {"client_order_id", "c1"}, {"replaced_by", "o3"}}}}, "PA1", now_ms());
    CHECK(replaced.update->state == OrderState::Replaced);
    REQUIRE(replaced.update->replaced_by.has_value());
    CHECK(replaced.update->replaced_by->broker_order_id == "o3");
    const auto refused = alp_trading::map_trade_event(QJsonObject{{"event", "order_cancel_rejected"}, {"data", QJsonObject{}}, {"order", QJsonObject{{"id", "o1"}, {"client_order_id", "c1"}}}}, "PA1", now_ms());
    (void)refused;
    const auto cancel_refused = alp_trading::map_trade_event(QJsonObject{{"stream", "trade_updates"}, {"data", QJsonObject{{"event", "order_cancel_rejected"}, {"reason", "too late"}, {"order", QJsonObject{{"id", "o1"}, {"client_order_id", "c1"}}}}}}, "PA1", now_ms());
    REQUIRE(cancel_refused.update.has_value());
    CHECK(cancel_refused.update->warning_only);
    CHECK(cancel_refused.update->change_refused);
    CHECK(cancel_refused.update->refused == market::OrderUpdate::Refused::Cancel);
    CHECK(cancel_refused.update->message == "too late");
}

TEST_CASE("an order's remaining is its quantity less its fills; an update without a quantity carries none", "[alpaca][trading][parse]") {
    const auto event = [](const QString& name, QJsonObject order) {
        order.insert("id", "o1");
        order.insert("client_order_id", "swa-1f6f0d5c-0000-4000-8000-000000000001");
        return alp_trading::map_trade_event(QJsonObject{{"event", name}, {"order", order}}, "PA1", now_ms());
    };
    const auto partial = event("partial_fill", QJsonObject{{"qty", "5"}, {"filled_qty", "2"}});
    REQUIRE(partial.update.has_value());
    REQUIRE(partial.update->remaining.has_value());
    CHECK(*partial.update->remaining == Catch::Approx(3));
    const auto working = event("new", QJsonObject{{"qty", "5"}});  // no filled_qty: nothing filled yet
    REQUIRE(working.update->remaining.has_value());
    CHECK(*working.update->remaining == Catch::Approx(5));
    const auto filled = event("fill", QJsonObject{{"qty", "5"}, {"filled_qty", "5"}});
    REQUIRE(filled.update->remaining.has_value());
    CHECK(*filled.update->remaining == Catch::Approx(0));
    // A notional order has no quantity, and a frame without the order's quantity says nothing about what remains.
    CHECK_FALSE(event("new", QJsonObject{{"notional", "500"}}).update->remaining.has_value());
    CHECK_FALSE(event("order_cancel_rejected", QJsonObject{}).update->remaining.has_value());
}

TEST_CASE("an app order ref is a UUID; the order bodies carry the fields Alpaca takes", "[alpaca][trading][parse]") {
    CHECK(alp_trading::is_app_order_ref("swa-" + QUuid::createUuid().toString(QUuid::WithoutBraces)));
    // A UUID without the app's prefix is a client id from Alpaca's own app: outside the app, not ours.
    CHECK_FALSE(alp_trading::is_app_order_ref(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    CHECK_FALSE(alp_trading::is_app_order_ref(""));
    CHECK_FALSE(alp_trading::is_app_order_ref("ext-7"));
    market::OrderRequest r;
    r.instrument.code = "AAPL";
    r.quantity = 3;
    r.type = market::OrderType::Market;
    r.side = market::Side::Sell;
    r.order_ref = "ref-1";
    const auto m = alp_trading::place_body(r);
    CHECK(m.value("side").toString() == "sell");
    CHECK(m.value("type").toString() == "market");
    CHECK_FALSE(m.contains("limit_price"));
    r.type = market::OrderType::Limit;
    r.limit_price = 10.5;
    CHECK(alp_trading::place_body(r).value("limit_price").toString() == "10.5000");
    CHECK(alp_trading::amend_body(r).value("client_order_id").toString() == "swa-ref-1");
    CHECK(alp_trading::place_body(r).value("client_order_id").toString() == "swa-ref-1");
}

TEST_CASE("Alpaca stop and stop-limit orders: the bodies, the type names and the stop read back", "[alpaca][trading][orders][stop]") {
    market::OrderRequest r;
    r.instrument.code = "AAPL";
    r.quantity = 5;
    r.side = market::Side::Sell;
    r.order_ref = "ref-2";
    r.type = market::OrderType::Stop;
    r.stop_price = 148.5;
    auto b = alp_trading::place_body(r);
    CHECK(b.value("type").toString() == "stop");
    CHECK(b.value("stop_price").toString() == "148.5000");
    CHECK_FALSE(b.contains("limit_price"));
    r.type = market::OrderType::StopLimit;
    r.limit_price = 148.25;
    b = alp_trading::place_body(r);
    CHECK(b.value("type").toString() == "stop_limit");
    CHECK(b.value("stop_price").toString() == "148.5000");
    CHECK(b.value("limit_price").toString() == "148.2500");
    const auto a = alp_trading::amend_body(r);
    CHECK(a.value("stop_price").toString() == "148.5000");
    CHECK(a.value("limit_price").toString() == "148.2500");

    CHECK(alp_trading::order_type_from_alpaca("stop_limit") == market::OrderType::StopLimit);
    CHECK_FALSE(alp_trading::order_type_from_alpaca("trailing_stop").has_value());
    const auto o = alp_trading::parse_trade_order(QJsonObject{{"id", "x"}, {"type", "stop"}, {"stop_price", "148.5"}});
    CHECK(o.type == "stop");
    CHECK(o.stop_price == Catch::Approx(148.5));
}

TEST_CASE("a fill the stream published is not published again by reconcile, though the activity id differs", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    rig.book.fill("ord-1", 1, 150.25);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::PartiallyFilled; }));
    std::optional<market::ReconcileResult> r1;
    rig.router->reconcile([&](market::ReconcileResult r) { r1 = r; });
    REQUIRE(swa_test::conformance::wait([&] { return r1.has_value(); }));
    CHECK(r1->ok);
    spin(50);
    CHECK(rec.execs.size() == 1);  // the activity for the same 1 share is not a second fill
    CHECK(rec.execs.back().exec_id == "exec-1");
    rig.book.fill("ord-1", 1, 150.50);  // the second share: the stream publishes it
    REQUIRE(swa_test::conformance::wait([&] { return rec.execs.size() == 2; }));
    std::optional<market::ReconcileResult> r2;
    rig.router->reconcile([&](market::ReconcileResult r) { r2 = r; });
    REQUIRE(swa_test::conformance::wait([&] { return r2.has_value(); }));
    spin(50);
    CHECK(rec.execs.size() == 2);  // still two, one per share
}

TEST_CASE("a cancel or an amend with no broker order id is refused and nothing is sent", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    const int lane_before = rig.lane_shared->count();
    auto cancel = op;
    cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    cancel.kind = market::OrderOp::Cancel;
    cancel.broker_order_id.clear();  // the place was acknowledged but the id was not learned yet
    const auto c = dispatch_now(rig, cancel);
    CHECK_FALSE(c.sent);
    CHECK(c.message.contains("hasn't confirmed"));
    auto amend = op;
    amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id.clear();
    amend.replaces_ref = op.request.order_ref;
    amend.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    CHECK_FALSE(dispatch_now(rig, amend).sent);
    CHECK(rig.book.deletes == 0);
    CHECK(rig.book.patches == 0);
    CHECK(rig.lane_shared->count() == lane_before);  // no DELETE /v2/orders/ and no PATCH /v2/orders/
}

TEST_CASE("a place waits for the trade-updates stream; the refusal starts the stream", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.account->reload();
    REQUIRE(wait_until([&] { return rig.account->info().has_value(); }, 4000));
    REQUIRE_FALSE(rig.router->listening());
    const auto op = place_op(rig, 2, 150.25);
    const auto r = dispatch_now(rig, op);
    CHECK_FALSE(r.sent);
    CHECK(r.message.contains("not connected"));
    CHECK(rig.book.posts == 0);
    CHECK(wait_until([&] { return rig.router->listening(); }, 4000));  // the stream came up
}

TEST_CASE("an amend refused by Alpaca also rejects its replacement order", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    rig.book.next_write = FakeOrderBook::Trick::Refuse;
    auto amend = op;
    amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id = "ord-1";
    amend.replaces_ref = op.request.order_ref;
    amend.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    CHECK(dispatch_now(rig, amend).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(amend.request.order_ref) == market::OrderState::Rejected; }));
    CHECK(rec.state(op.request.order_ref) == market::OrderState::Working);  // the order stands
}

// The latest state the router published for a ref, Unknown included (Recorder::state leaves Unknown out on purpose).
std::optional<market::OrderState> latest_state(const swa_test::conformance::Recorder& rec, const QString& ref) {
    for (auto it = rec.updates.rbegin(); it != rec.updates.rend(); ++it)
        if (it->handle.order_ref == ref && !it->warning_only) return it->state;
    return std::nullopt;
}

TEST_CASE("a cancel of an order Alpaca doesn't have is Unknown, not Working, and is not a warning", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    // The place is acknowledged twice: by the REST reply and by the stream's "new" event. Let the echo land first, or it arrives
    // after the cancel's 404 and puts Working back on top of Unknown.
    REQUIRE(swa_test::conformance::wait([&] {
        int working = 0;
        for (const auto& u : rec.updates) working += u.handle.order_ref == op.request.order_ref && u.state == market::OrderState::Working;
        return working >= 2;
    }));
    rig.book.orders.clear();  // Alpaca has no such order, by its id or its client id
    auto cancel = op;
    cancel.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    cancel.kind = market::OrderOp::Cancel;
    cancel.broker_order_id = "ord-99";
    CHECK(dispatch_now(rig, cancel).sent);
    spin(300);
    REQUIRE(swa_test::conformance::wait([&] { return latest_state(rec, op.request.order_ref) == market::OrderState::Unknown; }));
    bool warned = false;
    for (const auto& u : rec.updates) warned = warned || (u.handle.order_ref == op.request.order_ref && u.warning_only);
    CHECK_FALSE(warned);  // a warning restores Working; this order is not Working
}

TEST_CASE("an amend of an order Alpaca doesn't have is not made: the old order is Unknown and the replacement Rejected", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    auto amend = op;
    amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id = "ord-99";
    amend.replaces_ref = op.request.order_ref;
    amend.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    CHECK(dispatch_now(rig, amend).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(amend.request.order_ref) == market::OrderState::Rejected; }));
    CHECK(latest_state(rec, op.request.order_ref) == market::OrderState::Unknown);
    CHECK(rig.book.patches == 0);
}

TEST_CASE("an unclear amend whose replacement Alpaca never made is Rejected; the old order is not Replaced", "[alpaca][trading][orders]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    rig.book.next_write = FakeOrderBook::Trick::LoseReply;  // the PATCH is answered with a 500 and nothing changes at Alpaca
    auto amend = op;
    amend.op_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    amend.kind = market::OrderOp::Amend;
    amend.broker_order_id = "ord-1";
    amend.replaces_ref = op.request.order_ref;
    amend.request.order_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    CHECK(dispatch_now(rig, amend).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(amend.request.order_ref) == market::OrderState::Rejected; }));
    CHECK(rec.state(op.request.order_ref) != market::OrderState::Replaced);
    CHECK(rig.book.patches == 0);
}

TEST_CASE("a position list that doesn't show a fill yet keeps its earlier time, and is read again until it does", "[alpaca][trading][account]") {
    // Seen on paper (2026-12-14): 10 puts bought, and the read right after the fill still showed none, stamped after the
    // fill. A sale of them looked like an opening, with "short put not secured by cash".
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    std::vector<market::PositionList> lists;
    QObject ctx;
    auto sub = rig.hub.subscribe(market::PositionsTopic{alpaca::kId}, &ctx, [&](const market::PositionList& l) { lists.push_back(l); });
    const auto op = place_op(rig, 2, 150.25);
    REQUIRE(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    const Millis before_fill = now_ms();
    const int reads = rig.rest_shared->count_path("/v2/positions");
    rig.book.fill("ord-1", 1, 150.25);  // Alpaca's positions still say nothing is held
    REQUIRE(swa_test::conformance::wait([&] { return rig.rest_shared->count_path("/v2/positions") >= reads + 2; }, 4000));
    REQUIRE_FALSE(lists.empty());
    CHECK(lists.back().complete);
    CHECK(lists.back().time < before_fill);  // the fill still counts as not in the positions
    rig.book.positions_body = R"([{"symbol":"AAPL","asset_class":"us_equity","qty":"1","side":"long","avg_entry_price":"150.25"}])";
    REQUIRE(swa_test::conformance::wait([&] { return !lists.empty() && lists.back().time >= before_fill; }, 4000));
    CHECK(rig.account->held("AAPL") == std::optional<double>(1.0));
    const int settled = rig.rest_shared->count_path("/v2/positions");
    swa_test::spin(1500);
    CHECK(rig.rest_shared->count_path("/v2/positions") == settled);  // no more reads once it shows
}

TEST_CASE("a fill reloads the positions, as the account does on reconnect", "[alpaca][trading][account]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto op = place_op(rig, 2, 150.25);
    CHECK(dispatch_now(rig, op).sent);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    const int before = rig.rest_shared->count_path("/v2/positions");
    rig.book.fill("ord-1", 1, 150.25);
    REQUIRE(swa_test::conformance::wait([&] { return rig.rest_shared->count_path("/v2/positions") > before; }));
}


// ================================================================ brackets (B4)

namespace {

std::array<market::OrderOp, 3> alpaca_bracket(OrderRig& rig, double entry = 150.00, double target = 155.00, double stop = 145.00) {
    std::array<market::OrderOp, 3> ops{place_op(rig, 2, entry), place_op(rig, 2, target), place_op(rig, 2, 0)};
    const QString bid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    ops[0].request.bracket_role = market::BracketRole::Entry;
    ops[1].request.bracket_role = market::BracketRole::TakeProfit;
    ops[2].request.bracket_role = market::BracketRole::StopLoss;
    for (int k = 0; k < 3; ++k) {
        ops[k].request.bracket_id = bid;
        if (k > 0) {
            ops[k].request.side = market::Side::Sell;
            ops[k].request.parent_ref = ops[0].request.order_ref;
        }
    }
    ops[2].request.type = market::OrderType::Stop;
    ops[2].request.limit_price = kNaN;
    ops[2].request.stop_price = stop;
    return ops;
}

QVector<market::DispatchResult> send_alpaca_bracket(OrderRig& rig, const std::array<market::OrderOp, 3>& ops) {
    std::optional<QVector<market::DispatchResult>> r;
    rig.router->dispatch_bracket(ops[0], ops[1], ops[2], [&](QVector<market::DispatchResult> d) { r = d; });
    REQUIRE(wait_until([&] { return r.has_value(); }, 4000));
    REQUIRE(r->size() == 3);
    return *r;
}

const market::OrderUpdate* last_for(const swa_test::conformance::Recorder& rec, const QString& ref) {
    for (auto it = rec.updates.rbegin(); it != rec.updates.rend(); ++it)
        if (it->handle.order_ref == ref) return &*it;
    return nullptr;
}

}  // namespace

TEST_CASE("an Alpaca bracket is one POST with order_class bracket, and its legs are mapped to the app's exits", "[alpaca][trading][orders][bracket]") {
    OrderRig rig;
    rig.open();
    CHECK(rig.router->capabilities().brackets);
    CHECK_FALSE(rig.router->capabilities().bracket_leg_modify);  // D8: until the paper check
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    auto ops = alpaca_bracket(rig);
    SECTION("a stop loss") {}
    SECTION("a stop-limit stop loss") {
        ops[2].request.type = market::OrderType::StopLimit;
        ops[2].request.limit_price = 144.50;
    }
    for (const auto& r : send_alpaca_bracket(rig, ops)) {
        INFO(r.message.toStdString());
        REQUIRE(r.sent);
    }
    REQUIRE(rig.lane_shared->count() == 1);
    const auto body = QJsonDocument::fromJson(rig.lane_shared->all().last().body).object();
    CHECK(body.value("order_class").toString() == "bracket");
    CHECK(body.value("client_order_id").toString() == "swa-" + ops[0].request.order_ref);
    CHECK(body.value("time_in_force").toString() == "day");
    CHECK(body.value("take_profit").toObject().value("limit_price").toString() == "155.0000");
    CHECK(body.value("stop_loss").toObject().value("stop_price").toString() == "145.0000");
    CHECK(body.value("stop_loss").toObject().contains("limit_price") == (ops[2].request.type == market::OrderType::StopLimit));
    for (const auto& op : ops)
        REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Working; }));
    CHECK(rec.broker_id_of(ops[1].request.order_ref) == rig.book.last_bracket[1]);
    CHECK(rec.broker_id_of(ops[2].request.order_ref) == rig.book.last_bracket[2]);
    const auto* sl = last_for(rec, ops[2].request.order_ref);
    REQUIRE(sl);
    CHECK(sl->app_owned);
    CHECK(sl->broker_status == "held");
    REQUIRE(sl->details);
    CHECK(sl->details->bracket_role == market::BracketRole::StopLoss);
    CHECK(sl->details->parent_broker_id == rig.book.last_bracket[0]);

    // The entry fills: the legs go live; the take profit fills: its fill is the exit's, and the stop loss is canceled.
    rig.book.fill(rig.book.last_bracket[0], 2, 150.00);
    rig.book.fill(rig.book.last_bracket[1], 2, 155.00);
    REQUIRE(swa_test::conformance::wait([&] { return rec.state(ops[2].request.order_ref) == market::OrderState::Cancelled; }));
    REQUIRE(swa_test::conformance::wait([&] { return rec.exec_for(ops[1].request.order_ref, {}) != nullptr; }));
    // No order of the bracket is an outside order.
    for (const auto& u : rec.updates) CHECK(u.app_owned);
}

TEST_CASE("an Alpaca bracket is refused whole when one leg can't be written, and nothing is posted", "[alpaca][trading][orders][bracket]") {
    SECTION("a live stop loss on the IEX feed") {
        OrderRig rig("basic");
        rig.open();
        auto ops = alpaca_bracket(rig);
        for (auto& op : ops) op.paper = market::PaperFlag::Live;
        const auto rs = send_alpaca_bracket(rig, ops);
        for (const auto& r : rs) CHECK_FALSE(r.sent);
        CHECK(rs[0].message.contains("live stop order needs the SIP feed"));
        CHECK(rig.lane_shared->count() == 0);
    }
    SECTION("one leg's draft was discarded") {
        OrderRig rig;
        rig.open();
        auto ops = alpaca_bracket(rig);
        ops[1].still_valid = [] { return QString("changed while it waited (test)"); };
        for (const auto& r : send_alpaca_bracket(rig, ops)) CHECK_FALSE(r.sent);
        CHECK(rig.lane_shared->count() == 0);
    }
    SECTION("an option, or a stop entry") {
        OrderRig rig;
        rig.open();
        auto ops = alpaca_bracket(rig);
        ops[0].request.type = market::OrderType::Stop;
        ops[0].request.stop_price = 151;
        for (const auto& r : send_alpaca_bracket(rig, ops)) CHECK_FALSE(r.sent);
        auto opt = alpaca_bracket(rig);
        for (auto& op : opt) op.request.instrument.kind = InstrumentKind::Option;
        for (const auto& r : send_alpaca_bracket(rig, opt)) CHECK_FALSE(r.sent);
        CHECK(rig.lane_shared->count() == 0);
    }
}

TEST_CASE("Alpaca refusing a bracket rejects its three orders; an unclear answer leaves them Unknown until they are found", "[alpaca][trading][orders][bracket]") {
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const auto ops = alpaca_bracket(rig);
    SECTION("refused") {
        rig.book.next_write = FakeOrderBook::Trick::Refuse;
        for (const auto& r : send_alpaca_bracket(rig, ops)) {
            INFO(r.message.toStdString());
            CHECK(r.sent);
        }  // written: Alpaca answered
        for (const auto& op : ops)
            REQUIRE(swa_test::conformance::wait([&] { return rec.state(op.request.order_ref) == market::OrderState::Rejected; }));
    }
    SECTION("the reply is lost: the entry is looked up, the legs found by the next reconcile") {
        rig.book.lost_reply_ = true;
        for (const auto& r : send_alpaca_bracket(rig, ops)) {
            INFO(r.message.toStdString());
            CHECK(r.sent);
        }
        REQUIRE(swa_test::conformance::wait([&] { return rec.state(ops[0].request.order_ref) == market::OrderState::Working; }));
        std::optional<market::ReconcileResult> res;
        rig.router->reconcile([&](market::ReconcileResult r) { res = r; });
        REQUIRE(swa_test::conformance::wait([&] { return res.has_value(); }));
        for (int k = 1; k < 3; ++k) {
            REQUIRE(swa_test::conformance::wait([&] { return rec.state(ops[k].request.order_ref) == market::OrderState::Working; }));
            CHECK(rec.broker_id_of(ops[k].request.order_ref) == rig.book.last_bracket[k]);
        }
        for (const auto& u : rec.updates) CHECK(u.app_owned);  // the legs were never taken for outside orders
    }
}

TEST_CASE("Alpaca bracket legs that arrive before their entry wait for it", "[alpaca][trading][orders][bracket]") {
    // The stream frames, sent here in the order under test: the legs first. Each leg's client id is Alpaca's.
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    const QString entry_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto in_group = [](QJsonObject o, const QString& role) {
        o["order_class"] = "bracket";
        o["group_id"] = "grp-early";
        o["group_role"] = role;
        return o;
    };
    const QJsonObject entry = in_group(FakeOrderBook::record("e-1", "swa-" + entry_ref, "new", 2, 0, 0, 150.0, "buy", "limit"), "entry");
    const QJsonObject tp = in_group(FakeOrderBook::record("l-1", QUuid::createUuid().toString(QUuid::WithoutBraces), "held", 2, 0, 0, 155.0,
                                                          "sell", "limit"), "take_profit");
    const QJsonObject sl = in_group(FakeOrderBook::record("l-2", QUuid::createUuid().toString(QUuid::WithoutBraces), "held", 2, 0, 0, 0,
                                                          "sell", "stop"), "stop_loss");
    rig.book.event("new", tp);
    rig.book.event("new", sl);
    swa_test::spin(300);
    SECTION("the entry comes: the legs are the app's, by their entry and role") {
        CHECK(rec.updates.empty());  // held back
        rig.book.event("new", entry);
        REQUIRE(swa_test::conformance::wait([&] { return rec.updates.size() >= 3; }));
        for (const auto& u : rec.updates) {
            CHECK(u.app_owned);
            if (u.details && market::is_exit(u.details->bracket_role)) CHECK(u.details->parent_broker_id == "e-1");
        }
    }
    SECTION("no entry comes: after a while they go out as they are, outside orders") {
        REQUIRE(swa_test::conformance::wait([&] { return rec.updates.size() >= 2; }, 5000));
        for (const auto& u : rec.updates) CHECK_FALSE(u.app_owned);
    }
}

TEST_CASE("after a restart, Alpaca bracket legs are known by the ids the order service gives, or by their entry and role", "[alpaca][trading][orders][bracket]") {
    OrderRig rig;
    rig.open();
    const auto ops = alpaca_bracket(rig);
    for (const auto& r : send_alpaca_bracket(rig, ops)) {
        INFO(r.message.toStdString());
        CHECK(r.sent);
    }
    swa_test::spin(100);
    // A new router: the app restarted. It knows nothing of the bracket.
    auto lt = std::make_unique<FakeHttp>();
    lt->shared->handler = [&](const market::HttpRequest& r) { return rig.book.answer(r); };
    auto lane = lt->shared;
    rig.router = std::make_unique<alp_trading::AlpacaOrderRouter>(*rig.account, *rig.rest, rig.hub, nullptr, std::move(lt));
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    SECTION("the service gives the exits' ids") {
        rig.router->watch_orders({{ops[0].request.order_ref, "PA1234567", false, {}, market::BracketRole::Entry},
                                  {ops[1].request.order_ref, "PA1234567", false, rig.book.last_bracket[1], market::BracketRole::TakeProfit},
                                  {ops[2].request.order_ref, "PA1234567", false, rig.book.last_bracket[2], market::BracketRole::StopLoss}});
        rig.open();
        std::optional<market::ReconcileResult> res;
        rig.router->reconcile([&](market::ReconcileResult r) { res = r; });
        REQUIRE(swa_test::conformance::wait([&] { return res.has_value(); }));
        // The recorder hears the hub's queued delivery, which can still be on its way when the reconcile answers (the
        // order service's own checks are queued behind it): wait for the state rather than reading it at once.
        for (int k = 1; k < 3; ++k)
            CHECK(swa_test::conformance::wait([&] { return rec.state(ops[k].request.order_ref) == market::OrderState::Working; }));
        // An exit the reads don't return is looked up by its Alpaca id, never by a client id.
        rig.book.orders[rig.book.last_bracket[2]]["status"] = "canceled";
        rig.book.orders[rig.book.last_bracket[2]]["submitted_at"] = "2020-01-01T00:00:00Z";
        const int by_id = rig.book.id_reads;
        res.reset();
        rig.router->reconcile([&](market::ReconcileResult r) { res = r; });
        REQUIRE(swa_test::conformance::wait([&] { return res.has_value(); }));
        CHECK(rig.book.id_reads > by_id);
        CHECK(swa_test::conformance::wait([&] { return rec.state(ops[2].request.order_ref) == market::OrderState::Cancelled; }));
    }
    SECTION("the app stopped before the reply: the exits are the entry's, by role") {
        rig.router->watch_orders({{ops[0].request.order_ref, "PA1234567", true, {}, market::BracketRole::Entry}});
        rig.open();
        std::optional<market::ReconcileResult> res;
        rig.router->reconcile([&](market::ReconcileResult r) { res = r; });
        REQUIRE(swa_test::conformance::wait([&] { return res.has_value(); }));
        const auto exits = [&] {
            return std::count_if(rec.updates.begin(), rec.updates.end(),
                                 [](const market::OrderUpdate& u) { return u.details && market::is_exit(u.details->bracket_role); });
        };
        CHECK(swa_test::conformance::wait([&] { return exits() >= 2; }));  // the hub's delivery may still be queued
        int legs = 0;
        for (const auto& u : rec.updates)
            if (u.details && market::is_exit(u.details->bracket_role)) {
                ++legs;
                CHECK(u.app_owned);
                CHECK(u.handle.order_ref.isEmpty());  // the service matches it by its entry and role
                CHECK(u.details->parent_broker_id == rig.book.last_bracket[0]);
            }
        CHECK(legs >= 2);
    }
}

TEST_CASE("Alpaca bracket legs held for their entry are not published as outside orders while the bracket's answer is out", "[alpaca][trading][orders][bracket]") {
    // The stream gives the legs and never the entry; the reply takes longer than the hold. The legs wait for it, and are
    // the app's exits; none becomes an outside order (which would stay, netted as a closing order).
    OrderRig rig;
    rig.open();
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    rig.book.bracket_leg_events_first = true;
    rig.book.bracket_entry_event = false;
    rig.lane_shared->delay = [](const market::HttpRequest& r) { return r.method == "POST" ? 4500 : 0; };
    const auto ops = alpaca_bracket(rig);
    for (const auto& r : send_alpaca_bracket(rig, ops)) {
        INFO(r.message.toStdString());
        CHECK(r.sent);
    }
    for (int k = 1; k < 3; ++k)
        REQUIRE(swa_test::conformance::wait([&] { return rec.broker_id_of(ops[k].request.order_ref) == rig.book.last_bracket[k]; }, 9000));
    for (const auto& u : rec.updates) CHECK(u.app_owned);
}

TEST_CASE("an Alpaca bracket leg's update is published before its fill", "[alpaca][trading][orders][bracket]") {
    // After a restart before Alpaca named the legs: the stop loss fills. The order service must name the exit (by its
    // entry and role) before the fill comes, or the fill makes an outside order.
    OrderRig rig;
    rig.open();
    QObject ctx;
    std::vector<QString> log;
    auto s1 = rig.hub.subscribe(market::OrdersTopic{alpaca::kId}, &ctx, [&](const market::OrderUpdate& u) {
        if (u.details && u.details->bracket_role == market::BracketRole::StopLoss) log.push_back("update");
    }, hub::Throttle::ordered());
    auto s2 = rig.hub.subscribe(market::ExecutionsTopic{alpaca::kId}, &ctx, [&](const market::Execution& x) {
        if (x.broker_order_id == "l-f") log.push_back("fill");
    },
                                hub::Throttle::ordered());
    auto in_group = [](QJsonObject o, const QString& role) {
        o["order_class"] = "bracket";
        o["group_id"] = "grp-f";
        o["group_role"] = role;
        return o;
    };
    const QString entry_ref = QUuid::createUuid().toString(QUuid::WithoutBraces);
    rig.router->watch_orders({{entry_ref, "PA1234567", false, {}, market::BracketRole::Entry}});
    rig.book.event("fill", in_group(FakeOrderBook::record("e-f", "swa-" + entry_ref, "filled", 2, 2, 150.0, 150.0, "buy", "limit"), "entry"),
                   "x-e", 2, 150.0);
    SECTION("its entry is known") {}
    SECTION("its entry isn't, yet: the fill waits with the leg") {
        rig.book.orders.clear();
    }
    const QJsonObject sl = in_group(FakeOrderBook::record("l-f", QUuid::createUuid().toString(QUuid::WithoutBraces), "filled", 2, 2, 145.0, 0,
                                                          "sell", "stop"), "stop_loss");
    rig.book.event("fill", sl, "x-l", 2, 145.0);
    REQUIRE(swa_test::conformance::wait([&] { return log.size() >= 2; }));
    CHECK(log[0] == "update");
    CHECK(log[1] == "fill");
}

TEST_CASE("after a restart, the legs of the app's Alpaca bracket take their refs from their entry's", "[alpaca][trading][orders][bracket]") {
    // The app stopped before Alpaca named the legs: the exits have no ids, only their entry's ref. Their refs come back
    // by role, not by the order service's guess.
    OrderRig rig;
    rig.open();
    const auto ops = alpaca_bracket(rig);
    for (const auto& r : send_alpaca_bracket(rig, ops)) {
        INFO(r.message.toStdString());
        CHECK(r.sent);
    }
    swa_test::spin(100);
    auto lt = std::make_unique<FakeHttp>();
    lt->shared->handler = [&](const market::HttpRequest& r) { return rig.book.answer(r); };
    rig.router = std::make_unique<alp_trading::AlpacaOrderRouter>(*rig.account, *rig.rest, rig.hub, nullptr, std::move(lt));
    swa_test::conformance::Recorder rec(rig.hub, alpaca::kId);
    rig.router->watch_orders({{ops[0].request.order_ref, "PA1234567", true, {}, market::BracketRole::Entry},
                              {ops[1].request.order_ref, "PA1234567", true, {}, market::BracketRole::TakeProfit, ops[0].request.order_ref},
                              {ops[2].request.order_ref, "PA1234567", true, {}, market::BracketRole::StopLoss, ops[0].request.order_ref}});
    rig.open();
    std::optional<market::ReconcileResult> res;
    rig.router->reconcile([&](market::ReconcileResult r) { res = r; });
    REQUIRE(swa_test::conformance::wait([&] { return res.has_value(); }));
    for (int k = 1; k < 3; ++k)  // the hub's delivery may still be queued when the reconcile answers
        CHECK(swa_test::conformance::wait([&] { return rec.broker_id_of(ops[k].request.order_ref) == rig.book.last_bracket[k]; }));
}
