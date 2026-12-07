// SPDX-License-Identifier: Apache-2.0
// SWA tests: live and delayed data. Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("switching a symbol to Delayed in Live symbols gives it no stream slot, only the delayed feed", "[live]") {
    TempStores s;
    hub::DataHub hub;
    market::InstrumentMaster master(*s.market, "");
    history::LiveBarBuilder builder(hub, *s.market);
    struct FakeLive final : market::ILiveProvider {
        QVector<QPair<Instrument, int>> last;
        void set_demands(const QVector<QPair<Instrument, int>>& i, const QVector<QPair<QString, int>>&) override { last = i; }
    } provider;
    app::LiveCoordinator coordinator(hub, master, builder, &provider);
    Instrument btc;
    btc.code = "BTC-USD";
    btc.exchange = "CC";
    btc.currency = "USD";
    btc.id = master.ensure(btc);
    QObject chart, watchlist;
    chart.setProperty("swaLiveUser", "Chart: BTC-USD.CC - 5m");
    watchlist.setProperty("swaLiveUser", "Watchlist");
    auto d1 = hub.subscribe(hub::TradeTopic{btc.id}, &chart, [](const hub::TradeEvent&) {}, hub::Throttle::none(), hub::ChartDemand);
    auto d2 = hub.subscribe(hub::TradeTopic{btc.id}, &watchlist, [](const hub::TradeEvent&) {}, hub::Throttle::none(), hub::WatchlistDemand);
    QVector<hub::LiveSymbol> rows;
    auto rows_sub = hub.subscribe(hub::LiveSymbolsTopic{}, &chart, [&](const QVector<hub::LiveSymbol>& r) { rows = r; });
    hub::FeedStatus feed;
    auto feed_sub = hub.subscribe(hub::FeedStatusTopic{btc.id}, &chart, [&](const hub::FeedStatus& f) { feed = f; });
    spin(400);
    REQUIRE(provider.last.size() == 1);
    CHECK(provider.last[0].first.id == btc.id);
    CHECK(provider.last[0].second == hub::ChartDemand);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].name == "BTC-USD.CC");
    CHECK(rows[0].users == QStringList{"Chart: BTC-USD.CC - 5m", "Watchlist"});
    CHECK_FALSE(rows[0].muted);
    // Switched to Delayed: still fed, but only as a delayed (polled) symbol, never a stream slot.
    hub.publish(hub::LiveMutedTopic{}, QStringList{"BTC-USD.CC"});
    spin(400);
    REQUIRE(provider.last.size() == 1);
    CHECK(provider.last[0].second == hub::DelayedDemand);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].muted);
    CHECK(rows[0].users.size() == 2);
    // Nothing wants it any more: still listed, so it can be switched back on.
    d1.reset();
    d2.reset();
    spin(400);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].muted);
    CHECK(rows[0].users.isEmpty());
    CHECK(rows[0].instrument == btc.id);
    hub.publish(hub::LiveMutedTopic{}, QStringList{});
    spin(400);
    CHECK(rows.isEmpty());
}


TEST_CASE("a chart window's Live toggle switches it to the delayed feed and is saved", "[ui][live]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const QString key = QString::number(in.id);
    ui::ChartWindow w(ctx, "chart-live");
    w.set_instrument(in);
    w.set_interval(Interval::M5);
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
    CHECK(hub.demand_users("trade", key) == QStringList{"Chart: SYNTH.US - 5m"});
    w.set_live(false);
    CHECK(hub.demand_priority("trade", key) == hub::DelayedDemand);  // delayed quotes, the stream slot is free
    CHECK(w.state()["live"].toBool() == false);
    {
        ui::ChartWindow w2(ctx, "chart-live-2");
        w2.restore(w.state());
        CHECK_FALSE(w2.live());
        CHECK(hub.demand_priority("trade", key) == hub::DelayedDemand);
    }
    w.set_live(true);
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
    // Switched to Delayed in the Live symbols panel: the window keeps its own toggle on but asks for delayed quotes.
    hub.publish(hub::LiveMutedTopic{}, QStringList{"SYNTH.US"});
    spin(50);
    CHECK(w.live());
    CHECK_FALSE(w.live_effective());
    CHECK(hub.demand_priority("trade", key) == hub::DelayedDemand);
    hub.publish(hub::LiveMutedTopic{}, QStringList{});
    spin(50);
    CHECK(w.live_effective());
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
}


TEST_CASE("delayed snapshots become 1-minute bars", "[live][delayed]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    history::DelayedBarBuilder builder(hub, *s.market, cal);
    QVector<hub::LiveBar> published;
    auto sub = hub.subscribe_direct(hub::LiveBarTopic{7}, [&](const hub::LiveBar& lb) { published << lb; });
    using S = history::DelayedBarBuilder::Snapshot;
    // Monday 16 Nov 2026: New York opens 14:30 UTC. A first snapshot a minute after the open is
    // the whole session so far.
    auto b1 = builder.add(7, "US", S{utc_ms(2026, 11, 16, 14, 31), 100, 100.5, 99.5, 100.2, 5000});
    REQUIRE(b1);
    CHECK(b1->t == utc_ms(2026, 11, 16, 14, 30));
    CHECK(b1->o == 100);
    CHECK(b1->h == 100.5);
    CHECK(b1->l == 99.5);
    CHECK(b1->v == 5000);
    CHECK((b1->status & kBarDelayed));
    CHECK((b1->status & kBarProvisional));
    // The next snapshot: the price moved from 100.2 to 101 and a new session high of 101.4 was made.
    auto b2 = builder.add(7, "US", S{utc_ms(2026, 11, 16, 14, 32), 100, 101.4, 99.5, 101, 7500});
    REQUIRE(b2);
    CHECK(b2->t == utc_ms(2026, 11, 16, 14, 31));  // covers 14:31-14:32
    CHECK(b2->o == 100.2);
    CHECK(b2->c == 101);
    CHECK(b2->h == 101.4);
    CHECK(b2->l == 100.2);
    CHECK(b2->v == 2500);  // the change in session volume
    // An unchanged quote makes nothing.
    CHECK_FALSE(builder.add(7, "US", S{utc_ms(2026, 11, 16, 14, 32), 100, 101.4, 99.5, 101, 7500}));
    // Each snapshot is also published as the session so far, and the bars are stored.
    REQUIRE(published.size() >= 4);
    CHECK(published[0].session);
    CHECK(published[0].bar.o == 100);
    CHECK_FALSE(published[1].session);
    const auto stored = s.market->read_bars(7, SourceInterval::M1, 0, std::numeric_limits<Millis>::max());
    REQUIRE(stored.size() == 2);
    CHECK((stored[1].status & kBarDelayed));
    // Crypto: a first snapshot mid-session is one price; its volume (a rolling 24 hours) is never used.
    auto c1 = builder.add(8, "CC", S{utc_ms(2026, 11, 16, 12, 0), 59000, 60000, 58000, 59500, 1e9});
    REQUIRE(c1);
    CHECK(c1->o == 59500);
    CHECK(c1->h == 59500);
    CHECK(std::isnan(c1->v));
    auto c2 = builder.add(8, "CC", S{utc_ms(2026, 11, 16, 12, 1), 59000, 60000, 58000, 59600, 0.9e9});
    REQUIRE(c2);
    CHECK(c2->o == 59500);
    CHECK(c2->c == 59600);
    CHECK(std::isnan(c2->v));
}


TEST_CASE("a delayed session snapshot sets today's daily bar", "[live][delayed]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    history::HistoryService hist(*s.market, cal, master, hub);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    spin(100);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    hub::LiveBar lb;
    lb.instrument = in.id;
    lb.session = true;
    lb.bar.t = now;
    lb.bar.t_end = now + 60000;
    lb.bar.o = 100;
    lb.bar.h = 104;
    lb.bar.l = 98;
    lb.bar.c = 103;
    lb.bar.v = 123456;
    lb.bar.status = kBarProvisional | kBarDelayed;
    hub.publish(hub::LiveBarTopic{in.id}, lb);
    spin(50);
    const auto snap = hist.snapshot(key);
    REQUIRE(snap);
    REQUIRE(snap->tail.size() == 1);
    const BarRec& day = snap->tail.front();
    CHECK(day.t == cal.daily_bar_time("US", cal.trading_date("US", now)));
    CHECK(day.o == 100);
    CHECK(day.h == 104);
    CHECK(day.l == 98);
    CHECK(day.c == 103);
    CHECK(day.v == 123456);
    CHECK((day.status & kBarDelayed));
    CHECK(hist.session_so_far(in.id).valid);
    CHECK(hist.session_so_far(in.id).last == 103);
}


TEST_CASE("a chart's unpublished gap asks for delayed snapshots even when the symbol streams", "[live][delayed]") {
    TempStores s;
    hub::DataHub hub;
    market::InstrumentMaster master(*s.market, "");
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    history::LiveBarBuilder builder(hub, *s.market);
    struct FakeLive final : market::ILiveProvider {
        QVector<QPair<Instrument, int>> last;
        QVector<QPair<Instrument, int>> gap;
        void set_demands(const QVector<QPair<Instrument, int>>& i, const QVector<QPair<QString, int>>&) override { last = i; }
        void set_gap_fill(const QVector<QPair<Instrument, int>>& g) override { gap = g; }
    } provider;
    app::LiveCoordinator coordinator(hub, master, builder, &provider);
    Instrument btc;
    btc.code = "BTC-USD";
    btc.exchange = "CC";
    btc.currency = "USD";
    btc.id = master.ensure(btc);
    QObject chart;
    chart.setProperty("swaLiveUser", "Chart: BTC-USD.CC - 5m");
    QVector<hub::LiveSymbol> rows;
    auto rows_sub = hub.subscribe(hub::LiveSymbolsTopic{}, &chart, [&](const QVector<hub::LiveSymbol>& r) { rows = r; });
    auto live = hub.subscribe(hub::TradeTopic{btc.id}, &chart, [](const hub::TradeEvent&) {}, hub::Throttle::none(), hub::ChartDemand);
    auto gap = hub.subscribe(hub::GapTopic{btc.id, 15}, &chart, [](const hub::QuoteSnapshot&) {}, hub::Throttle::none(), hub::GapFillDemand);
    QObject chart2;
    auto gap5 = hub.subscribe(hub::GapTopic{btc.id, 5}, &chart2, [](const hub::QuoteSnapshot&) {}, hub::Throttle::none(), hub::GapFillDemand);
    spin(400);
    REQUIRE(provider.last.size() == 1);
    CHECK(provider.last[0].second == hub::ChartDemand);  // still streamed: the gap does not change that
    REQUIRE(provider.gap.size() == 1);
    CHECK(provider.gap[0].first.id == btc.id);
    CHECK(provider.gap[0].second == 5);  // two charts with gaps: the smaller interval
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].users == QStringList{"Chart: BTC-USD.CC - 5m"});  // the gap request is not a live user
    gap.reset();
    gap5.reset();
    spin(400);
    CHECK(provider.gap.isEmpty());
    // A gap snapshot for a streamed symbol publishes the session so far but makes no bars.
    history::DelayedBarBuilder delayed(hub, *s.market, cal);
    QVector<hub::LiveBar> published;
    auto lb = hub.subscribe_direct(hub::LiveBarTopic{btc.id}, [&](const hub::LiveBar& b) { published << b; });
    CHECK_FALSE(delayed.add(btc.id, "CC", {utc_ms(2026, 11, 16, 12, 0), 59000, 60000, 58000, 59500, 1e9}, false));
    REQUIRE(published.size() == 1);
    CHECK(published[0].session);
    CHECK(s.market->read_bars(btc.id, SourceInterval::M1, 0, std::numeric_limits<Millis>::max()).isEmpty());
}


TEST_CASE("snapshots are polled 1 s after each bar should be there; the US bulk quote only when cheaper", "[live][delayed]") {
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    using P = app::EodhdLiveProvider;
    // Delayed symbols: each minute at :01.
    CHECK(P::next_poll_time(&cal, "SIP.BR", 60000, false, utc_ms(2026, 11, 16, 12, 2) + 30000) == utc_ms(2026, 11, 16, 12, 3) + 1000);
    // A 5-minute chart's gap: 1 s after each 5-minute bar.
    CHECK(P::next_poll_time(&cal, "BTC-USD.CC", 300000, true, utc_ms(2026, 11, 16, 12, 2) + 30000) == utc_ms(2026, 11, 16, 12, 5) + 1000);
    CHECK(P::next_poll_time(&cal, "BTC-USD.CC", 300000, true, utc_ms(2026, 11, 16, 12, 5) + 1000) == utc_ms(2026, 11, 16, 12, 10) + 1000);
    // US hourly bars run from the 09:30 New York open (14:30 UTC): they end at :30.
    CHECK(P::next_poll_time(&cal, "AAPL.US", 3600000, true, utc_ms(2026, 11, 16, 14, 37)) == utc_ms(2026, 11, 16, 15, 30) + 1000);
    // ...and the session's last bar ends at the close.
    CHECK(P::next_poll_time(&cal, "AAPL.US", 3600000, true, utc_ms(2026, 11, 16, 20, 40)) == utc_ms(2026, 11, 16, 21, 0) + 1000);
    // EODHD charges 1 call per symbol however they are grouped; ex=US costs 100 for every US share.
    CHECK_FALSE(P::use_us_bulk(50));
    CHECK_FALSE(P::use_us_bulk(100));
    CHECK(P::use_us_bulk(101));
}


TEST_CASE("delayed quotes are polled only while the market trades and just after it closes", "[live][delayed]") {
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    using P = app::EodhdLiveProvider;
    CHECK(P::should_poll(&cal, "AAPL.US", utc_ms(2026, 11, 16, 15)));            // Monday 10:00 New York
    CHECK(P::should_poll(&cal, "AAPL.US", utc_ms(2026, 11, 16, 21, 10)));        // 10 minutes after the close
    CHECK_FALSE(P::should_poll(&cal, "AAPL.US", utc_ms(2026, 11, 16, 21, 30)));  // 30 minutes after: no calls
    CHECK_FALSE(P::should_poll(&cal, "AAPL.US", utc_ms(2026, 11, 21, 15)));      // Saturday
    CHECK(P::should_poll(&cal, "BTC-USD.CC", utc_ms(2026, 11, 21, 15)));         // crypto trades on Saturdays
    CHECK_FALSE(P::should_poll(&cal, "EURUSD.FOREX", utc_ms(2026, 11, 21, 15)));
    CHECK(P::should_poll(&cal, "GSPC.INDX", utc_ms(2026, 11, 21, 15)));          // hours not known: polled
}
