// SPDX-License-Identifier: Apache-2.0
// SWA tests: free sources (EODHD era; removed in Phase 1). Synthetic fixtures only (P21).
#include "test_support.hpp"


TEST_CASE("free sources map EODHD symbols to their own", "[sources]") {
    const auto all = sources::make_sources();
    auto src = [&](const QString& id) -> const sources::Source& {
        for (const auto& s : all)
            if (s->info().id == id) return *s;
        FAIL("no source " << id.toStdString());
        return *all.front();
    };
    Instrument btc = crypto_instrument(1, "BTC-USD");
    CHECK(src("kraken").map(btc) == "XBTUSD");
    CHECK(src("coinbase").map(btc) == "BTC-USD");
    CHECK(src("binance").map(btc) == "BTCUSDT");
    CHECK(src("alpaca").map(btc).isEmpty());
    CHECK(src("oanda").map(btc).isEmpty());
    Instrument brk;
    brk.code = "BRK-B";
    brk.exchange = "US";
    CHECK(src("alpaca").map(brk) == "BRK.B");
    CHECK(src("kraken").map(brk).isEmpty());
    Instrument fx;
    fx.exchange = "FOREX";
    fx.code = "GBPEUR";
    CHECK(src("oanda").map(fx) == "EUR_GBP!");  // OANDA quotes EUR_GBP: prices are inverted
    fx.code = "EURUSD";
    CHECK(src("oanda").map(fx) == "EUR_USD");
    fx.code = "USDJPY";
    CHECK(src("oanda").map(fx) == "USD_JPY");
    Instrument demo = btc;
    demo.synthetic = true;
    CHECK(src("kraken").map(demo).isEmpty());
    // Every source says what it needs; indexes are unique and named for the chart header.
    QSet<int> idx;
    for (const auto& s : all) {
        const auto& i = s->info();
        CHECK_FALSE(i.covers.isEmpty());
        CHECK_FALSE(i.access.isEmpty());
        CHECK(i.signup_url.startsWith("https://"));
        CHECK(i.docs_url.startsWith("https://"));
        CHECK(alt_source_name(i.index) == i.name);
        idx.insert(i.index);
        if (!i.fields.isEmpty()) CHECK_FALSE(i.steps.isEmpty());
    }
    CHECK(idx.size() == int(all.size()));
    CHECK(alt_source_index(alt_source_status(4) | kBarProvisional) == 4);
    CHECK(alt_source_index(kBarProvisional | kBarDelayed) == 0);
    CHECK_FALSE(sources::planned_sources().isEmpty());
}


TEST_CASE("free source answers are parsed to closed 1-minute bars", "[sources]") {
    const Millis t0 = 1795900000LL / 60 * 60 * 1000;  // a minute boundary
    const Millis now = t0 + 3 * 60000 + 5000;          // the third minute is still forming
    const qint64 s0 = t0 / 1000;
    // Kraken: [time, open, high, low, close, vwap, volume, count], strings; the last row is forming.
    const QByteArray kraken = QString(R"({"error":[],"result":{"XXBTZUSD":[[%1,"100.0","101.0","99.0","100.5","100.2","2.5",10],)"
                                      R"([%2,"100.5","102.0","100.0","101.5","101.0","1.5",8],[%3,"101.5","101.6","101.4","101.5","101.5","0.1",1]],"last":%3}})")
                                  .arg(s0)
                                  .arg(s0 + 60)
                                  .arg(s0 + 180)
                                  .toUtf8();
    auto k = sources::parse_kraken(kraken, 200, now);
    REQUIRE(k.error.isEmpty());
    REQUIRE(k.bars.size() == 2);
    CHECK(k.bars[0].t == t0);
    CHECK(k.bars[0].t_end == t0 + 60000);
    CHECK(k.bars[1].h == 102.0);
    CHECK(k.bars[0].v == 2.5);
    auto ku = sources::parse_kraken(R"({"error":["EQuery:Unknown asset pair"]})", 200, now);
    CHECK(ku.unknown_symbol);
    // Coinbase: newest first, strings.
    const QByteArray cb = QString(R"({"candles":[{"start":"%2","low":"99","high":"102","open":"100.5","close":"101.5","volume":"3"},)"
                                  R"({"start":"%1","low":"98","high":"101","open":"100","close":"100.5","volume":"4"}]})")
                              .arg(s0)
                              .arg(s0 + 60)
                              .toUtf8();
    auto c = sources::parse_coinbase(cb, 200, now);
    REQUIRE(c.bars.size() == 2);
    CHECK(c.bars[0].t == t0);
    CHECK(c.bars[0].l == 98);
    CHECK(sources::parse_coinbase("{}", 404, now).unknown_symbol);
    // Binance: [openTime ms, "o","h","l","c","v", closeTime, ...].
    const QByteArray bn = QString(R"([[%1,"100","101","99","100.5","7",%2,"0",1,"0","0","0"]])").arg(t0).arg(t0 + 59999).toUtf8();
    auto b = sources::parse_binance(bn, 200, now);
    REQUIRE(b.bars.size() == 1);
    CHECK(b.bars[0].v == 7);
    CHECK(sources::parse_binance(R"({"code":-1121,"msg":"Invalid symbol."})", 400, now).unknown_symbol);
    // Alpaca: bars per symbol with RFC 3339 times, and a page token.
    const QString iso = QDateTime::fromMSecsSinceEpoch(t0, QTimeZone::UTC).toString(Qt::ISODate);
    const QByteArray al = QString(R"({"bars":{"AAPL":[{"t":"%1","o":200,"h":201,"l":199,"c":200.5,"v":1200,"n":40,"vw":200.2}]},"next_page_token":"abc"})")
                              .arg(iso)
                              .toUtf8();
    auto a = sources::parse_alpaca(al, 200, now, "AAPL");
    REQUIRE(a.bars.size() == 1);
    CHECK(a.bars[0].t == t0);
    CHECK(a.bars[0].c == 200.5);
    CHECK(a.next_page == "abc");
    CHECK(sources::parse_alpaca(R"({"message":"forbidden."})", 401, now, "AAPL").rejected_key);
    auto recent = sources::parse_alpaca(R"({"message":"subscription does not permit querying recent SIP data"})", 403, now, "AAPL");
    CHECK_FALSE(recent.rejected_key);  // asked for the last 15 minutes: not a bad key
    CHECK_FALSE(recent.error.isEmpty());
    // OANDA: incomplete candles are dropped; inverted pairs swap high and low.
    const QString ns = iso.left(19) + ".000000000Z";
    const QByteArray oa = QString(R"({"instrument":"EUR_GBP","granularity":"M1","candles":[{"complete":true,"volume":12,"time":"%1","mid":{"o":"0.8000","h":"0.8100","l":"0.7900","c":"0.8050"}},)"
                                  R"({"complete":false,"volume":2,"time":"%1","mid":{"o":"0.8","h":"0.8","l":"0.8","c":"0.8"}}]})")
                              .arg(ns)
                              .toUtf8();
    auto o = sources::parse_oanda(oa, 200, now, false);
    REQUIRE(o.bars.size() == 1);
    CHECK(o.bars[0].t == t0);
    CHECK(std::isnan(o.bars[0].v));  // a tick count, not volume
    auto inv = sources::parse_oanda(oa, 200, now, true);
    REQUIRE(inv.bars.size() == 1);
    CHECK(inv.bars[0].h == Catch::Approx(1.0 / 0.79));
    CHECK(inv.bars[0].l == Catch::Approx(1.0 / 0.81));
    CHECK(inv.bars[0].o == Catch::Approx(1.25));
    CHECK(sources::parse_oanda("{}", 401, now, false).rejected_key);
}


TEST_CASE("a gap is filled from the first free source that carries the symbol; EODHD's bars replace it", "[sources]") {
    TempStores s;
    const Millis now = (QDateTime::currentMSecsSinceEpoch() / 60000) * 60000 + 10000;
    QStringList hosts;
    int kraken_calls = 0;
    auto fetch = [&](const sources::Request& r, std::function<void(int, QByteArray)> done) {
        hosts << r.url.host();
        const qint64 s0 = (now - 30 * 60000) / 60000 * 60;
        if (r.url.host() == "api.kraken.com") {
            ++kraken_calls;
            // Kraken does not carry this pair.
            return done(200, R"({"error":["EQuery:Unknown asset pair"]})");
        }
        if (r.url.host() == "api.coinbase.com") {
            QString rows;
            for (int i = 0; i < 20; ++i)
                rows += QString(R"(%1{"start":"%2","low":"9","high":"11","open":"10","close":"10.5","volume":"1"})").arg(i ? "," : "").arg(s0 + i * 60);
            return done(200, ("{\"candles\":[" + rows + "]}").toUtf8());
        }
        done(500, "{}");
    };
    sources::SourceManager m(*s.market, s.user.get(), nullptr, fetch);
    m.set_clock([now] { return now; });
    const Instrument in = crypto_instrument(7, "ABC-USD");
    // A live stream minute is already stored: a free source never replaces it.
    const Millis live_t = (now - 30 * 60000) / 60000 * 60000 + 5 * 60000;
    BarRec live = bar(live_t, 50, 50, 50, 50, 1);
    live.status = kBarProvisional;
    s.market->write_bars(in.id, SourceInterval::M1, {live});
    QVector<QString> filled;
    QObject::connect(&m, &sources::SourceManager::filled, [&](InstrumentId id, int n, const QString& name) {
        CHECK(id == in.id);
        filled << name + ":" + QString::number(n);
    });
    m.request_fill(in, now - 40 * 60000, now);
    for (int i = 0; i < 50 && filled.isEmpty(); ++i) spin(10);
    REQUIRE(filled.size() == 1);
    CHECK(filled[0] == "Coinbase:20");
    CHECK(hosts.first() == "api.kraken.com");  // tried first, then remembered as not carrying the pair
    auto bars = s.market->read_bars(in.id, SourceInterval::M1, 0, std::numeric_limits<Millis>::max());
    REQUIRE(bars.size() == 20);
    int alt = 0;
    for (const auto& b : bars) {
        if (b.t == live_t) {
            CHECK(b.c == 50);  // the live minute stayed
            CHECK(alt_source_index(b.status) == 0);
        } else if (alt_source_index(b.status) == 2) {
            ++alt;
            CHECK(is_provisional(b));
        }
    }
    CHECK(alt == 19);
    // EODHD's own bar for a filled minute replaces the free source's.
    BarRec eod = bar(bars[0].t, 20, 21, 19, 20.5, 5);
    s.market->write_bars(in.id, SourceInterval::M1, {eod});
    CHECK(s.market->read_bars(in.id, SourceInterval::M1, bars[0].t, bars[0].t + 1)[0].c == 20.5);
    // Within a minute the same instrument is not asked again.
    const int before = int(hosts.size());
    m.request_fill(in, now - 40 * 60000, now);
    spin(30);
    CHECK(hosts.size() == before);
    CHECK(kraken_calls == 1);
    CHECK(m.active_for(in) == m.find("coinbase"));  // Kraken is skipped for this pair from now on
}


TEST_CASE("sources that need a key are suggested, not used, until it is saved", "[sources]") {
    TempStores s;
    int calls = 0;
    sources::SourceManager m(*s.market, s.user.get(), nullptr, [&](const sources::Request&, std::function<void(int, QByteArray)> done) {
        ++calls;
        done(200, "{}");
    });
    Instrument aapl;
    aapl.id = 3;
    aapl.code = "AAPL";
    aapl.exchange = "US";
    const auto* alpaca = m.find("alpaca");
    REQUIRE(alpaca);
    if (!m.configured(*alpaca)) {  // (this machine has no Alpaca key saved)
        CHECK(m.state("alpaca") == sources::State::NeedsKey);
        CHECK(m.active_for(aapl) == nullptr);
        CHECK(m.suggestion(aapl) == alpaca);
        m.set_suggest("alpaca", false);
        CHECK(m.suggestion(aapl) == nullptr);
        m.request_fill(aapl, QDateTime::currentMSecsSinceEpoch() - 3600000, QDateTime::currentMSecsSinceEpoch());
        spin(30);
        CHECK(calls == 0);
    }
    // Keyless sources are ready; Binance (USDT for USD) is off until switched on.
    CHECK(m.state("kraken") == sources::State::Ready);
    CHECK(m.state("binance") == sources::State::Off);
    m.set_enabled("binance", true);
    CHECK(m.state("binance") == sources::State::Ready);
    CHECK(s.user->setting("source_enabled/binance").toBool());
    // A test with an empty key never reaches the network.
    bool ok = true;
    QString msg;
    m.test("alpaca", {}, [&](bool o, QString t) {
        ok = o;
        msg = t;
    });
    CHECK_FALSE(ok);
    CHECK(msg.contains("empty"));
    CHECK(calls == 0);
}


TEST_CASE("an intraday chart with a recent gap asks the free sources to fill it", "[sources][history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in = crypto_instrument(0, "ABC-USD");
    in.id = master.ensure(in);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis start = (now - 6 * 3600000LL) / 60000 * 60000;
    QVector<BarRec> bars;
    for (Millis t = start; t < start + 2 * 3600000LL; t += 60000) bars << bar(t, 10, 11, 9, 10.5);
    s.market->write_bars(in.id, SourceInterval::M1, bars);
    std::atomic<Millis> asked_from{0};
    std::atomic<bool> asked_well{true};
    history::HistoryService hist(*s.market, cal, master, hub);  // after what its hooks use: it waits for them first
    hist.set_gap_filler([&](const Instrument& i, Millis from, Millis to) {  // a worker thread: no CHECK here
        if (i.id != in.id || to < from) asked_well = false;
        asked_from = from;
    });
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 200 && asked_from == 0; ++i) spin(10);
    // From the start of the last stored bar's 5-minute bucket (it may be only partly filled).
    CHECK(asked_from.load() <= start + 2 * 3600000LL - 60000);
    CHECK(asked_from.load() > start + 2 * 3600000LL - 6 * 60000);
    CHECK(asked_well.load());
    // The free source's bars arrive: the chart is rebuilt with them, marked by source.
    QVector<BarRec> alt;
    for (Millis t = start + 2 * 3600000LL; t < start + 3 * 3600000LL; t += 60000) {
        BarRec b = bar(t, 12, 13, 11, 12.5);
        b.status = quint16(kBarProvisional | alt_source_status(1));
        alt << b;
    }
    s.market->write_bars(in.id, SourceInterval::M1, alt);
    int updates = 0;
    QObject::connect(&hist, &history::HistoryService::series_updated, [&](SeriesKey, bool) { ++updates; });
    hist.rebuild_instrument(in.id);
    for (int i = 0; i < 200 && updates == 0; ++i) spin(10);
    auto snap = hist.snapshot(key);
    REQUIRE(snap);
    const BarRec* filled = nullptr;
    for (const auto& b : snap->bars)
        if (b.t >= start + 2 * 3600000LL + 10 * 60000 && !is_placeholder(b)) {
            filled = &b;
            break;
        }
    REQUIRE(filled);
    CHECK(alt_source_index(filled->status) == 1);
    CHECK(filled->c == 12.5);
    hist.close(key);
}


TEST_CASE("the Data sources dialog explains each source and how to get its key", "[sources][ui]") {
    TempStores s;
    sources::SourceManager m(*s.market, s.user.get(), nullptr, [](const sources::Request&, std::function<void(int, QByteArray)> done) {
        done(200, "{}");
    });
    ui::AppContext ctx;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.sources = &m;
    ui::DataSourcesDialog d(ctx, "alpaca");
    CHECK(d.selected() == "alpaca");
    const QString t = d.detail_text();
    CHECK(t.contains("Alpaca"));
    CHECK(t.contains("https://app.alpaca.markets/signup"));
    CHECK(t.contains("Generate New Keys"));
    CHECK(t.contains("API key ID"));
    auto* secret = d.findChild<QLineEdit*>("field_secret");
    REQUIRE(secret);
    CHECK(secret->echoMode() == QLineEdit::Password);
    d.select("kraken");
    CHECK(d.detail_text().contains("no account or key needed"));
    auto* left = d.findChild<QLineEdit*>("field_secret");
    CHECK((left == nullptr || !left->isVisible()));
    d.select("planned");
    CHECK(d.detail_text().contains("LSEG"));
    CHECK(d.detail_text().contains("https://dmd.lseg.com/"));
}


TEST_CASE("free sources reach back by source; what one cannot reach goes to the next, and failure hands over to EODHD", "[sources]") {
    TempStores s;
    const Millis now = (QDateTime::currentMSecsSinceEpoch() / 60000) * 60000 + 10000;
    QStringList asked;  // "host from-to" in minutes before now
    bool fail = false;
    auto fetch = [&](const sources::Request& r, std::function<void(int, QByteArray)> done) {
        const QUrlQuery q(r.url);
        if (fail) return done(503, R"({"message":"unavailable"})");
        if (r.url.host() == "api.kraken.com") {
            const qint64 since = q.queryItemValue("since").toLongLong();
            asked << QString("kraken %1").arg((now / 1000 - since) / 60);
            QString rows;
            for (qint64 t = (since / 60 + 1) * 60; t * 1000 + 60000 <= now; t += 60)
                rows += QString("%1[%2,\"10\",\"11\",\"9\",\"10.5\",\"10\",\"1\",1]").arg(rows.isEmpty() ? "" : ",").arg(t);
            return done(200, ("{\"error\":[],\"result\":{\"XXBTZUSD\":[" + rows + "]}}").toUtf8());
        }
        if (r.url.host() == "api.coinbase.com") {
            const qint64 a = q.queryItemValue("start").toLongLong(), b = q.queryItemValue("end").toLongLong();
            asked << QString("coinbase %1-%2").arg((now / 1000 - a) / 60).arg((now / 1000 - b) / 60);
            QString rows;
            for (qint64 t = a; t < b; t += 60)
                rows += QString(R"(%1{"start":"%2","low":"9","high":"11","open":"10","close":"10.5","volume":"1"})").arg(rows.isEmpty() ? "" : ",").arg(t);
            return done(200, ("{\"candles\":[" + rows + "]}").toUtf8());
        }
        done(500, "{}");
    };
    sources::SourceManager m(*s.market, s.user.get(), nullptr, fetch);
    m.set_clock([now] { return now; });
    const Instrument btc = crypto_instrument(11, "BTC-USD");
    // Kraken reaches 12 hours, Coinbase ten requests (50 hours): free sources serve the last 50 hours.
    CHECK(m.free_from(btc, now) == now - 3000 * 60000LL);
    Instrument aapl;
    aapl.id = 12;
    aapl.code = "AAPL";
    aapl.exchange = "US";
    if (!m.configured(*m.find("alpaca"))) CHECK(m.free_from(aapl, now) == 0);  // EODHD until a key is entered
    int filled_bars = 0;
    QStringList by;
    QObject::connect(&m, &sources::SourceManager::filled, [&](InstrumentId, int n, const QString& name) {
        filled_bars += n;
        by << name;
    });
    int failed = 0;
    QObject::connect(&m, &sources::SourceManager::fill_failed, [&](InstrumentId) { ++failed; });
    m.request_fill(btc, now - 20 * 3600000LL, now);
    for (int i = 0; i < 100 && by.size() < 2; ++i) spin(10);
    REQUIRE(by.size() == 2);
    CHECK(by[0] == "Kraken");    // the newest 12 hours
    CHECK(by[1] == "Coinbase");  // the 8 hours before them
    CHECK(asked.first().startsWith("kraken"));
    for (const auto& a : asked.mid(1)) CHECK(a.startsWith("coinbase"));
    const auto bars = s.market->read_bars(btc.id, SourceInterval::M1, 0, std::numeric_limits<Millis>::max());
    CHECK(bars.size() >= 20 * 60 - 2);
    CHECK(alt_source_index(bars.front().status) == 2);
    CHECK(alt_source_index(bars.back().status) == 1);
    CHECK(failed == 0);
    // Every free source failing hands the instrument to EODHD for a while.
    fail = true;
    const Instrument eth = crypto_instrument(13, "ETH-USD");
    m.request_fill(eth, now - 3600000LL, now);
    for (int i = 0; i < 100 && failed == 0; ++i) spin(10);
    CHECK(failed == 1);
    CHECK(m.free_from(eth, now) == 0);
    CHECK(m.free_from(btc, now) > 0);
    m.retry(eth);  // a manual retry forgets it
    CHECK(m.free_from(eth, now) > 0);
    // Keys are asked for once per source after start-up.
    CHECK_FALSE(m.prompted("alpaca"));
    m.set_prompted("alpaca");
    CHECK(m.prompted("alpaca"));
}


TEST_CASE("an intraday chart asks the free sources, not EODHD, for the time they reach", "[sources][history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in = crypto_instrument(0, "ABC-USD");
    in.id = master.ensure(in);
    RecordingHistory eod;
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis free_from = now - 6 * 3600000LL;
    std::atomic<Millis> filler_from{0};
    history::HistoryService hist(*s.market, cal, master, hub);  // after what its hooks use: it waits for them first
    hist.set_provider(&eod);
    hist.set_intraday_available(true);
    hist.set_gap_filler([&](const Instrument&, Millis from, Millis) {
        if (!filler_from) filler_from = from;
    });
    hist.set_free_window([&](const Instrument&, Millis) { return free_from; });
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 300; ++i) {
        spin(10);
        std::lock_guard l(eod.mu);
        if (filler_from && !eod.asked.isEmpty()) break;
    }
    CHECK(filler_from.load() == free_from);
    std::lock_guard l(eod.mu);
    REQUIRE_FALSE(eod.asked.isEmpty());
    for (const auto& [f, t] : eod.asked) CHECK(t <= free_from);  // EODHD only for the older part
    hist.close(key);
}


TEST_CASE("right-clicking a no-data block finds that gap", "[chart][gaps][sources]") {
    auto series = std::make_shared<BarSeries>();
    series->interval = Interval::M1;
    const Millis t0 = utc_ms(2026, 11, 27, 22);
    for (int i = 0; i < 200; ++i) {
        BarRec b = bar(t0 + i * 60000LL, 100, 101, 99, 100.5);
        if (i >= 120 && i < 150) {
            b.o = b.h = b.l = b.c = kNaN;
            b.v = kNaN;
            b.status = kBarPending;
        }
        series->bars << b;
    }
    chart::ChartView v;
    v.resize(800, 500);
    v.set_header("BTC-USD.CC", "USD", Interval::M1, 2);
    v.set_series(series, false);
    int hits = 0, misses = 0;
    for (int x = 0; x < 800; x += 2) {
        if (const auto g = v.gap_at(QPoint(x, 250))) {
            ++hits;
            CHECK(g->first == 120);
            CHECK(g->last == 149);
            CHECK(g->pending);
            CHECK(g->from == t0 + 120 * 60000LL);
        } else {
            ++misses;
        }
    }
    CHECK(hits > 0);
    CHECK(misses > 0);
}


TEST_CASE("a gap EODHD did not fill asks for a free source's key once per start-up", "[sources][ui]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    sources::SourceManager m(*s.market, s.user.get(), nullptr, [](const sources::Request&, std::function<void(int, QByteArray)> done) {
        done(200, "{}");
    });
    if (m.configured(*m.find("oanda"))) {
        SUCCEED("this machine has an OANDA key saved: nothing to ask");
        return;
    }
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    ctx.sources = &m;
    Instrument fxi;
    fxi.code = "EURUSD";
    fxi.exchange = "FOREX";
    fxi.currency = "USD";
    fxi.id = master.ensure(fxi);
    // Two hours of 1-minute bars on a weekday, then nothing for an hour while the market was open.
    const Millis start = utc_ms(2026, 11, 25, 10);
    QVector<BarRec> bars;
    for (Millis t = start; t < start + 2 * 3600000LL; t += 60000) bars << bar(t, 1.05, 1.06, 1.04, 1.055);
    for (Millis t = start + 3 * 3600000LL; t < start + 4 * 3600000LL; t += 60000) bars << bar(t, 1.05, 1.06, 1.04, 1.055);
    s.market->write_bars(fxi.id, SourceInterval::M1, bars);
    s.market->add_coverage(fxi.id, SourceInterval::M1, start - 86400000LL, QDateTime::currentMSecsSinceEpoch(), 0);
    {
        ui::ChartWindow w(ctx, "chart-gap");
        w.set_interval(Interval::M5);
        w.set_instrument(fxi);
        ui::DataSourcesDialog* asked = nullptr;
        for (int i = 0; i < 300 && !asked; ++i) {
            spin(10);
            asked = w.findChild<ui::DataSourcesDialog*>();
        }
        REQUIRE(asked);
        CHECK(asked->selected() == "oanda");
        auto* why = asked->findChild<QLabel*>("context");
        REQUIRE(why);
        CHECK(why->text().contains("EURUSD.FOREX"));
        CHECK(why->text().contains("OANDA"));
        CHECK(m.prompted("oanda"));
        asked->close();
        spin(20);
        // Not asked again this session.
        w.set_interval(Interval::M15);
        spin(300);
        CHECK(w.findChild<ui::DataSourcesDialog*>() == nullptr);
    }
}


TEST_CASE("once EODHD publishes a day, its bars replace the free sources' and that day is not filled again", "[sources][history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in = crypto_instrument(0, "ABC-USD");
    in.id = master.ensure(in);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis published = history::HistoryService::eodhd_published_until(now);
    CHECK(published % 86400000LL == 0);
    CHECK(published <= now - 2 * 3600000LL);
    CHECK(published > now - 26 * 3600000LL);
    // An hour of free-source bars (Kraken, close 10) on the published day, and some after it.
    const Millis a = published - 14 * 3600000LL;
    QVector<BarRec> alt;
    for (Millis t = a; t < a + 3600000LL; t += 60000) {
        BarRec b = bar(t, 10, 11, 9, 10);
        b.status = quint16(kBarProvisional | alt_source_status(1));
        alt << b;
    }
    for (Millis t = published + 60000; t < std::min(now - 120000, published + 3600000LL); t += 60000) {
        BarRec b = bar(t, 10, 11, 9, 10);
        b.status = quint16(kBarProvisional | alt_source_status(1));
        alt << b;
    }
    s.market->write_bars(in.id, SourceInterval::M1, alt);
    // Store helpers.
    const auto span = s.market->alt_bar_span(in.id, SourceInterval::M1, 0, published);
    REQUIRE(span);
    CHECK(span->first == a);
    CHECK(span->second == a + 59 * 60000LL);
    PublishedHistory eod;
    eod.quiet_from = a + 20 * 60000LL;
    eod.only_to = published;  // nothing after the published day yet
    std::mutex fm;
    QVector<Millis> filler_from;
    history::HistoryService hist(*s.market, cal, master, hub);  // after what its hooks use: it waits for them first
    hist.set_provider(&eod);
    hist.set_intraday_available(true);
    hist.set_gap_filler([&](const Instrument&, Millis from, Millis) {
        std::lock_guard l(fm);
        filler_from << from;
    });
    hist.set_free_window([&](const Instrument&, Millis n) { return n - 3 * 86400000LL; });
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 300 && s.market->alt_bar_span(in.id, SourceInterval::M1, 0, published); ++i) spin(10);
    CHECK_FALSE(s.market->alt_bar_span(in.id, SourceInterval::M1, 0, published));  // the published day is EODHD's only
    const auto bars = s.market->read_bars(in.id, SourceInterval::M1, a, a + 3600000LL);
    CHECK(bars.size() == 50);  // 60 minutes less the 10 EODHD has no row for
    for (const auto& b : bars) {
        CHECK(b.c == 20);
        CHECK(alt_source_index(b.status) == 0);
    }
    // Bars after the published day stay until EODHD publishes them.
    CHECK(s.market->alt_bar_span(in.id, SourceInterval::M1, published, now));
    // The backfill asked EODHD for whole days up to the published time.
    {
        std::lock_guard l(eod.mu);
        bool asked = false;
        for (const auto& [f, t] : eod.asked)
            if (f == a / 86400000LL * 86400000LL && t == published) asked = true;
        CHECK(asked);
    }
    // Loads again: the replaced day is not filled from the free sources, and EODHD is not asked again within the hour.
    int before;
    {
        std::lock_guard l(eod.mu);
        before = int(eod.asked.size());
    }
    {
        std::lock_guard l(fm);
        filler_from.clear();
    }
    hist.reload(key);
    for (int i = 0; i < 300; ++i) {
        spin(10);
        std::lock_guard l(fm);
        if (!filler_from.isEmpty()) break;
    }
    {
        std::lock_guard l(fm);
        REQUIRE_FALSE(filler_from.isEmpty());
        CHECK(filler_from.first() >= published);
    }
    {
        std::lock_guard l(eod.mu);
        for (int i = before; i < eod.asked.size(); ++i) CHECK(eod.asked[i].second != published);
    }
    hist.close(key);
    CHECK(s.market->delete_alt_bars(in.id, SourceInterval::M1, published, now) > 0);
    CHECK_FALSE(s.market->alt_bar_span(in.id, SourceInterval::M1, 0, now));
}
