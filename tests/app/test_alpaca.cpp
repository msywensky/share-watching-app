// SPDX-License-Identifier: Apache-2.0
// Phase 2: Alpaca providers, MessagePack, scheduler rules, the registry, the Nasdaq symbol files and
// the split check. Every response here is synthetic, written from Alpaca's public documentation.
#include "test_support.hpp"

#include <QProcessEnvironment>
#include <QPushButton>

#include <limits>

using namespace swa;
using namespace swa_test;
namespace mp_ = swa::market::msgpack;

namespace {
template <class F>
void wait_for(F done, int ms = 4000) {
    wait_until(done, ms);
}
}  // namespace

// ================================================================ MessagePack
TEST_CASE("msgpack decodes what the writer encodes, timestamps included", "[alpaca][msgpack]") {
    mp_::Writer w;
    w.array(2);
    w.map(6).str("T").str("t").str("S").str("SYNA").str("p").number(123.25).str("s").integer(300);
    w.str("n").integer(-5).str("t").timestamp(1764237600, 123000000);
    w.map(3).str("c").array(2).str("@").str("I").str("ok").boolean(true).str("big").integer(5000000000LL);
    const auto r = mp_::decode(w.bytes());
    REQUIRE(r.value);
    CHECK(r.consumed == w.bytes().size());
    REQUIRE(r.value->is_array());
    REQUIRE(r.value->array.size() == 2);
    const auto& t = r.value->array[0];
    CHECK(t.find("T")->to_string() == "t");
    CHECK(t.find("S")->to_string() == "SYNA");
    CHECK(t.find("p")->to_double(0) == 123.25);
    CHECK(t.find("s")->to_int() == 300);
    CHECK(t.find("n")->to_int() == -5);
    CHECK(t.find("t")->to_millis() == 1764237600123LL);
    CHECK(t.find("missing") == nullptr);
    const auto& m = r.value->array[1];
    CHECK(m.find("c")->array.size() == 2);
    CHECK(m.find("ok")->b);
    CHECK(m.find("big")->to_int() == 5000000000LL);
    // RFC 3339 strings convert too (JSON frames and REST bodies).
    CHECK(mp_::rfc3339_millis("2025-11-27T10:00:00.5Z") == 1764237600500LL);
}

TEST_CASE("msgpack refuses truncated and too deeply nested input", "[alpaca][msgpack]") {
    mp_::Writer w;
    w.map(1).str("msg").str("authenticated");
    const QByteArray full = w.bytes();
    for (int n = 1; n < full.size(); ++n) CHECK_FALSE(mp_::decode(full.left(n)).value);
    QByteArray deep(mp_::kMaxDepth + 5, char(0x91));  // nested one-element arrays
    deep.append(char(0xc0));
    CHECK_FALSE(mp_::decode(deep).value);
}

// ================================================================ configuration and errors
TEST_CASE("the Basic plan never uses SIP; capacities follow the plan", "[alpaca][config]") {
    alpaca::Config c;
    c.plan = "basic";
    c.feed = "sip";
    CHECK(c.effective_feed() == "iex");
    CHECK(c.stock_symbol_capacity() == 30);
    CHECK(c.stream_url().endsWith("/v2/iex"));
    c.plan = "algo_trader_plus";
    CHECK(c.effective_feed() == "sip");
    CHECK(c.stock_symbol_capacity() < 0);
    c.key_id = "PKABC";
    CHECK(c.paper());
    c.key_id = "AKABC";
    CHECK_FALSE(c.paper());
    c.environment = "paper";
    CHECK(c.trading_host().contains("paper"));
    // The interactive reserve is set for the account's scheduler.
    CHECK(c.scheduler_rules().interactive_reserve > 0);
    // A failed or stalled request is retried twice, 100 ms apart.
    CHECK(c.scheduler_rules().max_retries == 2);
    CHECK(c.scheduler_rules().retry_base_ms == 100);
    CHECK_FALSE(c.scheduler_rules().retry_exponential);
}

TEST_CASE("Alpaca HTTP statuses and stream errors map to fetch errors", "[alpaca][errors]") {
    using market::FetchError;
    CHECK(alpaca::map_http(200, "{}") == FetchError::None);
    CHECK(alpaca::map_http(0, {}) == FetchError::Disconnected);
    CHECK(alpaca::map_http(401, R"({"message":"unauthorized"})") == FetchError::Auth);
    CHECK(alpaca::map_http(403, R"({"message":"subscription does not permit querying recent SIP data"})") == FetchError::NotEntitled);
    CHECK(alpaca::map_http(429, R"({"message":"too many requests"})") == FetchError::Pacing);
    CHECK(alpaca::map_http(400, R"({"message":"invalid symbol: ZZZZ!"})") == FetchError::UnknownSymbol);
    CHECK(alpaca::map_http(400, R"({"message":"invalid timeframe"})") == FetchError::Other);
    CHECK(alpaca::map_http(500, {}) == FetchError::Other);
    CHECK(alpaca::map_stream_error(402) == FetchError::Auth);
    CHECK(alpaca::map_stream_error(409) == FetchError::NotEntitled);
    CHECK(alpaca::map_stream_error(406) == FetchError::Pacing);
    QString msg;
    alpaca::map_http(401, R"({"message":"unauthorized"})", &msg);
    CHECK(msg.contains("401"));
}

TEST_CASE("the channels a demand subscribes", "[alpaca][live]") {
    using market::Channel;
    CHECK(alpaca::AlpacaLiveProvider::channel_names(market::Trades) == QStringList{"trades"});
    CHECK(alpaca::AlpacaLiveProvider::channel_names(market::Quotes) == QStringList{"quotes"});
    CHECK(alpaca::AlpacaLiveProvider::channel_names(market::SessionBar) == QStringList{"dailyBars"});
    CHECK(alpaca::AlpacaLiveProvider::channel_names(market::FinalBars) == (QStringList{"bars", "updatedBars"}));
    CHECK(alpaca::AlpacaLiveProvider::channel_names(std::uint8_t(market::Trades | market::Quotes)).size() == 2);
}

// ================================================================ parsers
TEST_CASE("bars parse in both shapes, keep the in-progress bar and stamp daily bars by the calendar", "[alpaca][parse]") {
    const QByteArray multi = R"({"bars":{"SYNA":[{"t":"2025-11-24T15:01:00Z","o":2,"h":3,"l":1,"c":2.5,"v":10},
        {"t":"2025-11-24T15:00:00Z","o":1,"h":2,"l":0.5,"c":1.5,"v":20}],"SYNB":[{"t":"2025-11-24T15:00:00Z","o":5,"h":6,"l":4,"c":5,"v":1}]},
        "next_page_token":"abc"})";
    const auto p = alpaca::parse_bars(multi, SourceInterval::M1, nullptr);
    REQUIRE(p.ok);
    CHECK(p.next_page == "abc");
    REQUIRE(p.bars.value("SYNA").size() == 2);
    CHECK(p.bars["SYNA"][0].t == utc(2025, 11, 24, 15, 0));  // sorted
    CHECK(p.bars["SYNA"][1].t_end == utc(2025, 11, 24, 15, 2));
    CHECK(p.bars.value("SYNB").size() == 1);
    const QByteArray single = R"({"symbol":"SYNA","bars":[{"t":"2025-11-24T05:00:00Z","o":1,"h":2,"l":1,"c":2,"v":5}],"next_page_token":null})";
    const auto d = alpaca::parse_bars(single, SourceInterval::D1, [](const QDate& day) { return QDateTime(day, QTime(14, 30), QTimeZone::UTC).toMSecsSinceEpoch(); });
    REQUIRE(d.bars.value("SYNA").size() == 1);
    CHECK(d.bars["SYNA"][0].t == utc(2025, 11, 24, 14, 30));
    CHECK(d.next_page.isEmpty());
    CHECK_FALSE(alpaca::parse_bars("not json", SourceInterval::M1, nullptr).ok);
}

TEST_CASE("snapshots: a zero bid or ask means no side, the previous close comes from prevDailyBar", "[alpaca][parse]") {
    const QByteArray body = R"({"SYNA":{"latestTrade":{"t":"2025-11-24T15:00:00Z","p":10.5,"s":100},
        "latestQuote":{"t":"2025-11-24T15:00:01Z","bp":0,"bs":0,"ap":10.6,"as":2},
        "dailyBar":{"t":"2025-11-24T05:00:00Z","o":10,"h":11,"l":9,"c":10.5,"v":1000},"prevDailyBar":{"c":9.75}}})";
    const auto s = alpaca::parse_snapshots(body);
    REQUIRE(s.size() == 1);
    CHECK(s[0].symbol == "SYNA");
    CHECK(s[0].last == 10.5);
    CHECK(std::isnan(s[0].bid));
    CHECK(s[0].ask == 10.6);
    CHECK(s[0].previous_close == 9.75);
    CHECK(s[0].volume == 1000);
}

TEST_CASE("the calendar marks weekdays it leaves out as closed", "[alpaca][parse]") {
    const QByteArray body = R"([{"date":"2025-11-26","open":"09:30","close":"16:00"},{"date":"2025-11-28","open":"09:30","close":"13:00"}])";
    const auto days = alpaca::parse_calendar(body, QDate(2025, 11, 26), QDate(2025, 11, 30));
    REQUIRE(days.size() == 3);  // Wed, Thu (holiday), Fri; the weekend is left alone
    CHECK(days[0].open_min == 570);
    CHECK(days[1].date == QDate(2025, 11, 27));
    CHECK(days[1].closed());
    CHECK(days[2].close_min == 780);
    CHECK(days[2].source == "alpaca");
    CHECK(alpaca::parse_calendar("[]", QDate(2025, 11, 26), QDate(2025, 11, 30)).isEmpty());
}

TEST_CASE("assets and splits parse", "[alpaca][parse]") {
    const auto assets = alpaca::parse_assets(R"([{"id":"a1","class":"us_equity","symbol":"SYNA","name":"Synthetic A","exchange":"NASDAQ","status":"active","tradable":true},
        {"id":"a2","class":"crypto","symbol":"BTC/USD","status":"active"},{"id":"a3","class":"us_equity","symbol":"OLD","status":"inactive"}])");
    REQUIRE(assets.size() == 1);
    CHECK(assets[0].tradable);
    CHECK(assets[0].exchange == "NASDAQ");
    const auto sp = alpaca::parse_splits(R"({"corporate_actions":{"forward_splits":[{"symbol":"SYNA","new_rate":4,"old_rate":1}],
        "reverse_splits":[{"symbol":"SYNB","new_rate":1,"old_rate":10}]},"next_page_token":"n2"})", "SYNA");
    REQUIRE(sp.ok);
    CHECK(sp.factor == 4.0);
    CHECK(sp.count == 1);
    CHECK(sp.next_page == "n2");
}

// ================================================================ scheduler and pager
TEST_CASE("raising a group moves its queued requests behind those already waiting at that priority", "[scheduler]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest&) { return http(200, "{}"); };
    market::RequestScheduler sched(std::move(t), market::SchedulerRules{});
    sched.hold(true);
    int done = 0;
    auto submit = [&](const QString& key, const QString& group, int priority) {
        market::RequestScheduler::Request r;
        r.dedupe = key;
        r.group = group;
        r.priority = priority;
        r.build = [key](const market::RequestScheduler::Request&) { return market::HttpRequest{QUrl("https://data.test/" + key)}; };
        sched.submit(std::move(r), [&](const market::HttpResponse&) { ++done; });
    };
    submit("a1", "a", market::PanelRefresh);
    submit("b1", "b", market::PanelRefresh);
    submit("a2", "a", market::Background);
    submit("c1", "c", market::Interactive);
    submit("", "", market::Background);
    sched.raise("a", market::Interactive);
    sched.raise("c", market::Background);  // never lowers one
    sched.raise("", market::Interactive);  // requests without a group belong to none
    spin(50);
    CHECK(sched.queued() == 5);
    CHECK(shared->count() == 0);
    sched.hold(false);
    wait_until([&] { return done == 5; }, 3000);
    QStringList order;
    for (const auto& r : shared->all()) order << r.url.path().mid(1);
    CHECK(order == QStringList{"c1", "a1", "a2", "b1", ""});
}

TEST_CASE("background requests leave the interactive reserve; a 429 pauses until the reset time", "[alpaca][scheduler]") {
    FakeHttp* fake = nullptr;
    auto t = std::make_unique<FakeHttp>();
    fake = t.get();
    auto shared = fake->shared;
    shared->handler = [](const market::HttpRequest&) { return http(200, "{}"); };
    market::SchedulerRules rules;
    rules.rate_per_minute = 1;  // no refill during the test
    rules.burst = 5;
    rules.max_in_flight = 50;
    rules.interactive_reserve = 0.2;  // 1 token of 5
    market::RequestScheduler sched(std::move(t), rules);
    int done = 0;
    auto submit = [&](int priority, const QString& key) {
        market::RequestScheduler::Request r;
        r.dedupe = key;
        r.priority = priority;
        r.build = [key](const market::RequestScheduler::Request&) {
            market::HttpRequest h;
            h.url = QUrl("https://data.test/" + key);
            return h;
        };
        sched.submit(std::move(r), [&](const market::HttpResponse&) { ++done; });
    };
    for (int i = 0; i < 6; ++i) submit(market::Background, QString("bg%1").arg(i));
    spin(100);
    CHECK(shared->count() == 4);  // the fifth token is the reserve
    submit(market::Interactive, "open-chart");
    spin(100);
    CHECK(shared->count() == 5);
    CHECK(shared->all().last().url.path() == "/open-chart");

    // 429 with X-RateLimit-Reset five seconds ahead.
    auto t2 = std::make_unique<FakeHttp>();
    auto s2 = t2->shared;
    const qint64 reset = QDateTime::currentMSecsSinceEpoch() / 1000 + 5;
    s2->handler = [reset](const market::HttpRequest&) {
        auto r = http(429, R"({"message":"too many requests"})");
        r.rate_limit_reset_s = reset;
        return r;
    };
    market::RequestScheduler s429(std::move(t2), market::SchedulerRules{});
    market::RequestScheduler::Request r;
    r.dedupe = "x";
    r.build = [](const market::RequestScheduler::Request&) { return market::HttpRequest{QUrl("https://data.test/x")}; };
    s429.submit(std::move(r), [](const market::HttpResponse&) {});
    wait_for([&] { return s429.paused_until() > 0; });
    const qint64 pause = s429.paused_until() - QDateTime::currentMSecsSinceEpoch();
    CHECK(pause > 2000);
    CHECK(pause <= 6000);
    // A reset an hour away is capped by max_pause_s.
    auto t3 = std::make_unique<FakeHttp>();
    auto s3 = t3->shared;
    s3->handler = [](const market::HttpRequest&) {
        auto r = http(429, {});
        r.rate_limit_reset_s = QDateTime::currentMSecsSinceEpoch() / 1000 + 3600;
        return r;
    };
    market::SchedulerRules capped;
    capped.max_pause_s = 30;
    market::RequestScheduler s3s(std::move(t3), capped);
    market::RequestScheduler::Request r3;
    r3.dedupe = "y";
    r3.build = [](const market::RequestScheduler::Request&) { return market::HttpRequest{QUrl("https://data.test/y")}; };
    s3s.submit(std::move(r3), [](const market::HttpResponse&) {});
    wait_for([&] { return s3s.paused_until() > 0; });
    CHECK(s3s.paused_until() - QDateTime::currentMSecsSinceEpoch() <= 30000);
}

TEST_CASE("Alpaca REST requests give up after 20 seconds", "[alpaca][pager]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    int seen = -1;
    shared->handler = [&](const market::HttpRequest& rq) {
        seen = rq.timeout_ms;
        return http(200, R"({"bars":{},"next_page_token":null})");
    };
    const alpaca::Config cfg = alpaca_test_config();
    market::RequestScheduler sched(std::move(t), cfg.scheduler_rules());
    alpaca::Pager pager(sched, cfg);
    bool done = false;
    pager.run(alpaca::Endpoint::Bars, QUrlQuery("symbols=SYNA&timeframe=1Min"), market::Interactive, "bars",
              [](const QByteArray&) { return QString(); }, [&](const market::HttpResponse&, int) { done = true; });
    wait_for([&] { return done; });
    CHECK(seen == 20000);
}

TEST_CASE("the pager follows next_page_token and stops on the last page", "[alpaca][pager]") {
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& rq) {
        const QUrlQuery q(rq.url);
        if (!q.hasQueryItem("page_token")) return http(200, R"({"bars":{"SYNA":[]},"next_page_token":"p2"})");
        if (q.queryItemValue("page_token") == "p2") return http(200, R"({"bars":{"SYNA":[]},"next_page_token":"p3"})");
        return http(200, R"({"bars":{"SYNA":[]},"next_page_token":null})");
    };
    const alpaca::Config cfg = alpaca_test_config();
    market::RequestScheduler sched(std::move(t), cfg.scheduler_rules());
    alpaca::Pager pager(sched, cfg);
    int pages = -1;
    QStringList tokens;
    pager.run(alpaca::Endpoint::Bars, QUrlQuery("symbols=SYNA&timeframe=1Min"), market::Interactive, "bars",
              [&](const QByteArray& body) {
                  const auto p = alpaca::parse_bars(body, SourceInterval::M1, nullptr);
                  return p.next_page;
              },
              [&](const market::HttpResponse&, int n) { pages = n; });
    wait_for([&] { return pages >= 0; });
    CHECK(pages == 3);
    REQUIRE(shared->count() == 3);
    const auto all = shared->all();
    CHECK(QUrlQuery(all[0].url).queryItemValue("limit") == "10000");
    CHECK(all[0].header("APCA-API-KEY-ID") == "PKTEST");
    // Unpaged endpoints get no limit or token, and go to the trading host.
    const QUrl u = pager.url(alpaca::Endpoint::Calendar, QUrlQuery("start=2025-11-01"));
    CHECK(u.host() == "trading.test");
    CHECK_FALSE(QUrlQuery(u).hasQueryItem("limit"));
}

// ================================================================ history provider
TEST_CASE("charts opened together share one multi-symbol bars request", "[alpaca][history]") {
    TempStores ts;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest& rq) {
        if (rq.url.path() != "/v2/stocks/bars") return http(404, {});
        return http(200, R"({"bars":{"SYNA":[{"t":"2025-11-24T15:00:00Z","o":1,"h":2,"l":0.5,"c":1.5,"v":10}],
            "SYNB":[{"t":"2025-11-24T15:00:00Z","o":5,"h":6,"l":4,"c":5.5,"v":10}]},"next_page_token":null})");
    };
    alpaca::AlpacaRest rest(alpaca_test_config(), std::move(t));
    alpaca::AlpacaHistoryProvider hist(rest, cal);
    QHash<QString, market::FetchResult> got;
    const Millis from = utc(2025, 11, 24, 14), to = utc(2025, 11, 24, 21);
    for (const char* s : {"SYNA", "SYNB", "SYNC"})
        hist.fetch(stock(0, s), SourceInterval::M1, from, to, market::Interactive, [&got, s](market::FetchResult r) { got.insert(s, r); });
    wait_for([&] { return got.size() == 3; });
    REQUIRE(got.size() == 3);
    CHECK(shared->count() == 1);
    CHECK(QUrlQuery(shared->all()[0].url).queryItemValue("symbols") == "SYNA,SYNB,SYNC");
    CHECK(QUrlQuery(shared->all()[0].url).queryItemValue("feed") == "sip");
    CHECK(QUrlQuery(shared->all()[0].url).queryItemValue("adjustment") == "split");
    CHECK(got["SYNA"].bars.size() == 1);
    CHECK(got["SYNB"].bars[0].c == 5.5);
    CHECK(got["SYNC"].error == market::FetchError::NoData);  // nothing traded: not an unknown symbol
}

TEST_CASE("Alpaca daily bars are asked for from midnight, where it stamps them", "[alpaca][history]") {
    TempStores ts;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    // As documented: only bars stamped at or after `start`, which is inclusive. Midnight in New York is 05:00 UTC in November.
    shared->handler = [](const market::HttpRequest& r) {
        const auto start = QDateTime::fromString(QUrlQuery(r.url).queryItemValue("start"), Qt::ISODate);
        QStringList bars;
        for (const char* day : {"2025-11-24", "2025-11-25"}) {
            const QString at = QString("%1T05:00:00Z").arg(day);
            if (QDateTime::fromString(at, Qt::ISODate) >= start) bars << QString(R"({"t":"%1","o":5,"h":6,"l":4,"c":5.5,"v":10})").arg(at);
        }
        return http(200, QString(R"({"bars":{"SYNA":[%1]},"next_page_token":null})").arg(bars.join(',')).toUtf8());
    };
    alpaca::AlpacaRest rest(alpaca_test_config(), std::move(t));
    alpaca::AlpacaHistoryProvider hist(rest, cal);
    auto days = [&](Millis from) {
        std::optional<market::FetchResult> r;
        hist.fetch(stock(0, "SYNA"), SourceInterval::D1, from, utc(2025, 11, 25, 22), market::Interactive, [&](market::FetchResult x) { r = x; });
        wait_for([&] { return r.has_value(); });
        REQUIRE(r);
        QVector<Millis> out;
        for (const auto& b : r->bars) out << b.t;
        return out;
    };
    const Millis monday = cal.daily_bar_time("US", QDate(2025, 11, 24)), tuesday = cal.daily_bar_time("US", QDate(2025, 11, 25));
    CHECK(days(monday) == QVector<Millis>{monday, tuesday});
    CHECK(days(monday + 60000) == QVector<Millis>{tuesday});
}

TEST_CASE("a 403 marks the feed not entitled and later fetches fail without a request", "[alpaca][history][entitlement]") {
    TempStores ts;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    auto t = std::make_unique<FakeHttp>();
    auto shared = t->shared;
    shared->handler = [](const market::HttpRequest&) { return http(403, R"({"message":"subscription does not permit querying recent SIP data"})"); };
    alpaca::AlpacaRest rest(alpaca_test_config(), std::move(t));
    alpaca::AlpacaHistoryProvider hist(rest, cal);
    QString changed;
    QObject::connect(&rest, &alpaca::AlpacaRest::entitlement_changed, &rest, [&](const QString& feed, const QString&) { changed = feed; });
    std::optional<market::FetchResult> first, second;
    hist.fetch(stock(0, "SYNA"), SourceInterval::M1, utc(2025, 11, 24), utc(2025, 11, 25), market::Interactive,
               [&](market::FetchResult r) { first = r; });
    wait_for([&] { return first.has_value() && !changed.isEmpty(); });
    REQUIRE(first);
    CHECK(first->error == market::FetchError::NotEntitled);
    CHECK(changed == "sip");
    CHECK(rest.not_entitled("sip"));
    const int n = shared->count();
    hist.fetch(stock(0, "SYNA"), SourceInterval::M1, utc(2025, 11, 24), utc(2025, 11, 25), market::Interactive,
               [&](market::FetchResult r) { second = r; });
    REQUIRE(second);
    CHECK(second->error == market::FetchError::NotEntitled);
    CHECK(shared->count() == n);
}

TEST_CASE("a feed change opens a new series", "[alpaca][history][entitlement]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*ts.market);
    Instrument in = stock(0, "SYNA");
    in.id = master.ensure(in);
    auto cfg = alpaca_test_config();
    alpaca::AlpacaRest sip_rest(cfg, std::make_unique<FakeHttp>());
    cfg.feed = "iex";
    alpaca::AlpacaRest iex_rest(cfg, std::make_unique<FakeHttp>());
    cfg.plan = "basic";
    cfg.feed = "sip";  // Basic: SIP is never used
    alpaca::AlpacaRest basic_rest(cfg, std::make_unique<FakeHttp>());
    alpaca::AlpacaHistoryProvider sip(sip_rest, cal), iex(iex_rest, cal), basic(basic_rest, cal);
    CHECK(basic.feed(in) == "iex");
    history::HistoryService hist(*ts.market, cal, master, hub);
    hist.set_provider(&sip);
    const auto a = hist.series_id(in, SourceInterval::M1);
    hist.set_provider(&iex);
    const auto b = hist.series_id(in, SourceInterval::M1);
    hist.set_provider(&basic);
    const auto c = hist.series_id(in, SourceInterval::M1);
    CHECK(a != b);
    CHECK(b == c);
}

// ================================================================ stream
namespace {
struct StreamRig {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal{*ts.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*ts.market};
    FakeAlpacaStream server;
    std::shared_ptr<FakeHttp::Shared> http_log;
    std::unique_ptr<alpaca::AlpacaRest> rest;
    std::unique_ptr<alpaca::AlpacaLiveProvider> live;
    QObject ctx;
    explicit StreamRig(const QString& plan = "algo_trader_plus") {
        auto t = std::make_unique<FakeHttp>();
        http_log = t->shared;
        http_log->handler = [](const market::HttpRequest& rq) {
            if (rq.url.path() == "/v2/stocks/snapshots") {
                QJsonObject o;
                for (const auto& s : QUrlQuery(rq.url).queryItemValue("symbols").split(','))
                    o.insert(s, QJsonObject{{"latestTrade", QJsonObject{{"p", 10.0}, {"s", 1}, {"t", "2025-11-24T15:00:00Z"}}},
                                            {"prevDailyBar", QJsonObject{{"c", 9.0}}}});
                return http(200, QJsonDocument(o).toJson(QJsonDocument::Compact));
            }
            return http(404, {});
        };
        auto cfg = alpaca_test_config(server.host());
        cfg.plan = plan;
        rest = std::make_unique<alpaca::AlpacaRest>(cfg, std::move(t));
        live = std::make_unique<alpaca::AlpacaLiveProvider>(*rest, hub, cal);
        live->set_reconnect_rules({50, 200, 2.0, 0, 0});
    }
    ~StreamRig() { live->stop(); }
    Instrument add(const QString& code) {
        Instrument in = stock(0, code);
        in.id = master.ensure(in);
        return in;
    }
    bool connected() { return wait_until([&] { return live->state() == "connected"; }, 5000); }
};
market::DemandDiff added(const Instrument& in, std::uint8_t channels, quint64 gen = 1) {
    market::DemandDiff d;
    d.added.push_back(market::LiveDemand{in, hub::WatchlistDemand, channels, false});
    d.generation = gen;
    return d;
}
}  // namespace

TEST_CASE("the stream authenticates, subscribes incrementally and publishes trades", "[alpaca][live][stream]") {
    StreamRig rig;
    const auto a = rig.add("SYNA");
    const auto b = rig.add("SYNB");
    QVector<hub::TradeEvent> trades;
    auto sub = rig.hub.subscribe(hub::TradeTopic{a.id}, &rig.ctx, [&](const hub::TradeEvent& e) { trades.push_back(e); }, hub::Throttle::ordered());
    QStringList states;
    auto fs = rig.hub.subscribe(hub::FeedStatusTopic{a.id}, &rig.ctx, [&](const hub::FeedStatus& f) { states << f.state; }, hub::Throttle::ordered());
    rig.live->start();
    REQUIRE(rig.connected());
    REQUIRE(rig.server.actions("auth").size() == 1);
    CHECK(rig.server.actions("auth")[0].find("key")->to_string() == "PKTEST");
    rig.live->apply(added(a, std::uint8_t(market::Trades | market::Quotes)));
    rig.live->apply(added(b, market::Trades));
    REQUIRE(wait_until([&] { return rig.server.subs.value("trades").size() == 2; }));
    CHECK(rig.server.subs.value("quotes") == QSet<QString>{"SYNA"});
    REQUIRE(wait_until([&] { return states.contains("live"); }));
    CHECK(rig.live->states().value(a.id) == market::SubState::Acknowledged);
    // A channel change sends only the difference.
    market::DemandDiff ch;
    ch.changed.push_back(market::LiveDemand{a, hub::WatchlistDemand, market::Trades, false});
    ch.generation = 1;
    rig.live->apply(ch);
    REQUIRE(wait_until([&] { return rig.server.subs.value("quotes").isEmpty(); }));
    REQUIRE(rig.server.actions("unsubscribe").size() == 1);
    CHECK(rig.server.subs.value("trades").size() == 2);
    // Trades for subscribed symbols reach the hub with provider and generation.
    rig.server.send_trade("SYNA", 12.5, utc(2025, 11, 24, 15, 0) + 250);
    REQUIRE(wait_until([&] { return !trades.isEmpty(); }));
    CHECK(trades[0].price == 12.5);
    CHECK(trades[0].time == utc(2025, 11, 24, 15, 0) + 250);
    CHECK(trades[0].provider == "alpaca");
    CHECK(trades[0].generation == 1);
    // Removal unsubscribes and shows the symbol as off.
    market::DemandDiff rm;
    rm.removed.push_back(b.id);
    rm.generation = 1;
    rig.live->apply(rm);
    REQUIRE(wait_until([&] { return !rig.server.subs.value("trades").contains("SYNB"); }));
}

TEST_CASE("after a dropped connection the stream reconnects and subscribes everything again", "[alpaca][live][stream]") {
    StreamRig rig;
    const auto a = rig.add("SYNA");
    QStringList states;
    auto fs = rig.hub.subscribe(hub::FeedStatusTopic{a.id}, &rig.ctx, [&](const hub::FeedStatus& f) { states << f.state; }, hub::Throttle::ordered());
    rig.live->start();
    REQUIRE(rig.connected());
    rig.live->apply(added(a, market::Trades));
    REQUIRE(wait_until([&] { return states.contains("live"); }));
    rig.server.subs.clear();
    rig.server.drop();
    REQUIRE(wait_until([&] { return states.contains("offline"); }));
    REQUIRE(wait_until([&] { return rig.server.connections == 2 && rig.server.subs.value("trades").contains("SYNA"); }, 5000));
    REQUIRE(wait_until([&] { return states.count("live") >= 2; }));
}

TEST_CASE("bars and corrections from the stream", "[alpaca][live][stream]") {
    StreamRig rig;
    const auto a = rig.add("SYNA");
    QVector<hub::LiveBar> bars;
    auto sub = rig.hub.subscribe(hub::LiveBarTopic{a.id}, &rig.ctx, [&](const hub::LiveBar& b) { bars.push_back(b); }, hub::Throttle::ordered());
    rig.live->start();
    REQUIRE(rig.connected());
    rig.live->apply(added(a, market::FinalBars));
    REQUIRE(wait_until([&] { return rig.server.subs.value("bars").contains("SYNA") && rig.server.subs.value("updatedBars").contains("SYNA"); }));
    const Millis m = utc(2025, 11, 24, 15, 0);
    rig.server.send_bar("b", "SYNA", m, 10);
    rig.server.send_bar("u", "SYNA", m, 10.25);
    {
        mp_::Writer w;  // a corrected trade inside the minute
        w.array(1).map(3).str("T").str("c").str("S").str("SYNA").str("t").timestamp(m / 1000 + 30);
        rig.server.send_raw(w.bytes());
    }
    REQUIRE(wait_until([&] { return bars.size() == 3; }));
    CHECK(bars[0].final);
    CHECK(bars[0].feed == "sip");
    CHECK(bars[0].bar.t == m);
    CHECK(bars[0].bar.t_end == m + 60000);
    CHECK(bars[1].bar.c == 10.25);
    CHECK(bars[2].refetch);
    CHECK(bars[2].bar.t == m);
}

TEST_CASE("a connection limit refusal moves the watchlist to snapshots", "[alpaca][live][stream]") {
    StreamRig rig;
    rig.server.refuse_code = 406;
    history::LiveBarBuilder builder(rig.hub, *rig.ts.market);
    QVector<Instrument> ins{rig.add("SYNA"), rig.add("SYNB")};
    app::LiveCoordinator coord(rig.hub, rig.master, builder, rig.live.get());
    std::vector<hub::Subscription> want;
    for (const auto& in : ins)
        want.push_back(rig.hub.subscribe(hub::TradeTopic{in.id}, &rig.ctx, [](const hub::TradeEvent&) {}, hub::Throttle::latest(1000),
                                         hub::WatchlistDemand));
    rig.live->start();
    REQUIRE(wait_until([&] { return rig.live->refused(); }, 5000));
    CHECK(rig.live->state() == "refused");
    CHECK(rig.live->capacity() == 0);
    // The stock stream's pool is empty (the option stream has a pool of its own since Phase 3).
    const auto pools = rig.live->pools();
    const auto stock = std::find_if(pools.begin(), pools.end(), [](const market::ResourcePool& p) { return p.id == "stock_symbols"; });
    REQUIRE(stock != pools.end());
    CHECK(stock->capacity == 0);
    spin(400);  // the coordinator re-allocates: nothing streams
    // A symbol may have had a snapshot before the refusal arrived and not be due yet: make it due.
    for (int priority = 0; priority < 8; ++priority) coord.rotator().set_target_age(priority, 0);
    rig.http_log->requests.clear();
    REQUIRE(wait_until([&] {
        coord.rotator().tick();
        return rig.http_log->count_path("/v2/stocks/snapshots") > 0;
    }));
    const auto rows = rig.hub.last(hub::LiveSymbolsTopic{});
    REQUIRE(rows);
    for (const auto& r : *rows) CHECK(r.state == "snapshot");
}

TEST_CASE("a rejected key is not retried", "[alpaca][live][stream]") {
    StreamRig rig;
    rig.server.expect_key = "SOMEONE-ELSE";
    rig.live->start();
    REQUIRE(wait_until([&] { return rig.live->refused(); }, 5000));
    spin(800);  // well past the test reconnect delays
    CHECK(rig.server.connections == 1);
    CHECK(rig.live->state() == "refused");
}

TEST_CASE("a daily-bar subscription gets its previous close from one snapshot call", "[alpaca][live][stream]") {
    StreamRig rig;
    const auto a = rig.add("SYNA");
    QVector<hub::SessionStats> stats;
    auto sub = rig.hub.subscribe(hub::SessionTopic{a.id}, &rig.ctx, [&](const hub::SessionStats& s) { stats.push_back(s); }, hub::Throttle::ordered());
    rig.live->start();
    REQUIRE(rig.connected());
    rig.live->apply(added(a, market::SessionBar));
    REQUIRE(wait_until([&] { return rig.http_log->count_path("/v2/stocks/snapshots") == 1 && !stats.isEmpty(); }));
    CHECK(stats[0].previous_close == 9.0);
    REQUIRE(wait_until([&] { return rig.server.subs.value("dailyBars").contains("SYNA"); }));
    rig.server.send_bar("d", "SYNA", utc(2025, 11, 24, 5), 11);
    REQUIRE(wait_until([&] { return stats.size() >= 2; }));
    CHECK(stats.last().last == 11);
    CHECK(stats.last().previous_close == 9.0);
    CHECK(stats.last().origin == hub::FieldOrigin::Stream);
    CHECK(stats.last().time == 0);  // no trade that sets the close streamed yet: unknown, never the clock
    CHECK(stats.last().as_of > 0);
    // After hours the daily bar's close is the regular close: its time is the trade that set it, not the clock.
    const Millis close_trade = utc(2025, 11, 24, 20, 59) + 59000;  // 15:59:59 New York
    rig.server.send_trade("SYNA", 11, close_trade, {"@"}, "C");
    rig.server.send_trade("SYNA", 11.5, utc(2025, 11, 24, 22, 0), {"@", "T"}, "C");  // 17:00, extended hours: not the session close
    rig.server.send_bar("d", "SYNA", utc(2025, 11, 24, 5), 11);
    REQUIRE(wait_until([&] { return stats.size() >= 3; }));
    CHECK(stats.last().time == close_trade);
    CHECK(stats.last().as_of > close_trade);
}

TEST_CASE("session figures without a known time never replace the last price", "[alpaca][sip][quotes]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(hub, cal);
    Instrument in = stock(9, "SYNA");
    quotes.watch(in);
    const Millis post = utc(2025, 11, 24, 22, 0);  // 17:00 New York
    hub::TradeEvent e;
    e.instrument = in.id;
    e.price = 11.5;
    e.last = 11.5;
    e.time = post;
    e.updates = hub::TradeUpdatesLast | hub::TradeUpdatesVolume;
    hub.publish(hub::TradeTopic{in.id}, e);
    spin(150);
    hub::SessionStats st;  // a streamed daily bar after hours: the regular close, with no trade time known
    st.instrument = in.id;
    st.last = 11;
    st.volume = 5000;
    st.as_of = post + 60000;
    hub.publish(hub::SessionTopic{in.id}, st);
    spin(50);
    REQUIRE(quotes.snapshot(in.id));
    CHECK(quotes.snapshot(in.id)->last == 11.5);
    CHECK(quotes.snapshot(in.id)->time == post);
    CHECK(quotes.snapshot(in.id)->volume == 5000);
}

// ================================================================ history service: stream and splits
namespace {
struct SplitHistory final : market::IHistoryProvider {
    double divisor{1.0};
    std::optional<double> factor;
    int fetches{0}, factor_calls{0};
    Millis last_from{0}, last_to{0};
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        ++fetches;
        last_from = from;
        last_to = to;
        market::FetchResult r;
        if (iv == SourceInterval::D1)
            for (Millis t = from; t < to; t += 86400000LL) r.bars.push_back(bar(t, 100 / divisor, 101 / divisor, 99 / divisor, 100 / divisor, 10, 86400000LL));
        done(std::move(r));
    }
    void split_factor(const Instrument&, const QDate&, const QDate&, std::function<void(std::optional<double>)> done) override {
        ++factor_calls;
        done(factor);
    }
};
struct SplitRig {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal{*ts.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*ts.market};
    SplitHistory src;
    history::HistoryService hist{*ts.market, cal, master, hub};
    Instrument in;
    qint64 sid{0};
    explicit SplitRig(bool two_bars = true) {
        in = stock(0, "SYNA");
        in.id = master.ensure(in);
        hist.set_provider(&src);
        sid = hist.series_id(in, SourceInterval::D1);
        const Millis d = (QDateTime::currentMSecsSinceEpoch() / 86400000LL - 3) * 86400000LL;
        QVector<BarRec> bars{bar(d, 100, 101, 99, 100, 10, 86400000LL)};
        if (two_bars) bars.push_front(bar(d - 86400000LL, 100, 101, 99, 100, 10, 86400000LL));
        ts.market->write_bars(sid, bars);
    }
    std::optional<bool> run() {
        std::optional<bool> out;
        hist.check_splits(in.id, [&](bool v) { out = v; });
        wait_until([&] { return out.has_value(); });
        return out;
    }
};
}  // namespace

TEST_CASE("a split is detected when two stored bars agree on the price factor", "[history][splits]") {
    SplitRig rig;
    rig.src.divisor = 4;  // a 4-for-1 split: the provider's adjusted closes are a quarter
    const auto r = rig.run();
    REQUIRE(r);
    CHECK(*r);
    CHECK(rig.src.factor_calls == 0);
    CHECK(rig.ts.market->bar_count(rig.sid) == 0);  // purged; loaded again when opened
}

TEST_CASE("a split check on a normal day changes nothing and runs at most once a day", "[history][splits]") {
    SplitRig rig;
    const auto r = rig.run();
    REQUIRE(r);
    CHECK_FALSE(*r);
    CHECK(rig.ts.market->bar_count(rig.sid) == 2);
    CHECK(rig.hist.split_probes() == 1);
    const auto again = rig.run();
    REQUIRE(again);
    CHECK_FALSE(*again);
    CHECK(rig.hist.split_probes() == 1);  // not asked again today
    CHECK(rig.src.fetches == 1);
}

TEST_CASE("a single differing bar needs corporate-action evidence before bars are cleared", "[history][splits]") {
    SECTION("no evidence: bars kept") {
        SplitRig rig(false);
        rig.src.divisor = 2;
        const auto r = rig.run();
        REQUIRE(r);
        CHECK_FALSE(*r);
        CHECK(rig.src.factor_calls == 1);
        CHECK(rig.ts.market->bar_count(rig.sid) == 1);
    }
    SECTION("corporate actions confirm: bars cleared") {
        SplitRig rig(false);
        rig.src.divisor = 2;
        rig.src.factor = 2.0;
        const auto r = rig.run();
        REQUIRE(r);
        CHECK(*r);
        CHECK(rig.ts.market->bar_count(rig.sid) == 0);
    }
}

TEST_CASE("streamed minutes of another feed are not stored; a correction fetches the minute again", "[history][live][alpaca]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*ts.market);
    Instrument in = stock(0, "SYNTH");
    in.id = master.ensure(in);
    RecordingHistory src;  // provider "test", feed "test"
    history::HistoryService hist(*ts.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey key{in.id, Interval::M1, SessionMode::Regular};
    hist.open(key);
    wait_for([&] {
        std::lock_guard l(src.mu);
        return !src.asked.isEmpty();
    });
    spin(300);
    const auto sid = hist.series_id(in, SourceInterval::M1, false);
    REQUIRE(sid);
    const auto before = ts.market->bar_count(sid);
    const Millis minute = (QDateTime::currentMSecsSinceEpoch() / 60000 - 3) * 60000;
    auto send = [&](const QString& feed, bool refetch = false) {
        hub::LiveBar lb;
        lb.instrument = in.id;
        lb.bar = bar(minute, 5, 6, 4, 5.5);
        lb.final = true;
        lb.closed = true;
        lb.provider = "test";
        lb.feed = feed;
        lb.refetch = refetch;
        hub.publish(hub::LiveBarTopic{in.id}, lb);
        spin(100);
        ts.market->writer().flush();
    };
    send("iex");  // another feed of the same provider: an overlay only
    CHECK(ts.market->bar_count(sid) == before);
    send("test");
    CHECK(ts.market->bar_count(sid) == before + 1);
    auto asked = [&] {
        std::lock_guard l(src.mu);
        return src.asked.size();
    };
    const auto n = asked();
    send({}, true);
    REQUIRE(wait_until([&] { return asked() > n; }));
    std::lock_guard l(src.mu);
    CHECK(src.asked.last().first <= minute);
    CHECK(src.asked.last().second >= minute + 60000);
}

// ================================================================ shared components
TEST_CASE("concurrent requests for the same key share one fetch", "[base][inflight]") {
    base::InflightMerger<QString, int> merger;
    std::function<void(int)> complete;
    int starts = 0;
    QVector<int> results;
    for (int i = 0; i < 3; ++i)
        merger.request("alpaca\x1fSYNA", [&](const int& r) { results.push_back(r); }, [&](std::function<void(int)> c) {
            ++starts;
            complete = c;
        });
    CHECK(starts == 1);
    CHECK(merger.merged() == 2);
    CHECK(merger.pending("alpaca\x1fSYNA"));
    complete(42);
    CHECK(results == QVector<int>{42, 42, 42});
    CHECK_FALSE(merger.pending("alpaca\x1fSYNA"));
}

TEST_CASE("the broker registry picks configured providers by rank and remembers the user's choice", "[market][registry]") {
    TempStores ts;
    market::BrokerRegistry reg;
    reg.add(demo::registry_entry());
    reg.add(alpaca::registry_entry());
    const auto* e = reg.entry("alpaca");
    REQUIRE(e);
    CHECK(e->provides(market::History));
    CHECK(e->provides(market::Live));
    CHECK(e->provides(market::Orders));  // from phase A0 (the router); the ticket's contract lookups use it from A2
    CHECK(reg.providing(market::Live).size() == 2);
    // Without keys Alpaca isn't configured: the demo is used.
    base::SecretStore::remove(reg.setting_name("alpaca", "key_id"));
    base::SecretStore::remove(reg.setting_name("alpaca", "secret"));
    base::SecretStore::set_environment_name(reg.setting_name("alpaca", "key_id"), "SWA_TEST_UNSET_KEY_ID");
    base::SecretStore::set_environment_name(reg.setting_name("alpaca", "secret"), "SWA_TEST_UNSET_SECRET");
    CHECK_FALSE(reg.configured("alpaca", *ts.user));
    CHECK(reg.selected(market::History, *ts.user) == "demo");
    // Saving keys (secrets go to the SecretStore, the rest to settings) makes Alpaca the default.
    market::BrokerSettings s;
    s.values = {{"key_id", "PKSYNTHETIC"}, {"secret", "synthetic-secret"}, {"plan", "basic"}, {"rate_limit", 150}};
    reg.save("alpaca", s, *ts.user);
    CHECK(ts.user->setting("broker_alpaca_rate_limit").toInt() == 150);
    CHECK(ts.user->setting("broker_alpaca_secret").toString().isEmpty());  // never in the database
    CHECK(reg.configured("alpaca", *ts.user));
    CHECK(reg.selected(market::Live, *ts.user) == "alpaca");
    const auto back = reg.settings("alpaca", *ts.user);
    CHECK(back.text("key_id") == "PKSYNTHETIC");
    CHECK(back.text("plan") == "basic");  // the default: read back, though not stored
    CHECK(alpaca::config_from(back.values).rate_per_minute == 150);
    CHECK(alpaca::config_from(back.values).effective_feed() == "iex");
    // An explicit "Use for" choice wins.
    market::BrokerRegistry::set_selected(market::Live, *ts.user, "demo");
    CHECK(reg.selected(market::Live, *ts.user) == "demo");
    CHECK(reg.selected(market::History, *ts.user) == "alpaca");
    market::BrokerRegistry::set_selected(market::Live, *ts.user, "");
    CHECK(reg.selected(market::Live, *ts.user) == "alpaca");
    base::SecretStore::remove(reg.setting_name("alpaca", "key_id"));
    base::SecretStore::remove(reg.setting_name("alpaca", "secret"));
}

TEST_CASE("secrets fall back to the environment and are reported as such", "[base][secrets]") {
    const QString name = "swa_test_env_secret";
    base::SecretStore::remove(name);
    qputenv("SWA_TEST_ENV_SECRET", "from-env");
    base::SecretStore::set_environment_name(name, "SWA_TEST_ENV_SECRET");
    QString source;
    CHECK(base::SecretStore::read(name, &source) == "from-env");
    CHECK(source == "environment");
    CHECK(base::SecretStore::read_stored(name).isEmpty());
    qunsetenv("SWA_TEST_ENV_SECRET");
    CHECK(base::SecretStore::read(name, &source).isEmpty());
    CHECK(source.isEmpty());
}

TEST_CASE("broker contracts are cached by broker and symbol, concurrent lookups merged", "[market][registry]") {
    TempStores ts;
    market::BrokerContractCache cache(*ts.user);
    int fetches = 0;
    std::function<void(std::optional<store::BrokerContractRow>)> complete;
    QVector<QString> got;
    for (int i = 0; i < 2; ++i)
        cache.resolve("alpaca", "SYNA", 3600000, [&](auto done) {
            ++fetches;
            complete = done;
        }, [&](std::optional<store::BrokerContractRow> r) { got.push_back(r ? r->ref : QString()); });
    CHECK(fetches == 1);
    CHECK(cache.merged() == 1);
    complete(store::BrokerContractRow{"alpaca", "SYNA", "asset-1", true, {}, 0});
    CHECK(got == QVector<QString>{"asset-1", "asset-1"});
    CHECK(cache.get("alpaca", "SYNA"));
    CHECK_FALSE(cache.get("ib", "SYNA"));
    // Fresh in the store: no fetch.
    cache.resolve("alpaca", "SYNA", 3600000, [&](auto) { ++fetches; }, [](auto) {});
    CHECK(fetches == 1);
}

TEST_CASE("the Nasdaq Trader symbol files parse; test issues are skipped", "[market][nasdaq]") {
    const QByteArray listed =
        "Symbol|Security Name|Market Category|Test Issue|Financial Status|Round Lot Size|ETF|NextShares\r\n"
        "SYNA|Synthetic A Inc. - Common Stock|Q|N|N|100|N|N\r\n"
        "SYNE|Synthetic ETF Trust|G|N|N|100|Y|N\r\n"
        "ZZZT|Test Issue Corp|Q|Y|N|100|N|N\r\n"
        "File Creation Time: 1124202517:01|||||||\r\n";
    const auto a = market::parse_nasdaq_listed(listed);
    REQUIRE(a.ok);
    CHECK(a.instruments.size() == 2);
    CHECK(a.skipped_test == 1);
    CHECK(a.instruments[0].code == "SYNA");
    CHECK(a.instruments[0].primary_exchange == "NASDAQ");
    CHECK(a.instruments[1].kind == InstrumentKind::Etf);
    const QByteArray other =
        "ACT Symbol|Security Name|Exchange|CQS Symbol|ETF|Round Lot Size|Test Issue|NASDAQ Symbol\n"
        "SYNB|Synthetic B Corp Common Stock|N|SYNB|N|100|N|SYNB\n"
        "SYNP|Synthetic Arca Fund|P|SYNP|Y|100|N|SYNP\n"
        "SYNT|Synthetic Test|N|SYNT|N|100|Y|SYNT\n"
        "File Creation Time: 1124202517:01|||||||\n";
    const auto b = market::parse_other_listed(other);
    REQUIRE(b.ok);
    REQUIRE(b.instruments.size() == 2);
    CHECK(b.instruments[0].primary_exchange == "NYSE");
    CHECK(b.instruments[1].primary_exchange == "NYSE Arca");
    CHECK(b.skipped_test == 1);
    CHECK_FALSE(market::parse_nasdaq_listed("garbage").ok);
}

TEST_CASE("the Nasdaq Trader symbol files are asked for as plain text and fill the master", "[market][nasdaq]") {
    auto http = std::make_unique<swa_test::FakeHttp>();
    auto shared = http->shared;
    shared->handler = [](const market::HttpRequest& rq) {
        market::HttpResponse r;
        // Like the real server: a request that only accepts JSON is refused.
        if (!rq.header("Accept").contains("text/plain") && !rq.header("Accept").contains("*/*")) {
            r.status = 406;
            return r;
        }
        r.status = 200;
        r.body = rq.url.toString().contains("nasdaqlisted")
                     ? "Symbol|Security Name|Market Category|Test Issue|Financial Status|Round Lot Size|ETF|NextShares\n"
                       "SYNA|Synthetic A Inc. - Common Stock|Q|N|N|100|N|N\n"
                       "File Creation Time: 1124202517:01|||||||\n"
                     : "ACT Symbol|Security Name|Exchange|CQS Symbol|ETF|Round Lot Size|Test Issue|NASDAQ Symbol\n"
                       "SYNB|Synthetic B Corp Common Stock|N|SYNB|N|100|N|SYNB\n"
                       "File Creation Time: 1124202517:01|||||||\n";
        return r;
    };
    market::NasdaqSymbolSource src(std::move(http));
    std::optional<QVector<Instrument>> got;
    src.refresh_master([&](QVector<Instrument> v) { got = std::move(v); });
    for (int i = 0; i < 100 && !got; ++i) swa_test::spin(20);
    REQUIRE(got);
    CHECK(got->size() == 2);
    REQUIRE(shared->count() == 2);
    for (const auto& rq : shared->all()) CHECK(rq.header("Accept").startsWith("text/plain"));
}

TEST_CASE("the status bar shows each broker's state, feed and lines", "[ui][brokers]") {
    hub::BrokerStatus st;
    st.state = "connected";
    st.feed = "sip";
    st.lines_used = 12;
    st.lines_capacity = 30;
    CHECK(ui::MainWindow::broker_status_text("Alpaca", st) == "Alpaca: connected · sip · 12/30");
    st.lines_capacity = -1;
    CHECK(ui::MainWindow::broker_status_text("Alpaca", st) == "Alpaca: connected · sip · 12 streaming");
}

TEST_CASE("Settings → Brokers is built from the registry and saves secrets to the SecretStore", "[ui][brokers]") {
    TempStores ts;
    market::BrokerRegistry reg;
    reg.add(demo::registry_entry());
    reg.add(alpaca::registry_entry());
    for (const char* k : {"key_id", "secret"}) {
        base::SecretStore::remove(reg.setting_name("alpaca", k));
        base::SecretStore::set_environment_name(reg.setting_name("alpaca", k), "SWA_TEST_UNSET_" + QString(k).toUpper());
    }
    ui::AppContext ctx;
    ctx.user = ts.user.get();
    ctx.brokers = &reg;
    ctx.history_provider = ctx.live_provider = "demo";
    int changed = 0;
    ctx.brokers_changed = [&] {
        ++changed;
        return QString();
    };
    ui::BrokersPage page(ctx);
    auto* key = qobject_cast<QLineEdit*>(page.field("alpaca", "key_id"));
    auto* secret = qobject_cast<QLineEdit*>(page.field("alpaca", "secret"));
    auto* plan = qobject_cast<QComboBox*>(page.field("alpaca", "plan"));
    REQUIRE(key);
    REQUIRE(secret);
    REQUIRE(plan);
    CHECK(secret->echoMode() == QLineEdit::Password);
    CHECK(page.test_button("alpaca"));
    REQUIRE(page.use_for(market::Live));
    CHECK(page.use_for(market::Live)->findData("alpaca") >= 0);
    key->setText("PKSYNTHETIC");
    secret->setText("synthetic-secret");
    plan->setCurrentIndex(plan->findData("algo_trader_plus"));
    const QString note = page.save();
    CHECK(changed == 1);
    CHECK(note.contains("restart"));  // the history provider changes after a restart
    CHECK(reg.configured("alpaca", *ts.user));
    CHECK(ts.user->setting("broker_alpaca_plan").toString() == "algo_trader_plus");
    CHECK(ts.user->setting("broker_alpaca_secret").toString().isEmpty());
    CHECK(base::SecretStore::read_stored(reg.setting_name("alpaca", "secret")) == "synthetic-secret");
    // Test connection without keys answers at once, without a request.
    ui::BrokersPage again(ctx);
    qobject_cast<QLineEdit*>(again.field("alpaca", "key_id"))->clear();
    for (const char* k : {"key_id", "secret"}) base::SecretStore::remove(reg.setting_name("alpaca", k));
    again.test_button("alpaca")->click();
    CHECK(again.test_result("alpaca")->text().contains("API key"));
}

// ================================================================ SIP trade conditions
TEST_CASE("SIP sale conditions decide what a trade updates, strictest rule first", "[alpaca][sip]") {
    using namespace swa::hub;
    const std::uint8_t all = TradeUpdatesAll;
    CHECK(market::sip_trade_flags('C', {"@"}) == all);
    CHECK(market::sip_trade_flags('A', {" "}) == all);
    CHECK(market::sip_trade_flags('C', {}) == all);
    CHECK(market::sip_trade_flags('C', {"@", "I"}) == TradeUpdatesVolume);  // odd lot: volume only
    CHECK(market::sip_trade_flags('A', {"B"}) == TradeUpdatesVolume);       // tapes A/B: average price trade
    CHECK(market::sip_trade_flags('C', {"B"}) == all);                      // tape C: bunched trade
    CHECK(market::sip_trade_flags('C', {"M"}) == 0);                        // official close: nothing
    CHECK(market::sip_trade_flags('C', {"Q"}) == 0);                        // official open: nothing
    // Extended hours: the minute bar and the last price, but not the session's prices.
    CHECK(market::sip_trade_flags('C', {"@", "T"}) == (TradeUpdatesLast | TradeUpdatesHighLow | TradeUpdatesVolume));
    // Derivatively priced: volume for the minute; the session's high/low, its open/close only if first.
    CHECK(market::sip_trade_flags('B', {" ", "4"}) == (TradeUpdatesVolume | TradeUpdatesSessionHighLow | TradeUpdatesSessionFirst));
    // Alpaca's own example: @, 4 and I on Nasdaq update only the volume.
    CHECK(market::sip_trade_flags('C', {"@", "4", "I"}) == TradeUpdatesVolume);
    // Corrected consolidated close: the session's prices, no volume.
    CHECK(market::sip_trade_flags('A', {"9"}) == (TradeUpdatesSessionLast | TradeUpdatesSessionHighLow));
    CHECK(market::sip_trade_flags('C', {"F", "Z"}) == (TradeUpdatesVolume | TradeUpdatesSessionHighLow | TradeUpdatesSessionFirst));
    CHECK(market::sip_trade_flags(QChar(), {"I"}) == TradeUpdatesVolume);  // no tape: the code's rule
}

TEST_CASE("live minute bars follow the SIP rules: odd lots add volume but move no price", "[alpaca][sip][live]") {
    TempStores ts;
    hub::DataHub hub;
    history::LiveBarBuilder builder(hub, *ts.market);
    const InstrumentId id = 7;
    builder.track(id);
    QObject ctx;
    QVector<hub::LiveBar> bars;
    auto sub = hub.subscribe(hub::LiveBarTopic{id}, &ctx, [&](const hub::LiveBar& b) { bars.push_back(b); }, hub::Throttle::ordered());
    const Millis m = utc(2025, 11, 24, 15, 0);
    auto trade = [&](Millis t, double price, double size, std::uint8_t updates) {
        hub::TradeEvent e;
        e.instrument = id;
        e.price = price;
        e.size = size;
        e.time = t;
        e.updates = updates;
        e.provider = "alpaca";
        hub.publish(hub::TradeTopic{id}, e);
    };
    trade(m + 1000, 100, 5, hub::TradeUpdatesVolume);  // an odd lot opens the minute: no bar yet
    spin(50);
    CHECK(bars.isEmpty());
    trade(m + 2000, 101, 200, hub::TradeUpdatesAll);
    trade(m + 3000, 150, 3, hub::TradeUpdatesVolume);  // an odd lot far above: high unchanged
    trade(m + 4000, 90, 100, hub::TradeUpdatesSessionHighLow | hub::TradeUpdatesVolume | hub::TradeUpdatesSessionFirst);
    trade(m + 5000, 999, 100000, 0);                   // official close: ignored entirely
    spin(50);
    REQUIRE_FALSE(bars.isEmpty());
    const BarRec b = bars.last().bar;
    CHECK(b.o == 101);
    CHECK(b.h == 101);
    CHECK(b.l == 101);
    CHECK(b.c == 101);
    CHECK(b.v == 308);  // 5 + 200 + 3 + 100
    // A minute with only odd lots makes no bar; the previous one closes with its own figures.
    trade(m + 61000, 120, 7, hub::TradeUpdatesVolume);
    spin(50);
    REQUIRE(bars.last().closed);
    CHECK(bars.last().bar.t == m);
    CHECK(bars.last().bar.c == 101);
}

TEST_CASE("the watchlist's last price moves only on trades that count", "[alpaca][sip][quotes]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(hub, cal);
    Instrument in = stock(9, "SYNA");
    quotes.watch(in);
    auto trade = [&](double price, std::uint8_t updates, double last) {
        hub::TradeEvent e;
        e.instrument = in.id;
        e.price = price;
        e.size = 10;
        e.time = QDateTime::currentMSecsSinceEpoch();
        e.updates = updates;
        e.last = last;
        hub.publish(hub::TradeTopic{in.id}, e);
        spin(150);  // past the display throttle
    };
    trade(100, hub::TradeUpdatesAll, 100);
    REQUIRE(quotes.snapshot(in.id));
    CHECK(quotes.snapshot(in.id)->last == 100);
    trade(140, hub::TradeUpdatesVolume, 100);  // odd lot: the qualifying last is carried
    CHECK(quotes.snapshot(in.id)->last == 100);
    trade(140, hub::TradeUpdatesVolume, kNaN);  // no qualifying price known yet: nothing changes
    CHECK(quotes.snapshot(in.id)->last == 100);
    trade(101, hub::TradeUpdatesAll, 101);
    CHECK(quotes.snapshot(in.id)->last == 101);
}

TEST_CASE("a print that doesn't count leaves the last price's time alone", "[alpaca][sip][quotes]") {
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    history::QuoteService quotes(hub, cal);
    Instrument in = stock(9, "SYNA");
    quotes.watch(in);
    auto trade = [&](Millis t, std::uint8_t updates) {
        hub::TradeEvent e;
        e.instrument = in.id;
        e.price = 100;
        e.size = 10;
        e.time = t;
        e.updates = updates;
        e.last = 100;
        hub.publish(hub::TradeTopic{in.id}, e);
        spin(150);
    };
    const Millis at_1959 = utc(2025, 11, 25, 0, 59);  // 19:59 New York, after hours
    trade(at_1959, hub::TradeUpdatesAll);
    trade(utc(2025, 11, 25, 1, 0) + 4, std::uint8_t{0});  // the official close ('M') at 20:00:00.004
    REQUIRE(quotes.snapshot(in.id));
    CHECK(quotes.snapshot(in.id)->time == at_1959);
    CHECK(cal.session_phase("US", quotes.snapshot(in.id)->time) == market::SessionPhase::AfterHours);
}

TEST_CASE("the stream tags trades with their SIP flags and carries the last price that counts", "[alpaca][sip][stream]") {
    StreamRig rig;
    const auto a = rig.add("SYNA");
    QVector<hub::TradeEvent> trades;
    auto sub = rig.hub.subscribe(hub::TradeTopic{a.id}, &rig.ctx, [&](const hub::TradeEvent& e) { trades.push_back(e); }, hub::Throttle::ordered());
    rig.live->start();
    REQUIRE(rig.connected());
    rig.live->apply(added(a, market::Trades));
    REQUIRE(wait_until([&] { return rig.server.subs.value("trades").contains("SYNA"); }));
    const Millis t = utc(2025, 11, 24, 15, 0);
    rig.server.send_trade("SYNA", 10.0, t, {"@"}, "C");
    rig.server.send_trade("SYNA", 10.9, t + 1, {"@", "I"}, "C", 7);
    rig.server.send_trade("SYNA", 10.5, t + 2, {"B"}, "A");
    REQUIRE(wait_until([&] { return trades.size() == 3; }));
    CHECK(trades[0].updates == hub::TradeUpdatesAll);
    CHECK(trades[0].last == 10.0);
    CHECK(trades[1].updates == hub::TradeUpdatesVolume);
    CHECK(trades[1].last == 10.0);  // the odd lot doesn't change the last price
    CHECK(trades[1].size == 7);
    CHECK(trades[2].updates == hub::TradeUpdatesVolume);  // tape A "B": average price trade
    CHECK(trades[2].last == 10.0);
}

TEST_CASE("a snapshot whose latest trade is an odd lot shows the latest minute bar's close", "[alpaca][sip][parse]") {
    const auto s = alpaca::parse_snapshots(R"({"SYNA":{"latestTrade":{"t":"2025-11-24T15:00:30Z","p":10.9,"s":3,"c":["@","I"],"z":"C"},
        "minuteBar":{"t":"2025-11-24T15:00:00Z","o":10,"h":10.2,"l":9.9,"c":10.1,"v":500},
        "dailyBar":{"o":9,"h":11,"l":8,"c":10.1,"v":9000},"prevDailyBar":{"c":9.5}},
        "SYNB":{"latestTrade":{"t":"2025-11-24T15:00:30Z","p":20.5,"s":100,"c":[" "],"z":"A"}}})");
    REQUIRE(s.size() == 2);
    const auto& a = s[0].symbol == "SYNA" ? s[0] : s[1];
    const auto& b = s[0].symbol == "SYNA" ? s[1] : s[0];
    CHECK(a.last == 10.1);
    CHECK(a.last_updates == hub::TradeUpdatesVolume);
    CHECK(b.last == 20.5);
    CHECK(b.last_size == 100);
    CHECK(a.last_time == utc(2025, 11, 24, 15, 0));  // the minute bar's time goes with its close
    CHECK(b.last_time == utc(2025, 11, 24, 15, 0) + 30000);
}

TEST_CASE("a snapshot whose latest trade is the official close keeps the after-hours price and time", "[alpaca][sip][parse]") {
    // Tape B 'M' (Market Center Official Close) at 20:00:00.004 New York: past the after-hours session.
    const auto s = alpaca::parse_snapshots(R"({"SYNA":{"latestTrade":{"t":"2025-11-25T01:00:00.004Z","p":10.0,"s":4000000,"c":[" ","M"],"z":"B"},
        "minuteBar":{"t":"2025-11-25T00:59:00Z","o":10.4,"h":10.5,"l":10.3,"c":10.4,"v":500},
        "dailyBar":{"t":"2025-11-24T05:00:00Z","o":9,"h":11,"l":8,"c":10.0,"v":9000},"prevDailyBar":{"c":9.5}}})");
    REQUIRE(s.size() == 1);
    CHECK(s[0].last == 10.4);
    CHECK(s[0].last_time == utc(2025, 11, 25, 0, 59));
    TempStores ts;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    CHECK(cal.session_phase("US", s[0].last_time) == market::SessionPhase::AfterHours);
}

TEST_CASE("the option stream subscribes contracts explicitly, publishes quotes and learns a symbol limit", "[alpaca][options][stream]") {
    StreamRig rig;
    auto opt = rig.master.resolve("SYNA261218C00010000");  // synthetic OCC symbol; the underlying is created first
    REQUIRE(opt);
    REQUIRE(opt->is_option());
    auto opt2 = rig.master.resolve("SYNA261218P00010000");
    REQUIRE(opt2);
    // The option stream has its own pool: 1,000 quote symbols on the OPRA plan.
    bool has_pool = false;
    for (const auto& p : rig.live->pools())
        if (p.id == "option_quotes") has_pool = p.capacity == 1000;
    CHECK(has_pool);
    QVector<hub::OptionTick> ticks;
    auto sub = rig.hub.subscribe(hub::OptionTickTopic{opt->id}, &rig.ctx, [&ticks](const hub::OptionTick& t) { ticks << t; });
    rig.live->start();
    market::DemandDiff d;
    d.added.push_back(market::LiveDemand{*opt, hub::ChainDemand, hub::QuotesChannel, true});
    d.generation = 1;
    rig.live->apply(d);
    REQUIRE(wait_until([&] { return rig.server.subs.value("quotes").contains(opt->code); }, 5000));
    REQUIRE(rig.server.clients.contains("/v1beta1/opra"));
    // Explicit symbols only: never the `*` wildcard for quotes.
    CHECK_FALSE(rig.server.subs.value("quotes").contains("*"));
    for (const auto& m : rig.server.actions("auth")) CHECK(m.find("key")->to_string() == "PKTEST");
    rig.server.target = "/v1beta1/opra";
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    rig.server.send_option_quote(opt->code, 1.10, 1.20, t);
    REQUIRE(wait_until([&] {
        for (const auto& x : ticks)
            if (x.bid.valid() && x.bid.origin == hub::FieldOrigin::Stream) return true;
        return false;
    }, 5000));
    const auto last = std::find_if(ticks.rbegin(), ticks.rend(), [](const hub::OptionTick& x) { return x.bid.valid(); });
    CHECK(last->bid.value == Catch::Approx(1.10));
    CHECK(last->ask.value == Catch::Approx(1.20));
    // The greeks cross-check is diagnostics traffic: skipped while the REST scheduler has other work.
    auto& sch = rig.rest->scheduler();
    sch.hold(true);
    rig.live->options().cross_check();  // runs (and queues its one request)
    CHECK(rig.live->options().cross_checks() == 1);
    spin(20);  // the request reaches the scheduler's queue
    rig.live->options().cross_check();  // the scheduler has queued work: skipped
    CHECK(rig.live->options().cross_checks() == 1);
    CHECK(rig.live->options().cross_checks_skipped() == 1);
    sch.hold(false);
    REQUIRE(wait_until([&] { return rig.http_log->count_path("/v1beta1/options/snapshots") == 1 && sch.queued() == 0 && sch.in_flight() == 0; }));
    // A symbol limit (405) lowers the capacity to what is subscribed.
    market::DemandDiff d2;
    d2.added.push_back(market::LiveDemand{*opt2, hub::ChainDemand, hub::QuotesChannel, true});
    d2.generation = 1;
    rig.live->apply(d2);
    REQUIRE(wait_until([&] { return rig.server.subs.value("quotes").contains(opt2->code); }, 5000));
    rig.server.send_control("error", "symbol limit exceeded", 405);
    REQUIRE(wait_until([&] {
        for (const auto& p : rig.live->pools())
            if (p.id == "option_quotes" && p.capacity < 1000) return true;
        return false;
    }, 5000));
    for (const auto& p : rig.live->pools())
        if (p.id == "option_quotes") CHECK(p.capacity == 2);
    // Stock and option streams are separate connections.
    CHECK(rig.live->options().owns(opt->id));
}

TEST_CASE("an option quote and trade within one throttle window both reach the chain", "[alpaca][options][stream]") {
    StreamRig rig;
    auto opt = rig.master.resolve("SYNA261218C00010000");  // synthetic OCC symbol
    REQUIRE(opt);
    // The chain's subscription keeps only the newest payload per 100 ms.
    QVector<hub::OptionTick> ticks;
    auto sub = rig.hub.subscribe(hub::OptionTickTopic{opt->id}, &rig.ctx, [&ticks](const hub::OptionTick& t) { ticks << t; },
                                 hub::Throttle::latest(100));
    rig.live->start();
    market::DemandDiff d;
    d.added.push_back(market::LiveDemand{*opt, hub::ChainDemand, std::uint8_t(hub::QuotesChannel | hub::TradesChannel), true});
    d.generation = 1;
    rig.live->apply(d);
    REQUIRE(wait_until([&] { return rig.server.subs.value("trades").contains(opt->code); }, 5000));
    rig.server.target = "/v1beta1/opra";
    const Millis t = QDateTime::currentMSecsSinceEpoch();
    rig.server.send_option_quote(opt->code, 1.10, 1.20, t);
    rig.server.send_trade(opt->code, 1.15, t + 1);
    REQUIRE(wait_until([&] { return !ticks.isEmpty() && ticks.back().last.valid(); }, 5000));
    // The newest payload carries the quote's fields as well as the trade's.
    const auto& last = ticks.back();
    CHECK(last.last.value == Catch::Approx(1.15));
    REQUIRE(last.bid.valid());
    CHECK(last.bid.value == Catch::Approx(1.10));
    CHECK(last.ask.value == Catch::Approx(1.20));
    CHECK(last.bid.origin == hub::FieldOrigin::Stream);
    CHECK(last.instrument == opt->id);
    CHECK(last.provider == "alpaca");
    CHECK_FALSE(last.snapshot);
    // A later quote keeps the last price.
    rig.server.send_option_quote(opt->code, 1.12, 1.22, t + 2);
    REQUIRE(wait_until([&] { return ticks.back().bid.value == Catch::Approx(1.12); }, 5000));
    CHECK(ticks.back().last.value == Catch::Approx(1.15));
}
