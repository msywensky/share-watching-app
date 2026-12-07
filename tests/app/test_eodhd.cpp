// SPDX-License-Identifier: Apache-2.0
// SWA tests: EODHD client and plan monitor (removed in Phase 1). Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("request planner counts calls and refuses background work below the reserve", "[eodhd]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeTransport final : eodhd::HttpTransport {
        int calls = 0;
        void get(const eodhd::HttpRequest& req, std::function<void(eodhd::HttpResponse)> done) override {
            const QUrl& url = req.url;
            ++calls;
            CHECK_FALSE(url.toString().contains("api_token"));  // key travels in the Authorization header
            CHECK(req.header("authorization") == "Bearer TESTKEY");
            eodhd::HttpResponse r;
            r.status = 200;
            r.body = R"([{"date":"2026-01-02","open":1,"high":2,"low":0.5,"close":1.5,"adjusted_close":1.5,"volume":10}])";
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    auto t = std::make_unique<FakeTransport>();
    auto* tp = t.get();
    eodhd::RequestPlanner planner(hub, *s.market, std::move(t), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    // Callbacks arrive on QtConcurrent worker threads, so count atomically and assert on this thread.
    std::atomic<int> done{0}, good{0};
    for (int k = 0; k < 3; ++k)  // identical requests are de-duplicated
        client.eod("DEMO1.US", QDate(2026, 1, 1), QDate(2026, 1, 5), eodhd::Interactive, [](const QDate&) { return Millis(0); },
                   [&done, &good](QVector<BarRec> b, QString, int st) {
                       if (st == 200 && b.size() == 1) ++good;
                       ++done;
                   });
    for (int i = 0; i < 100 && done < 3; ++i) spin(20);
    CHECK(done == 3);
    CHECK(good == 3);
    CHECK(tp->calls == 1);
    CHECK(s.market->counted_calls(QDateTime::currentDateTimeUtc().date().toString(Qt::ISODate)) == 1);
}


TEST_CASE("API answers are logged as a clipped sample, never in full", "[eodhd][log]") {
    // 1,000 bars: the log shows two and says how much was left out.
    QByteArray big = "[";
    for (int i = 0; i < 1000; ++i)
        big += (i ? "," : "") + QByteArray(R"({"date":"2026-11-)") + QByteArray::number(10 + i % 20) +
               R"(","open":1.5,"note":"a } and a \" in a string","close":2.5})";
    big += "]";
    const QString c = eodhd::RequestPlanner::clip_body(big);
    CHECK(c.contains("[clipped: 1000 records,"));
    CHECK(c.count("\"date\"") == 2);  // the first two records only
    CHECK(c.size() < 500);
    CHECK(c.contains("a } and a"));     // braces and quotes inside strings do not end a record
    // A short answer is shown whole and not marked.
    const QString small = eodhd::RequestPlanner::clip_body(R"([{"date":"2026-11-27","close":1}])");
    CHECK(small == R"([{"date":"2026-11-27","close":1}])");
    // Not a list: the first 200 characters.
    const QString obj = eodhd::RequestPlanner::clip_body(QByteArray(R"({"code":"X","data":")") + QByteArray(5000, 'x') + "\"}");
    CHECK(obj.contains("[clipped: 5022 bytes]"));
    CHECK(obj.size() < 260);
}


TEST_CASE("the WebSocket test tells an allowed key from a refused one", "[eodhd][plan]") {
    // EODHD's answers, as observed: an accepted key, and a refused one (note the field name).
    FakeWsServer ok(R"({"status_code":200,"message":"Authorized"})");
    CHECK(probe(ok.base()).first == eodhd::WsProbeResult::Available);
    FakeWsServer refused(R"({"status":403,"message":"Server error"})");
    const auto r = probe(refused.base());
    CHECK(r.first == eodhd::WsProbeResult::Refused);
    CHECK(r.second.contains("403"));
    FakeWsServer closes("");  // closes without answering
    CHECK(probe(closes.base()).first == eodhd::WsProbeResult::Refused);
    QString dead;
    {
        FakeWsServer gone("x");
        dead = gone.base();
    }  // nothing listens there any more
    CHECK(probe(dead).first == eodhd::WsProbeResult::Unknown);
}


TEST_CASE("a refused stream stops reconnecting and reports it", "[eodhd][plan]") {
    FakeWsServer refused(R"({"status":403,"message":"Server error"})");
    hub::DataHub hub;
    eodhd::WsManager ws(hub, refused.base());
    ws.set_api_key("TESTKEY");
    QString why;
    QObject::connect(&ws, &eodhd::WsManager::refused, [&](const QString&, const QString& m) { why = m; });
    eodhd::WsSymbol s;
    s.stream = eodhd::Stream::US;
    s.ws_symbol = "AAPL";
    s.instrument = 1;
    ws.set_subscriptions({s});
    for (int i = 0; i < 100 && why.isEmpty(); ++i) spin(20);
    CHECK(why.contains("403"));
    spin(2500);  // the reconnect back-off starts at about 1 s
    CHECK(refused.connections == 1);
    ws.shutdown();
}


TEST_CASE("the plan monitor learns what the key allows and locks out the rest", "[eodhd][plan]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeEod final : eodhd::HttpTransport {
        void get(const eodhd::HttpRequest& req, std::function<void(eodhd::HttpResponse)> done) override {
            const QUrl& url = req.url;
            eodhd::HttpResponse r;
            const QString p = url.path();
            if (p.endsWith("/user")) {
                r.status = 200;
                r.body = R"({"dailyRateLimit":20,"apiRequests":0,"subscriptionType":"free"})";
            } else if (p.contains("/intraday/")) {
                r.status = 403;
            } else if (p.contains("/real-time/")) {
                r.status = 200;
                r.body = R"({"code":"AAPL.US","timestamp":1700000000,"open":1,"high":1,"low":1,"close":1,"volume":1,"previousClose":1})";
            } else {
                r.status = 404;
            }
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    eodhd::RequestPlanner planner(hub, *s.market, std::make_unique<FakeEod>(), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, hist, cal);
    app::EodhdLiveProvider live(hub, client, quotes);
    app::PlanMonitor plan(hub, *s.user, planner, live, hist);
    plan.set_probe([](const QString&, app::PlanMonitor::ProbeDone done) {
        QTimer::singleShot(1, [done] { done(eodhd::WsProbeResult::Refused, "the real-time stream refused the key (403 Server error)"); });
    });
    plan.start("TESTKEY");
    planner.sync_user();
    // One intraday refusal for a US symbol settles intraday; a delayed quote confirms delayed quotes.
    client.intraday("AAPL.US", SourceInterval::M5, 1700000000, 1700086400, eodhd::Interactive, [](auto, auto, auto) {});
    client.real_time({"AAPL.US"}, eodhd::PanelRefresh, [](auto, auto) {});
    for (int i = 0; i < 100 && !(plan.settled() && plan.features().intraday == hub::Availability::No &&
                                  plan.features().delayed_quotes == hub::Availability::Yes);
         ++i)
        spin(20);
    const auto f = hub.last(hub::PlanTopic{});
    REQUIRE(f);
    CHECK(f->realtime == hub::Availability::No);
    CHECK(f->realtime_note.contains("403"));
    CHECK(f->intraday == hub::Availability::No);
    CHECK(f->delayed_quotes == hub::Availability::Yes);
    CHECK(f->plan == "free");
    CHECK(!hist.intraday_available());  // no more intraday requests
    // Without a stream every demand is polled.
    Instrument in;
    in.code = "AAPL";
    in.exchange = "US";
    in.id = master.ensure(in);
    live.set_demands({{in, 1}}, {});
    const auto st = hub.last(hub::FeedStatusTopic{in.id});
    REQUIRE(st);
    CHECK(st->state == "delayed");
    // Saved per key: the same key starts from what was learnt, another key from unknown.
    app::PlanMonitor again(hub, *s.user, planner, live, hist);
    again.set_probe([](const QString&, app::PlanMonitor::ProbeDone) {});  // never answers
    again.start("TESTKEY");
    CHECK(again.features().intraday == hub::Availability::No);
    CHECK(again.features().realtime == hub::Availability::No);
    again.start("ANOTHERKEY");
    CHECK(again.features().intraday == hub::Availability::Unknown);
    CHECK(hist.intraday_available());
    live.shutdown();
}


TEST_CASE("streamed symbols that never deliver while their market is open fall back to polling", "[eodhd][plan]") {
    // A stream that accepts the key but only carries ETH-USD (as test keys carry only some symbols).
    QWebSocketServer server("fake", QWebSocketServer::NonSecureMode);
    REQUIRE(server.listen(QHostAddress::LocalHost, 0));
    QObject::connect(&server, &QWebSocketServer::newConnection, [&] {
        auto* c = server.nextPendingConnection();
        c->sendTextMessage(R"({"status_code":200,"message":"Authorized"})");
        QObject::connect(c, &QWebSocket::textMessageReceived, c, [c](const QString& msg) {
            if (msg.contains("subscribe")) c->sendTextMessage(R"({"s":"ETH-USD","p":2000.5,"q":0.1,"t":1700000000000})");
        });
    });
    TempStores s;
    hub::DataHub hub;
    struct NoRest final : eodhd::HttpTransport {
        void get(const eodhd::HttpRequest&, std::function<void(eodhd::HttpResponse)> done) override {
            eodhd::HttpResponse r;
            r.status = 404;
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    eodhd::RequestPlanner planner(hub, *s.market, std::make_unique<NoRest>(), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, hist, cal);
    app::EodhdLiveProvider live(hub, client, quotes, &cal, QString("ws://127.0.0.1:%1/").arg(server.serverPort()));
    live.set_api_key("TESTKEY");
    live.set_silence_check(2500, 100);  // the clock starts at allocation, before connect, auth and subscribe
    live.set_websockets_available(true);
    auto make = [&](const QString& code) {
        Instrument in;
        in.code = code;
        in.exchange = "CC";  // crypto: always open
        in.id = master.ensure(in);
        return in;
    };
    const Instrument btc = make("BTC-USD"), eth = make("ETH-USD");
    live.set_demands({{btc, 1}, {eth, 1}}, {});
    CHECK(hub.last(hub::FeedStatusTopic{btc.id})->state == "live");
    for (int i = 0; i < 400 && live.silent_symbols().isEmpty(); ++i) spin(30);
    CHECK(live.silent_symbols() == QSet<QString>{"crypto:BTC-USD"});
    const auto b = hub.last(hub::FeedStatusTopic{btc.id});
    CHECK(b->state == "delayed");
    CHECK(b->message.contains("delivers nothing"));
    CHECK(hub.last(hub::FeedStatusTopic{eth.id})->state == "live");  // it delivered: stays streamed
    live.shutdown();
}
