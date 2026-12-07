// SPDX-License-Identifier: Apache-2.0
// SWA tests: history service and store. Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("coverage subtraction and range splitting", "[history]") {
    using history::Range;
    auto m = history::subtract({0, 100}, {{10, 20}, {15, 40}, {60, 70}});
    REQUIRE(m.size() == 3);
    CHECK(m[0] == Range{0, 10});
    CHECK(m[1] == Range{40, 60});
    CHECK(m[2] == Range{70, 100});
    CHECK(history::subtract({0, 100}, {{0, 100}}).isEmpty());
    auto s = history::split_range({0, 250}, 100);
    REQUIRE(s.size() == 3);
    CHECK(s[2] == Range{200, 250});
}


TEST_CASE("source selection follows design 6.4", "[history]") {
    bool clock = false;
    QString notice;
    CHECK(history::choose_source(Interval::M2, 30, true, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::M15, 60, true, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::M15, 300, true, clock, notice) == SourceInterval::M5);
    CHECK(history::choose_source(Interval::H4, 365, true, clock, notice) == SourceInterval::M5);
    CHECK_FALSE(clock);
    CHECK(history::choose_source(Interval::H4, 2000, true, clock, notice) == SourceInterval::H1);
    CHECK(clock);
    CHECK(history::choose_source(Interval::W1, 9000, true, clock, notice) == SourceInterval::D1);
}


TEST_CASE("session-anchored aggregation splits at segment boundaries", "[history]") {
    trading::time::TzDatabase db(SWA_TEST_TZDATA);
    auto si = market::builtin_sessions("US");
    trading::time::SessionCalendar cal(db.get("America/New_York").value(), si.regular);
    // 2026-07-01 09:30..10:14 EDT = 13:30..14:14 UTC, 45 one-minute bars.
    QVector<BarRec> src;
    for (int k = 0; k < 45; ++k) src.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 10 + k, 11 + k, 9 + k, 10.5 + k, 1));
    auto out = history::aggregate_intraday(src, 45, cal, false, nullptr);
    REQUIRE(out.size() == 1);
    CHECK(out[0].t == utc(2026, 7, 1, 13, 30));
    CHECK(out[0].o == 10);
    CHECK(out[0].c == Approx(54.5));
    CHECK(out[0].h == 55);
    CHECK(out[0].v == 45);
    // Premarket bars are dropped by the regular-session filter.
    QVector<BarRec> pre = {bar(utc(2026, 7, 1, 12, 0), 1, 1, 1, 1)};
    CHECK(history::filter_session(pre, cal).isEmpty());
}


TEST_CASE("weekly and monthly aggregation", "[history]") {
    QVector<BarRec> d;
    for (int k = 0; k < 10; ++k) d.push_back(bar(utc(2026, 6, 29) + k * 86400000LL, 100 + k, 101 + k, 99 + k, 100.5 + k, 10, 86400000));
    auto w = history::aggregate_calendar(d, true, nullptr);  // 2026-06-29 is a Monday
    REQUIRE(w.size() == 2);
    CHECK(w[0].o == 100);
    CHECK(w[0].c == Approx(106.5));
    auto m = history::aggregate_calendar(d, false, nullptr);
    REQUIRE(m.size() == 2);  // June and July
}


TEST_CASE("split adjustment divides prices and multiplies volume", "[history]") {
    QVector<BarRec> b = {bar(0, 100, 100, 100, 100, 10), bar(10, 50, 50, 50, 50, 20)};
    history::apply_splits(b, {{5, 2.0}});
    CHECK(b[0].c == 50);
    CHECK(b[0].v == 20);
    CHECK(b[1].c == 50);
}


TEST_CASE("store replaces provisional bars with final ones and never the reverse", "[store]") {
    TempStores s;
    Instrument in;
    in.code = "T";
    in.exchange = "US";
    const auto id = s.market->upsert_instrument(in);
    BarRec p = bar(1000, 1, 2, 0.5, 1.5);
    p.status = 1;
    s.market->write_bars(id, SourceInterval::M1, {p});
    BarRec f = bar(1000, 1, 3, 0.5, 2.5);
    f.status = 0;
    s.market->write_bars(id, SourceInterval::M1, {f});
    BarRec p2 = bar(1000, 9, 9, 9, 9);
    p2.status = 1;
    s.market->write_bars(id, SourceInterval::M1, {p2});
    auto bars = s.market->read_bars(id, SourceInterval::M1, 0, 10000);
    REQUIRE(bars.size() == 1);
    CHECK(bars[0].c == 2.5);
    CHECK(bars[0].status == 0);
    s.market->add_coverage(id, SourceInterval::M1, 0, 100, 0);
    s.market->add_coverage(id, SourceInterval::M1, 100, 200, 0);
    auto cov = s.market->coverage(id, SourceInterval::M1);
    REQUIRE(cov.size() == 1);
    CHECK(cov[0].to == 200);
}


TEST_CASE("reopening a chart is served from the store with zero requests", "[integration]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeEod final : eodhd::HttpTransport {
        int calls = 0;
        void get(const eodhd::HttpRequest& req, std::function<void(eodhd::HttpResponse)> done) override {
            const QUrl& url = req.url;
            ++calls;
            QUrlQuery q(url);
            const QDate from = QDate::fromString(q.queryItemValue("from"), Qt::ISODate);
            const QDate to = QDate::fromString(q.queryItemValue("to"), Qt::ISODate);
            QJsonArray arr;
            for (QDate d = from; d <= to; d = d.addDays(1)) {
                if (d.dayOfWeek() > 5) continue;
                arr.append(QJsonObject{{"date", d.toString(Qt::ISODate)}, {"open", 10}, {"high", 11}, {"low", 9}, {"close", 10.5},
                                       {"adjusted_close", 10.5}, {"volume", 1000}});
            }
            eodhd::HttpResponse r;
            r.status = 200;
            r.body = QJsonDocument(arr).toJson();
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    auto t = std::make_unique<FakeEod>();
    auto* tp = t.get();
    eodhd::RequestPlanner planner(hub, *s.market, std::move(t), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    app::EodhdHistoryProvider provider(client, cal);
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&provider);
        hist.open(key);
        for (int i = 0; i < 200 && tp->calls == 0; ++i) spin(20);
        spin(500);
        auto snap = hist.snapshot(key);
        REQUIRE(snap);
        CHECK(snap->bars.size() > 2000);  // ten years of weekdays
        CHECK(tp->calls == 1);            // one /eod request (1 call) covers the whole range
    }
    const int before = tp->calls;
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&provider);
        hist.open(key);
        spin(800);
        auto snap = hist.snapshot(key);
        REQUIRE(snap);
        CHECK(snap->bars.size() > 2000);
    }
    CHECK(tp->calls == before);  // served from the store: zero requests
}


TEST_CASE("a failed request leaves the range unfetched, so it is asked for again", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    ScriptedHistory src;
    QStringList failures;
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&src);
        QObject::connect(&hist, &history::HistoryService::fetch_failed, [&](SeriesKey, QString m) { failures << m; });
        hist.open(key);
        for (int i = 0; i < 100 && failures.isEmpty(); ++i) spin(20);
        CHECK(src.calls == 1);
        REQUIRE(failures.size() == 1);
        CHECK(failures[0].contains("no connection to EODHD"));
        CHECK(s.market->coverage(in.id, SourceInterval::D1).isEmpty());  // nothing recorded as fetched
    }
    src.status = 200;  // the connection works again
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&src);
        hist.open(key);
        for (int i = 0; i < 100 && (!hist.snapshot(key) || hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
        CHECK(src.calls == 2);
        REQUIRE(hist.snapshot(key));
        CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
    }
}


TEST_CASE("a symbol without 1-minute data is charted from 5-minute data", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    NoMinuteHistory src;
    history::HistoryService hist(*s.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey m5{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m5);
    for (int i = 0; i < 200 && (!hist.snapshot(m5) || hist.snapshot(m5)->bars.isEmpty()); ++i) spin(20);
    REQUIRE(src.asked.size() >= 2);
    CHECK(src.asked.front() == "1m");  // first try: 1-minute data, which comes back empty
    CHECK(src.asked.contains("5m"));    // then the 5-minute data
    REQUIRE(hist.snapshot(m5));
    CHECK_FALSE(hist.snapshot(m5)->bars.isEmpty());
    CHECK(hist.snapshot(m5)->source == "5m");
    CHECK(s.market->negative_has("no1m:" + in.symbol()));
    // 5-minute bars are what a 5-minute chart shows. (This fake source also sends bars at night and at
    // weekends, which are hidden as outside trading hours and counted in the notice.)
    CHECK_FALSE(hist.snapshot(m5)->notice.contains("showing"));
    CHECK(hist.snapshot(m5)->outside_hours > 0);
    // Remembered: a 15-minute chart goes straight to 5-minute data, and a 1-minute chart shows
    // the 5-minute bars as they are and says so.
    src.asked.clear();
    const SeriesKey m15{in.id, Interval::M15, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m15);
    for (int i = 0; i < 200 && (!hist.snapshot(m15) || hist.snapshot(m15)->bars.isEmpty()); ++i) spin(20);
    CHECK_FALSE(src.asked.contains("1m"));
    CHECK_FALSE(hist.snapshot(m15)->bars.isEmpty());
    const SeriesKey m1{in.id, Interval::M1, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m1);
    for (int i = 0; i < 200 && (!hist.snapshot(m1) || hist.snapshot(m1)->bars.isEmpty()); ++i) spin(20);
    CHECK_FALSE(src.asked.contains("1m"));
    REQUIRE(hist.snapshot(m1));
    CHECK(hist.snapshot(m1)->source == "5m");
    REQUIRE_FALSE(hist.snapshot(m1)->bars.isEmpty());
    const auto& b = hist.snapshot(m1)->bars.front();
    CHECK(b.t_end - b.t == 5 * 60000);  // whole 5-minute bars, never split into 1-minute ones
    CHECK(hist.snapshot(m1)->notice.contains("showing 5-minute bars"));
}


TEST_CASE("missing resolutions fall back along 1m, 5m, 1h and daily", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    // The source selection itself.
    bool clock = false;
    QString notice;
    using SI = SourceInterval;
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice) == SI::M1);
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice, history::source_bit(SI::M1)) == SI::M5);
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice, history::source_bit(SI::M1) | history::source_bit(SI::M5)) == SI::H1);
    CHECK(notice.contains("showing hourly bars"));
    notice.clear();
    CHECK(history::choose_source(Interval::H4, 365, true, clock, notice, history::source_bit(SI::M5)) == SI::H1);
    CHECK(notice.isEmpty());  // a 4-hour chart is still built from hourly bars
    CHECK(history::choose_source(Interval::H1, 365, true, clock, notice,
                                 history::source_bit(SI::M1) | history::source_bit(SI::M5) | history::source_bit(SI::H1)) == SI::D1);
    CHECK(notice.contains("showing daily bars"));
    // End to end: only hourly data, then only daily data.
    for (const bool hourly : {true, false}) {
        TempStores s2;
        market::MarketCalendar cal2(*s2.market, SWA_TEST_TZDATA);
        market::InstrumentMaster master2(*s2.market, "");
        Instrument in2 = in;
        in2.id = master2.ensure(in2);
        NoMinuteHistory src;
        src.none = hourly ? QStringList{"1m", "5m"} : QStringList{"1m", "5m", "1h"};
        history::HistoryService hist(*s2.market, cal2, master2, hub);
        hist.set_provider(&src);
        const SeriesKey m5{in2.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
        hist.open(m5);
        for (int i = 0; i < 300 && (!hist.snapshot(m5) || hist.snapshot(m5)->bars.isEmpty()); ++i) spin(20);
        REQUIRE(hist.snapshot(m5));
        CHECK(hist.snapshot(m5)->source == (hourly ? "1h" : "1d"));
        CHECK_FALSE(hist.snapshot(m5)->bars.isEmpty());
        CHECK(hist.snapshot(m5)->notice.contains(hourly ? "showing hourly bars" : "showing daily bars"));
        CHECK(src.asked.mid(0, hourly ? 3 : 4) == (hourly ? QStringList{"1m", "5m", "1h"} : QStringList{"1m", "5m", "1h", "1d"}));
    }
}


TEST_CASE("coverage with no bars at all (left by a failed request) is fetched again", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    s.market->add_coverage(in.id, SourceInterval::D1, now - 4000LL * 86400000LL, now - 2 * 86400000LL, 0);
    ScriptedHistory src;
    src.status = 200;
    history::HistoryService hist(*s.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 100 && (!hist.snapshot(key) || hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
    CHECK(src.calls >= 1);
    REQUIRE(hist.snapshot(key));
    CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
}


TEST_CASE("a series keeps a slot for every period of trading time: missing, not yet published, or quiet", "[history][gaps]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    s.market->negative_put("no1m:SYNTH.US", QDateTime::currentMSecsSinceEpoch() + 86400000LL);  // a 5-minute source
    // Monday 16 Nov 2026, regular hours 09:30-16:00 New York = 14:30-21:00 UTC.
    QVector<BarRec> bars;
    QVector<Millis> quiet;
    for (Millis t = utc_ms(2026, 11, 16, 14, 30); t < utc_ms(2026, 11, 16, 21); t += 300000) {
        if (t >= utc_ms(2026, 11, 16, 16) && t < utc_ms(2026, 11, 16, 16, 30)) continue;  // 11:00-11:30: no data
        if (t == utc_ms(2026, 11, 16, 17)) {
            quiet << t;  // 12:00: EODHD's empty row, nothing traded
            continue;
        }
        bars << bar(t, 10, 11, 9, 10.5, 100, 300000);
    }
    bars << bar(utc_ms(2026, 11, 16, 21), 10.5, 10.6, 10.4, 10.55, 5000, 300000);  // 16:00 closing auction
    bars << bar(utc_ms(2026, 11, 16, 11), 10, 10, 10, 10, 10, 300000);             // 06:00 pre-market
    bars << bar(utc_ms(2026, 11, 21, 15), 10, 10, 10, 10, 10, 300000);             // a Saturday: outside hours
    for (Millis t = utc_ms(2026, 11, 17, 14, 30); t < utc_ms(2026, 11, 17, 15); t += 300000) bars << bar(t, 11, 12, 10, 11.5, 100, 300000);
    std::sort(bars.begin(), bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
    s.market->write_bars(in.id, SourceInterval::M5, bars);
    s.market->write_no_trade(in.id, SourceInterval::M5, quiet);
    // EODHD's data is final up to Tuesday 00:00; after that it may still arrive.
    s.market->add_coverage(in.id, SourceInterval::M5, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), 0);
    s.market->add_coverage(in.id, SourceInterval::M5, utc_ms(2026, 11, 17, 0), QDateTime::currentMSecsSinceEpoch(), 1);
    history::HistoryService hist(*s.market, cal, master, hub);
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    const auto series = hist.build_now(key, utc_ms(2026, 11, 16, 0));
    REQUIRE(series);
    CHECK(series->source == "5m");
    // 11:00-11:30 keeps its six slots, marked missing.
    for (Millis t = utc_ms(2026, 11, 16, 16); t < utc_ms(2026, 11, 16, 16, 30); t += 300000) {
        const BarRec* h = bar_at(series, t);
        REQUIRE(h);
        CHECK(is_placeholder(*h));
        CHECK((h->status & kBarMissing));
        CHECK(std::isnan(h->c));
    }
    CHECK(series->missing_slots == 6);
    // The quiet slot is compressed like a closure: no bar and no placeholder.
    CHECK(bar_at(series, utc_ms(2026, 11, 16, 17)) == nullptr);
    // The closing auction is kept and labelled; pre-market is left out of a regular-hours chart; the
    // Saturday bar is outside trading hours and counted.
    REQUIRE(bar_at(series, utc_ms(2026, 11, 16, 21)));
    CHECK((bar_at(series, utc_ms(2026, 11, 16, 21))->status & kBarAuction));
    CHECK(bar_at(series, utc_ms(2026, 11, 16, 11)) == nullptr);
    CHECK(series->outside_hours == 1);
    CHECK(series->notice.contains("outside trading hours"));
    // Tuesday after 10:00: not yet published (EODHD's data there is not final).
    const BarRec* p = bar_at(series, utc_ms(2026, 11, 17, 15));
    REQUIRE(p);
    CHECK((p->status & kBarPending));
    CHECK(series->pending_slots > 0);
    // Placeholders go to indicators as missing bars.
    CHECK(history::HistoryService::to_ntf(*p, true).missing);
    CHECK_FALSE(history::HistoryService::to_ntf(*bar_at(series, utc_ms(2026, 11, 16, 14, 30)), true).missing);
}


TEST_CASE("1-minute data: a short quiet spell is compressed, a long hole is marked; partial bars are incomplete", "[history][gaps]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument coin;
    coin.code = "QUIET-USD";
    coin.exchange = "CC";
    coin.currency = "USD";
    coin.id = master.ensure(coin);
    QVector<BarRec> bars;
    for (Millis t = utc_ms(2026, 11, 16, 0); t < utc_ms(2026, 11, 16, 2); t += 60000) {
        if (t >= utc_ms(2026, 11, 16, 0, 30) && t < utc_ms(2026, 11, 16, 0, 40)) continue;  // 10 minutes: quiet
        if (t >= utc_ms(2026, 11, 16, 1, 0) && t < utc_ms(2026, 11, 16, 1, 20)) continue;   // 20 minutes: missing
        bars << bar(t, 100, 101, 99, 100.5);
    }
    s.market->write_bars(coin.id, SourceInterval::M1, bars);
    s.market->add_coverage(coin.id, SourceInterval::M1, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 16, 2), 0);
    history::HistoryService hist(*s.market, cal, master, hub);
    const auto m1 = hist.build_now(SeriesKey{coin.id, Interval::M1, SessionMode::Regular, AdjustMode::Raw, {}}, utc_ms(2026, 11, 16, 0));
    REQUIRE(m1);
    CHECK(bar_at(m1, utc_ms(2026, 11, 16, 0, 35)) == nullptr);  // compressed
    for (Millis t = utc_ms(2026, 11, 16, 1, 0); t < utc_ms(2026, 11, 16, 1, 20); t += 60000) {
        const BarRec* h = bar_at(m1, t);
        REQUIRE(h);
        CHECK((h->status & kBarMissing));
    }
    // 15-minute bars from 5-minute data: a missing 5-minute slot makes its bar incomplete; a slot
    // in which nothing traded does not.
    Instrument st;
    st.code = "PART";
    st.exchange = "US";
    st.currency = "USD";
    st.id = master.ensure(st);
    s.market->negative_put("no1m:PART.US", QDateTime::currentMSecsSinceEpoch() + 86400000LL);
    QVector<BarRec> b5;
    for (Millis t = utc_ms(2026, 11, 16, 14, 30); t < utc_ms(2026, 11, 16, 21); t += 300000) {
        if (t == utc_ms(2026, 11, 16, 15, 5) || t == utc_ms(2026, 11, 16, 15, 20)) continue;
        b5 << bar(t, 10, 11, 9, 10.5, 100, 300000);
    }
    s.market->write_bars(st.id, SourceInterval::M5, b5);
    s.market->write_no_trade(st.id, SourceInterval::M5, {utc_ms(2026, 11, 16, 15, 20)});
    s.market->add_coverage(st.id, SourceInterval::M5, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), 0);
    const auto m15 = hist.build_now(SeriesKey{st.id, Interval::M15, SessionMode::Regular, AdjustMode::Raw, {}}, utc_ms(2026, 11, 16, 0));
    REQUIRE(m15);
    REQUIRE(bar_at(m15, utc_ms(2026, 11, 16, 15, 0)));
    CHECK((bar_at(m15, utc_ms(2026, 11, 16, 15, 0))->status & kBarIncomplete));        // 10:05 New York missing
    REQUIRE(bar_at(m15, utc_ms(2026, 11, 16, 15, 15)));
    CHECK_FALSE((bar_at(m15, utc_ms(2026, 11, 16, 15, 15))->status & kBarIncomplete));  // 10:20 had no trades
    CHECK_FALSE((bar_at(m15, utc_ms(2026, 11, 16, 14, 30))->status & kBarIncomplete));
}


TEST_CASE("cache retention removes old intraday bars, their coverage and no-trade rows", "[store]") {
    TempStores s;
    const Millis now = QDateTime::currentMSecsSinceEpoch(), day = 86400000LL;
    s.market->write_bars(9, SourceInterval::M1, {bar(now - 500 * day, 1, 1, 1, 1), bar(now - 10 * day, 2, 2, 2, 2)});
    s.market->add_coverage(9, SourceInterval::M1, now - 501 * day, now - 499 * day, 0);
    s.market->write_no_trade(9, SourceInterval::M1, {now - 500 * day + 60000, now - 10 * day + 60000});
    s.market->prune(SourceInterval::M1, now - 400 * day);
    const auto left = s.market->read_bars(9, SourceInterval::M1, 0, std::numeric_limits<Millis>::max());
    REQUIRE(left.size() == 1);
    CHECK(left[0].c == 2);
    CHECK(s.market->coverage(9, SourceInterval::M1).isEmpty());  // fetched again if needed
    CHECK(s.market->read_no_trade(9, SourceInterval::M1, 0, std::numeric_limits<Millis>::max()).size() == 1);
}
