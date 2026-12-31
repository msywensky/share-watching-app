// SPDX-License-Identifier: Apache-2.0
// SWA tests: IB stock data (docs/ib-alpaca-trading-plan.md, Phase 5): history, live data, symbols, the calendar
// and the provider defaults. Synthetic only: a scripted FakeIbServer with hand-written frames, made-up symbols,
// contract ids and prices, no recorded IB traffic.
#include "ib/ib.hpp"
#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ib/ib_history.hpp"
#include "ib/ib_live.hpp"
#include "ib/ib_symbols.hpp"
#include "market/live_alloc.hpp"
#include "test_ib_support.hpp"
#include "test_support.hpp"

#include <QElapsedTimer>
#include <QTimeZone>

using namespace swa;

namespace {

constexpr qint64 kMin = 60000, kHour = 3600000, kDay = 86400000;

ib::Config fast_config(quint16 port) {
    ib::Config c;
    c.port = port;
    c.heartbeat_ms = 100000;
    c.reconnect = {50, 200, 2.0, 0, 400};
    return c;
}

bool wait_for(const std::function<bool()>& cond, int ms = 4000) {
    for (int waited = 0; waited < ms && !cond(); waited += 20) swa_test::spin(20);
    return cond();
}

QByteArray num(qint64 v) { return QByteArray::number(v); }
QByteArray dbl(double v) { return QByteArray::number(v, 'g', 12); }

// A contractDetails frame (the v178 layout), synthetic values.
QList<QByteArray> details_frame(int req_id, const QByteArray& symbol, qint64 con_id,
                                const QByteArray& liquid = "20261210:0930-20261210:1600", const QByteArray& tz = "US/Eastern") {
    return {"10", num(req_id), symbol, "STK", "", "0", "", "SMART", "USD", symbol, "MKT", symbol, num(con_id), "0.01", "", "LMT,MKT",
            "SMART,NYSE", "1", "0", "Synthetic Inc", "NYSE", "", "", "", "", tz, "tradinghours", liquid, "", "", "0", "0", symbol, "STK",
            "4563,4563", "", "COMMON", "0.0001", "0.0001", "1"};
}

QList<QByteArray> error_frame(const QByteArray& req_id, int code, const QByteArray& text) {
    return {"4", "2", req_id, num(code), text, ""};
}

struct Bar {
    qint64 secs;
    double o, h, l, c, v;
};
QList<QByteArray> bars_frame(const QByteArray& req_id, const QList<Bar>& bars) {
    QList<QByteArray> f{"17", req_id, "start", "end", num(bars.size())};
    for (const auto& b : bars) f << num(b.secs) << dbl(b.o) << dbl(b.h) << dbl(b.l) << dbl(b.c) << dbl(b.v) << dbl(b.c) << "10";
    return f;
}
QList<QByteArray> update_frame(const QByteArray& req_id, qint64 secs, double o, double c, double h, double l, double v) {
    return {"90", req_id, "-1", num(secs), dbl(o), dbl(c), dbl(h), dbl(l), dbl(c), dbl(v)};
}

Millis minute_floor(Millis t) { return t / kMin * kMin; }

// A connected client with every Phase 5 adapter, against a fake server that answers contract requests by itself
// (contract id 1000 + the order symbols were first asked for). Tests add their own replies with `script`.
struct IbRig {
    swa_test::FakeIbServer server;
    hub::DataHub hub;
    swa_test::TempStores stores;
    market::MarketCalendar cal{*stores.market, SWA_TEST_TZDATA};
    market::BrokerContractCache cache{*stores.user};
    ib::IbClient client;
    std::unique_ptr<ib::IbContracts> contracts;
    std::unique_ptr<ib::IbHistoryProvider> history;
    std::unique_ptr<ib::IbLiveProvider> live;
    std::unique_ptr<ib::IbSymbolProvider> symbols;
    QObject ctx;
    QHash<QByteArray, qint64> con_ids;
    QList<QPair<qint64, QList<QByteArray>>> log;  // (ms since start, frame)
    QElapsedTimer clock;
    std::function<void(const QList<QByteArray>&)> script;

    explicit IbRig(ib::IbLiveProvider::Options lo = {}, bool start = true) : client(fast_config(listen_port()), hub) {
        clock.start();
        server.on_frame = [this](const QList<QByteArray>& f) {
            log.push_back({clock.elapsed(), f});
            if (f.value(0) == "9") {
                const QByteArray sym = f.value(4);
                const int id = f.value(2).toInt();
                if (sym != "NOPE") {
                    if (!con_ids.contains(sym)) con_ids.insert(sym, 1000 + con_ids.size());
                    server.send_frame(details_frame(id, sym, con_ids.value(sym)));
                }
                server.send_frame({"52", "1", num(id)});
                return;
            }
            if (script) script(f);
        };
        contracts = std::make_unique<ib::IbContracts>(client, cache);
        history = std::make_unique<ib::IbHistoryProvider>(client, *contracts, cal, stores.market.get());
        live = std::make_unique<ib::IbLiveProvider>(client, *contracts, hub, cal, lo, &history->pacer(), stores.user.get());
        live->set_cancel_gap_ms(200);
        symbols = std::make_unique<ib::IbSymbolProvider>(client, std::make_unique<swa_test::FakeHttp>());
        if (start) connect();
    }
    ~IbRig() { client.stop(); }
    quint16 listen_port() {
        REQUIRE(server.listen());
        return server.port();
    }
    void connect() {
        client.start();
        REQUIRE(wait_for([&] { return client.state() == ib::IbClient::State::Connected; }));
    }
    QList<QList<QByteArray>> sent(const QByteArray& id) const {
        QList<QList<QByteArray>> out;
        for (const auto& [t, f] : log)
            if (f.value(0) == id) out.push_back(f);
        return out;
    }
    qint64 sent_at(const QByteArray& id, int nth = 0) const {
        for (const auto& [t, f] : log)
            if (f.value(0) == id && nth-- == 0) return t;
        return -1;
    }
    Instrument stock(const QString& code) {
        Instrument in;
        in.code = code;
        in.primary_exchange = "NYSE";
        in.id = stores.market->upsert_instrument(in);
        return in;
    }
    market::FetchResult fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to) {
        std::optional<market::FetchResult> r;
        history->fetch(in, iv, from, to, market::Interactive, [&](market::FetchResult x) { r = x; });
        REQUIRE(wait_for([&] { return r.has_value(); }, 8000));
        return *r;
    }
    void apply(QVector<market::LiveDemand> added, QVector<InstrumentId> removed = {}) {
        market::DemandDiff d;
        d.added = std::move(added);
        d.removed = std::move(removed);
        d.generation = 1;
        live->apply(d);
    }
};

market::LiveDemand demand(const Instrument& in, int priority, std::uint8_t channels) {
    market::LiveDemand d;
    d.instrument = in;
    d.priority = priority;
    d.channels = channels;
    return d;
}

}  // namespace

// ================================================================ history
TEST_CASE("IB history requests: bar sizes, a UTC end time and a duration that covers the range", "[ib][history]") {
    using H = ib::IbHistoryProvider;
    CHECK(H::bar_size(SourceInterval::M1) == "1 min");
    CHECK(H::bar_size(SourceInterval::M5) == "5 mins");
    CHECK(H::bar_size(SourceInterval::H1) == "1 hour");
    CHECK(H::bar_size(SourceInterval::D1) == "1 day");
    const Millis t = QDateTime(QDate(2026, 12, 10), QTime(15, 30), QTimeZone::UTC).toMSecsSinceEpoch();
    CHECK(H::end_time(t) == "20261210-15:30:00");
    CHECK(H::duration(t - 30 * kMin, t, SourceInterval::M1) == "1800 S");
    CHECK(H::duration(t - kDay, t, SourceInterval::M1) == "86400 S");
    CHECK(H::duration(t - kDay - 1000, t, SourceInterval::M5) == "2 D");
    CHECK(H::duration(t - 2 * kHour, t, SourceInterval::D1) == "1 D");
    CHECK(H::duration(t - 30 * kDay, t, SourceInterval::H1) == "30 D");
    CHECK(H::duration(t - 400 * kDay, t, SourceInterval::D1) == "2 Y");
    CHECK(H::duration(t - 3650 * kDay, t, SourceInterval::D1) == "10 Y");
    CHECK(H::duration(t - 10950 * kDay, t, SourceInterval::D1) == "30 Y");
    // Starting maximum ranges per request: the longest durations measured on paper TWS (0009).
    IbRig rig({}, false);
    CHECK(rig.history->max_range_days(SourceInterval::M1) == 30);
    CHECK(rig.history->max_range_days(SourceInterval::M5) == 180);
    CHECK(rig.history->max_range_days(SourceInterval::H1) == 730);
    CHECK(rig.history->max_range_days(SourceInterval::D1) == 10950);
    CHECK(rig.history->feed(Instrument{}) == "ib");
    CHECK(rig.history->session_scope(rig.stock("TESTA")) == "extended");
}

TEST_CASE("IB bars: epoch seconds for intraday bars, the trading date for daily bars", "[ib][history]") {
    swa_test::TempStores ts;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    ibproto::HistoricalBar b;
    b.time = "1796916600";
    b.open = 10;
    b.high = 11;
    b.low = 9;
    b.close = 10.5;
    b.volume = 1200;
    const auto m5 = ib::IbHistoryProvider::to_bar(b, SourceInterval::M5, cal);
    REQUIRE(m5);
    CHECK(m5->t == 1796916600000LL);
    CHECK(m5->t_end == m5->t + 5 * kMin);
    CHECK(m5->v == 1200);
    b.time = "20261210";
    b.volume = -1;
    const auto d1 = ib::IbHistoryProvider::to_bar(b, SourceInterval::D1, cal);
    REQUIRE(d1);
    CHECK(d1->t == cal.daily_bar_time("US", QDate(2026, 12, 10)));
    CHECK(d1->t_end == d1->t + kDay);
    CHECK_FALSE(d1->has_volume());  // -1: the source has none
    b.time = "not a time";
    CHECK_FALSE(ib::IbHistoryProvider::to_bar(b, SourceInterval::M1, cal));
}

TEST_CASE("IB errors that answer a history request become typed errors", "[ib][history]") {
    using H = ib::IbHistoryProvider;
    CHECK(H::error_status(162, "Historical data request pacing violation") == 429);
    CHECK(H::error_status(162, "Historical Market Data Service error message:HMDS query returned no data: TESTA") == 204);
    CHECK(H::error_status(162, "Historical Market Data Service error message:Time length exceed max.") == 413);
    CHECK(H::error_status(162, "Historical Market Data Service error message:No market data permissions for NYSE STK") == 403);
    CHECK(H::error_status(200, "No security definition has been found") == 404);
    CHECK(H::error_status(354, "Requested market data is not subscribed") == 403);
    CHECK(H::error_status(504, "Not connected") == 0);
    CHECK_FALSE(H::error_status(2106, "HMDS data farm connection is OK"));
    CHECK_FALSE(H::error_status(366, "No historical data query found for ticker id"));
    CHECK(H::fetch_error(204) == market::FetchError::NoData);
    CHECK(H::fetch_error(403) == market::FetchError::NotEntitled);
    CHECK(H::fetch_error(404) == market::FetchError::UnknownSymbol);
    CHECK(H::fetch_error(0) == market::FetchError::Disconnected);
}

TEST_CASE("a history fetch asks the head timestamp once, then TRADES bars in UTC, trimmed to the range", "[ib][history]") {
    IbRig rig;
    const Millis t0 = minute_floor(QDateTime::currentMSecsSinceEpoch() - 3 * kDay);
    const qint64 head_secs = (t0 - 400 * kDay) / 1000;
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) == "87") rig.server.send_frame({"88", f.value(1), num(head_secs)});
        if (f.value(0) == "20")
            rig.server.send_frame(bars_frame(f.value(1), {{(t0 - kMin) / 1000, 1, 1, 1, 1, 1},      // before the range
                                                          {t0 / 1000, 10, 11, 9, 10.5, 100},
                                                          {(t0 + kMin) / 1000, 10.5, 12, 10, 11, 200},
                                                          {(t0 + 2 * kHour) / 1000, 1, 1, 1, 1, 1}}));  // at `to`: outside
    };
    const Instrument in = rig.stock("TESTA");
    const auto r = rig.fetch(in, SourceInterval::M1, t0, t0 + 2 * kHour);
    REQUIRE(r.ok());
    REQUIRE(r.bars.size() == 2);
    CHECK(r.bars[0].t == t0);
    CHECK(r.bars[0].c == 10.5);
    CHECK(r.bars[1].t == t0 + kMin);
    CHECK(r.bars[1].v == 200);

    const auto head = rig.sent("87");
    REQUIRE(head.size() == 1);
    CHECK(head[0].value(15) == "0");       // useRTH 0: extended hours
    CHECK(head[0].value(16) == "TRADES");
    CHECK(head[0].value(17) == "2");       // formatDate 2: epoch seconds
    const auto hist = rig.sent("20");
    REQUIRE(hist.size() == 1);
    CHECK(hist[0].value(2) == num(rig.con_ids.value("TESTA")));  // asked by contract id
    CHECK(hist[0].value(15) == ib::IbHistoryProvider::end_time(t0 + 2 * kHour));
    CHECK(hist[0].value(16) == "1 min");
    CHECK(hist[0].value(17) == "7200 S");
    CHECK(hist[0].value(18) == "0");
    CHECK(hist[0].value(19) == "TRADES");
    CHECK(hist[0].value(20) == "2");
    CHECK(hist[0].value(21) == "0");       // not keepUpToDate
    // The head timestamp is kept on the instrument row.
    CHECK(rig.stores.market->instrument_earliest(in.id) == head_secs * 1000);

    // Another range: bars only, the head timestamp is known.
    const auto r2 = rig.fetch(in, SourceInterval::M5, t0 - kDay, t0 - kDay + 4 * kHour);
    CHECK(rig.sent("87").size() == 1);
    CHECK(rig.sent("20").size() == 2);
    CHECK(rig.sent("20").back().value(16) == "5 mins");
    CHECK(r2.error == market::FetchError::NoData);  // the scripted bars fall outside this range
}

TEST_CASE("a range before the head timestamp is answered empty without asking for bars", "[ib][history]") {
    IbRig rig;
    const Millis t0 = minute_floor(QDateTime::currentMSecsSinceEpoch() - 10 * kDay);
    const Millis earliest = t0 + kDay;
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) == "87") rig.server.send_frame({"88", f.value(1), num(earliest / 1000)});
        if (f.value(0) == "20") rig.server.send_frame(bars_frame(f.value(1), {{(earliest + kHour) / 1000, 5, 5, 5, 5, 5}}));
    };
    const Instrument in = rig.stock("NEWCO");
    const auto before = rig.fetch(in, SourceInterval::M1, t0, t0 + 2 * kHour);
    CHECK(before.error == market::FetchError::NoData);
    CHECK(rig.sent("20").isEmpty());
    // A range that straddles it is asked from the head timestamp on.
    const auto across = rig.fetch(in, SourceInterval::M1, t0, earliest + 2 * kHour);
    REQUIRE(across.ok());
    REQUIRE(rig.sent("20").size() == 1);
    CHECK(rig.sent("20")[0].value(17) == ib::IbHistoryProvider::duration(earliest, earliest + 2 * kHour, SourceInterval::M1));
    CHECK(rig.sent("87").size() == 1);
}

TEST_CASE("a range IB calls too large is halved, both halves merged, and later ranges are smaller", "[ib][history]") {
    IbRig rig;
    const Millis t0 = minute_floor(QDateTime::currentMSecsSinceEpoch() - 5 * kDay);
    int hist = 0;
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) == "87") rig.server.send_frame({"88", f.value(1), num((t0 - 1000 * kDay) / 1000)});
        if (f.value(0) != "20") return;
        if (++hist == 1) {
            rig.server.send_frame(error_frame(f.value(1), 162, "Historical Market Data Service error message:Time length exceed max."));
            return;
        }
        rig.server.send_frame(bars_frame(f.value(1), {{(t0 + kHour) / 1000, 1, 2, 1, 2, 10}, {(t0 + kDay + kHour) / 1000, 2, 3, 2, 3, 20}}));
    };
    const auto r = rig.fetch(rig.stock("BIGR"), SourceInterval::M1, t0, t0 + 2 * kDay);
    REQUIRE(r.ok());
    REQUIRE(r.bars.size() == 2);  // one from each half (each half keeps its own range)
    CHECK(r.bars[0].t == t0 + kHour);
    CHECK(r.bars[1].t == t0 + kDay + kHour);
    CHECK(rig.sent("20").size() == 3);
    CHECK(rig.history->max_range_days(SourceInterval::M1) == 1);
}

TEST_CASE("a pacing refusal pauses the IB scheduler and the request is sent again", "[ib][history]") {
    IbRig rig;
    auto rules = rig.history->scheduler().rules();
    rules.default_pause_s = 1;
    rig.history->scheduler().set_rules(rules);
    auto limits = rig.history->pacer().limits();
    limits.identical_ms = 100;
    rig.history->pacer().set_limits(limits);
    const Millis t0 = minute_floor(QDateTime::currentMSecsSinceEpoch() - 2 * kDay);
    int hist = 0;
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) == "87") rig.server.send_frame({"88", f.value(1), num((t0 - 100 * kDay) / 1000)});
        if (f.value(0) != "20") return;
        if (++hist == 1) rig.server.send_frame(error_frame(f.value(1), 162, "Historical data request pacing violation"));
        else rig.server.send_frame(bars_frame(f.value(1), {{t0 / 1000, 1, 1, 1, 1, 1}}));
    };
    const auto r = rig.fetch(rig.stock("PACE"), SourceInterval::M1, t0, t0 + kHour);
    REQUIRE(r.ok());
    REQUIRE(rig.sent("20").size() == 2);
    CHECK(rig.sent_at("20", 1) - rig.sent_at("20", 0) >= 900);  // after the pause
    CHECK(rig.sent("20")[0].mid(2) == rig.sent("20")[1].mid(2));  // the same request again
}

TEST_CASE("a short range of daily bars is asked for with a day to spare", "[ib][history]") {
    // IB counts a duration back from its end in trading days: "1 D" up to a morning could leave out the day before.
    IbRig rig;
    const QDate day(2026, 12, 9);
    const Millis from = rig.cal.daily_bar_time("US", day), to = from + 23 * kHour;
    QByteArray asked;
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) == "87") rig.server.send_frame({"88", f.value(1), num((from - 100 * kDay) / 1000)});
        if (f.value(0) != "20") return;
        for (const auto& x : f)
            if (x.endsWith(" D")) asked = x;
        QList<QByteArray> r{"17", f.value(1), "start", "end", "2"};
        for (const QByteArray d : {"20261208", "20261209"}) r << d << "1" << "2" << "0.5" << "1.5" << "100" << "1.5" << "10";
        rig.server.send_frame(r);
    };
    const auto r = rig.fetch(rig.stock("DAYS"), SourceInterval::D1, from, to);
    CHECK(asked == "2 D");
    REQUIRE(r.bars.size() == 1);  // the spare day isn't passed on
    CHECK(r.bars[0].t == from);
}

TEST_CASE("a chart's fetch goes at once while background fetches wait, and raising one lets it go", "[ib][history]") {
    IbRig rig;
    auto limits = rig.history->pacer().limits();
    limits.background_max = 1;
    rig.history->pacer().set_limits(limits);
    const Millis t0 = minute_floor(QDateTime::currentMSecsSinceEpoch() - 2 * kDay);
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) == "87") rig.server.send_frame({"88", f.value(1), num((t0 - 100 * kDay) / 1000)});
        if (f.value(0) == "20") rig.server.send_frame(bars_frame(f.value(1), {{t0 / 1000, 1, 1, 1, 1, 1}}));
    };
    REQUIRE(rig.fetch(rig.stock("FIRST"), SourceInterval::M1, t0, t0 + kHour).ok());  // the background share is used up
    const Instrument slow = rig.stock("SLOW"), other = rig.stock("OTHER");
    std::optional<market::FetchResult> a, b;
    rig.history->fetch(slow, SourceInterval::M1, t0, t0 + kHour, market::PanelRefresh, [&](auto x) { a = x; });
    rig.history->fetch(other, SourceInterval::M1, t0, t0 + kHour, market::PanelRefresh, [&](auto x) { b = x; });
    REQUIRE(wait_for([&] { return rig.history->scheduler().queued() == 2; }));
    swa_test::spin(200);
    CHECK(rig.history->scheduler().queued() == 2);
    CHECK_FALSE(a);
    CHECK(rig.fetch(rig.stock("CHART"), SourceInterval::M1, t0, t0 + kHour).ok());
    CHECK_FALSE(a);
    // Both of its requests go: the head timestamp that was waiting, and the bars asked for after it.
    rig.history->raise_priority(slow, market::Interactive);
    REQUIRE(wait_for([&] { return a.has_value(); }));
    CHECK(a->ok());
    CHECK_FALSE(b);  // another symbol's stays where it was
    CHECK(rig.history->scheduler().queued() == 1);
    // Raised right after it was asked for, before anything is queued: the same.
    const Instrument quick = rig.stock("QUICK");
    std::optional<market::FetchResult> c;
    rig.history->fetch(quick, SourceInterval::M1, t0, t0 + kHour, market::PanelRefresh, [&](auto x) { c = x; });
    rig.history->raise_priority(quick, market::Interactive);
    REQUIRE(wait_for([&] { return c.has_value(); }));
    CHECK(c->ok());
}

TEST_CASE("a history fetch waits for the connection, and fails clearly without one", "[ib][history]") {
    SECTION("the connection comes") {
        IbRig rig({}, false);
        const Millis t0 = minute_floor(QDateTime::currentMSecsSinceEpoch() - 2 * kDay);
        rig.script = [&](const QList<QByteArray>& f) {
            if (f.value(0) == "87") rig.server.send_frame({"88", f.value(1), num((t0 - 100 * kDay) / 1000)});
            if (f.value(0) == "20") rig.server.send_frame(bars_frame(f.value(1), {{t0 / 1000, 1, 1, 1, 1, 1}}));
        };
        std::optional<market::FetchResult> r;
        rig.history->fetch(rig.stock("EARLY"), SourceInterval::M1, t0, t0 + kHour, market::Interactive, [&](auto x) { r = x; });
        swa_test::spin(100);
        CHECK_FALSE(r);
        rig.connect();
        REQUIRE(wait_for([&] { return r.has_value(); }));
        CHECK(r->ok());
    }
    SECTION("it does not") {
        IbRig rig({}, false);
        rig.history->set_wait_for_connection_ms(150);
        std::optional<market::FetchResult> r;
        rig.history->fetch(rig.stock("LATE"), SourceInterval::M1, 0, kHour, market::Interactive, [&](auto x) { r = x; });
        REQUIRE(wait_for([&] { return r.has_value(); }));
        CHECK(r->error == market::FetchError::Disconnected);
    }
}

TEST_CASE("unknown contracts and option history are answered without asking for bars", "[ib][history]") {
    IbRig rig;
    const auto unknown = rig.fetch(rig.stock("NOPE"), SourceInterval::D1, 0, kDay * 10);
    CHECK(unknown.error == market::FetchError::UnknownSymbol);
    Instrument opt;
    opt.code = "TESTA261218C00050000";
    opt.kind = InstrumentKind::Option;
    opt.id = 99;
    const auto o = rig.fetch(opt, SourceInterval::M1, 0, kHour);
    CHECK(o.error == market::FetchError::Unavailable);  // deferred (plan, Phase 5)
    CHECK(rig.sent("20").isEmpty());
    CHECK(rig.sent("87").isEmpty());
}

// ================================================================ live
TEST_CASE("a watched stock is one reqMktData line with RT Trade Volume; ticks become trades, quotes and session stats", "[ib][live]") {
    IbRig rig;
    const Instrument in = rig.stock("TESTA");
    std::vector<hub::TradeEvent> trades;
    std::vector<hub::QuoteEvent> quotes;
    std::vector<hub::SessionStats> sessions;
    std::vector<hub::FeedStatus> feed;
    auto s1 = rig.hub.subscribe(hub::TradeTopic{in.id}, &rig.ctx, [&](const hub::TradeEvent& e) { trades.push_back(e); }, hub::Throttle::ordered());
    auto s2 = rig.hub.subscribe(hub::QuoteTopic{in.id}, &rig.ctx, [&](const hub::QuoteEvent& e) { quotes.push_back(e); }, hub::Throttle::ordered());
    auto s3 = rig.hub.subscribe(hub::SessionTopic{in.id}, &rig.ctx, [&](const hub::SessionStats& e) { sessions.push_back(e); }, hub::Throttle::ordered());
    auto s4 = rig.hub.subscribe(hub::FeedStatusTopic{in.id}, &rig.ctx, [&](const hub::FeedStatus& e) { feed.push_back(e); }, hub::Throttle::ordered());

    rig.apply({demand(in, hub::WatchlistDemand, market::Trades | market::Quotes | market::SessionBar)});
    REQUIRE(wait_for([&] { return rig.sent("1").size() == 1; }));
    const auto req = rig.sent("1")[0];
    CHECK(req.value(16) == "375");  // RT Trade Volume (tick 77): no unreportable trades, unlike RTVolume (233)
    CHECK(req.value(17) == "0");    // streaming, not a snapshot
    CHECK(req.value(18) == "0");    // never a regulatory snapshot
    // Delayed data where there is no subscription: the session's market data type went out first.
    REQUIRE(rig.sent("59").size() == 1);
    CHECK(rig.sent("59")[0].value(2) == "3");
    CHECK(rig.sent_at("59") < rig.sent_at("1"));
    CHECK(rig.live->states().value(in.id) == market::SubState::Desired);

    const QByteArray id = req.value(2);
    const qint64 trade_ms = QDateTime::currentMSecsSinceEpoch() - 1000;
    rig.server.send_frame({"81", id, "0.01", "9c0001", "3"});  // tickReqParams: accepted
    rig.server.send_frame({"1", "6", id, "1", "100.5", "200", "0"});
    rig.server.send_frame({"1", "6", id, "2", "100.6", "300", "0"});
    rig.server.send_frame({"2", "6", id, "0", "250"});
    rig.server.send_frame({"1", "6", id, "9", "99", "0", "0"});    // previous close
    rig.server.send_frame({"1", "6", id, "14", "100", "0", "0"});  // open
    rig.server.send_frame({"2", "6", id, "8", "123456"});          // the session's volume
    rig.server.send_frame({"46", "6", id, "77", "100.55;100;" + num(trade_ms) + ";120000;100.5;false"});  // its total: not used
    rig.server.send_frame({"1", "6", id, "4", "100.55", "100", "0"});  // last: with RT Trade Volume flowing, not a second trade
    REQUIRE(wait_for([&] { return !trades.empty() && sessions.size() >= 3 && quotes.size() >= 3; }));
    swa_test::spin(100);
    CHECK(rig.live->states().value(in.id) == market::SubState::Acknowledged);
    REQUIRE(!feed.empty());
    CHECK(feed.back().state == "live");
    REQUIRE(trades.size() == 1);
    CHECK(trades[0].price == 100.55);
    CHECK(trades[0].size == 100);
    CHECK(trades[0].time == trade_ms);
    CHECK(trades[0].provider == "ib");
    CHECK(trades[0].origin == hub::FieldOrigin::Stream);
    CHECK(quotes.back().bid == 100.5);
    CHECK(quotes.back().ask == 100.6);
    CHECK(quotes.back().bid_size == 250);
    const auto& st = sessions.back();
    CHECK(st.open == 100);
    CHECK(st.previous_close == 99);
    CHECK(st.last == 100.55);
    CHECK(st.volume == 123456);
    CHECK(rig.live->lines_used() == 1);
}

TEST_CASE("delayed data is labelled delayed and still fills the fields", "[ib][live]") {
    IbRig rig;
    const Instrument in = rig.stock("SLOW");
    std::vector<hub::FeedStatus> feed;
    std::vector<hub::TradeEvent> trades;
    auto s1 = rig.hub.subscribe(hub::FeedStatusTopic{in.id}, &rig.ctx, [&](const hub::FeedStatus& e) { feed.push_back(e); }, hub::Throttle::ordered());
    auto s2 = rig.hub.subscribe(hub::TradeTopic{in.id}, &rig.ctx, [&](const hub::TradeEvent& e) { trades.push_back(e); }, hub::Throttle::ordered());
    rig.apply({demand(in, hub::WatchlistDemand, market::Trades | market::SessionBar)});
    REQUIRE(wait_for([&] { return rig.sent("1").size() == 1; }));
    const QByteArray id = rig.sent("1")[0].value(2);
    rig.server.send_frame(error_frame(id, 10167, "Requested market data is not subscribed. Displaying delayed market data."));
    rig.server.send_frame({"58", "1", id, "3"});
    rig.server.send_frame({"81", id, "0.01", "9c0001", "3"});
    rig.server.send_frame({"1", "6", id, "68", "42.5", "0", "0"});  // delayed last: no RTVolume, so it is the trade
    REQUIRE(wait_for([&] { return !trades.empty(); }));
    swa_test::spin(50);
    REQUIRE(!feed.empty());
    CHECK(feed.back().state == "delayed");
    CHECK(trades[0].price == 42.5);
    CHECK(trades[0].updates == hub::TradeUpdatesLast);  // no size: never counted as volume
    CHECK_FALSE(rig.live->not_entitled(in.id));
}

TEST_CASE("delayed bid and ask are flagged delayed on the quote and in the snapshot; real-time ones are not", "[ib][live][quotes]") {
    IbRig rig;
    const Instrument in = rig.stock("SLOW");
    std::vector<hub::QuoteEvent> quotes;
    auto sub = rig.hub.subscribe(hub::QuoteTopic{in.id}, &rig.ctx, [&](const hub::QuoteEvent& e) { quotes.push_back(e); }, hub::Throttle::ordered());
    history::QuoteService service(rig.hub, rig.cal);
    service.watch(in);
    rig.apply({demand(in, hub::WatchlistDemand, market::Quotes)});
    REQUIRE(wait_for([&] { return rig.sent("1").size() == 1; }));
    const QByteArray id = rig.sent("1")[0].value(2);

    // No real-time subscription: IB says delayed (market data type 3) and sends the delayed bid and ask ticks.
    rig.server.send_frame({"58", "1", id, "3"});
    rig.server.send_frame({"1", "6", id, "66", "42.4", "0", "0"});
    rig.server.send_frame({"1", "6", id, "67", "42.6", "0", "0"});
    REQUIRE(wait_for([&] { return !quotes.empty() && quotes.back().ask == 42.6; }));
    CHECK(quotes.back().delayed);
    CHECK(quotes.back().provider == "ib");
    REQUIRE(wait_for([&] { return service.snapshot(in.id) && service.snapshot(in.id)->quote_delayed && service.snapshot(in.id)->ask == 42.6; }));

    // A real-time subscription (market data type 1) and a real-time bid: not delayed any more, on the quote and the snapshot.
    rig.server.send_frame({"58", "1", id, "1"});
    rig.server.send_frame({"1", "6", id, "1", "42.5", "0", "0"});
    REQUIRE(wait_for([&] { return quotes.back().bid == 42.5; }));
    CHECK_FALSE(quotes.back().delayed);
    REQUIRE(wait_for([&] { return service.snapshot(in.id) && service.snapshot(in.id)->bid == 42.5; }));
    CHECK_FALSE(service.snapshot(in.id)->quote_delayed);
}

TEST_CASE("changing demand cancels only the changed lines, then requests the new ones after a short gap", "[ib][live]") {
    IbRig rig;
    const Instrument a = rig.stock("AAA"), b = rig.stock("BBB"), c = rig.stock("CCC");
    rig.apply({demand(a, hub::WatchlistDemand, market::Trades), demand(b, hub::WatchlistDemand, market::Trades)});
    REQUIRE(wait_for([&] { return rig.sent("1").size() == 2; }));
    QHash<QByteArray, QByteArray> id_of;  // symbol -> request id
    for (const auto& f : rig.sent("1")) id_of.insert(f.value(4), f.value(2));
    rig.apply({demand(c, hub::WatchlistDemand, market::Trades)}, {a.id});
    REQUIRE(wait_for([&] { return rig.sent("1").size() == 3; }));
    REQUIRE(rig.sent("2").size() == 1);
    CHECK(rig.sent("2")[0].value(2) == id_of.value("AAA"));  // only A's line
    CHECK(rig.sent("1")[2].value(4) == "CCC");               // B is never asked again
    CHECK(rig.sent_at("1", 2) - rig.sent_at("2") >= 150);    // the new line waits for the cancel to settle
    CHECK(rig.live->cancels_sent() == 1);
}

TEST_CASE("charts get tick-by-tick while the small pool has room; the rest stay on RT Trade Volume", "[ib][live]") {
    IbRig rig;
    QVector<Instrument> charts;
    for (const char* s : {"CHA", "CHB", "CHC", "CHD"}) charts.push_back(rig.stock(s));
    std::vector<hub::TradeEvent> trades;
    auto sub = rig.hub.subscribe(hub::TradeTopic{charts[0].id}, &rig.ctx, [&](const hub::TradeEvent& e) { trades.push_back(e); },
                                 hub::Throttle::ordered());
    QVector<market::LiveDemand> ds;
    for (const auto& in : charts) ds.push_back(demand(in, hub::ChartDemand, market::Trades | market::SessionBar));
    rig.apply(ds);
    REQUIRE(wait_for([&] { return rig.sent("97").size() == 3 && rig.sent("1").size() == 4; }));
    swa_test::spin(100);
    CHECK(rig.sent("97").size() == ib::IbLiveProvider::kTickByTick);
    CHECK(rig.sent("97")[0].value(14) == "Last");  // not AllLast: its combo, derivative and average-price trades
    CHECK(rig.live->tick_by_tick().size() == 3);
    CHECK_FALSE(rig.live->tick_by_tick().contains(charts[3].id));

    // On tick-by-tick, RT Trade Volume trades are ignored and every tick-by-tick trade counts.
    QByteArray mkt, tbt;
    for (const auto& f : rig.sent("1"))
        if (f.value(4) == "CHA") mkt = f.value(2);
    for (const auto& f : rig.sent("97"))
        if (f.value(3) == "CHA") tbt = f.value(1);
    REQUIRE(!mkt.isEmpty());
    REQUIRE(!tbt.isEmpty());
    const qint64 secs = QDateTime::currentSecsSinceEpoch();
    rig.server.send_frame({"46", "6", mkt, "77", "50;10;" + num(secs * 1000) + ";1000;50;false"});
    rig.server.send_frame({"99", tbt, "1", num(secs), "50.25", "7", "0", "NYSE", ""});
    REQUIRE(wait_for([&] { return !trades.empty(); }));
    swa_test::spin(100);
    REQUIRE(trades.size() == 1);
    CHECK(trades[0].price == 50.25);
    CHECK(trades[0].size == 7);
    CHECK(trades[0].time == secs * 1000);
    CHECK(trades[0].updates == hub::TradeUpdatesAll);
    CHECK(trades[0].last == 50.25);

    // An AllLast print (never asked for) is ignored; a print IB marks unreported (attribute 2) adds volume
    // only: it moves neither a bar's prices nor the last price.
    rig.server.send_frame({"99", tbt, "2", num(secs), "49", "3", "0", "NYSE", ""});
    rig.server.send_frame({"99", tbt, "1", num(secs), "48.5", "4", "2", "NYSE", ""});
    REQUIRE(wait_for([&] { return trades.size() >= 2; }));
    swa_test::spin(100);
    REQUIRE(trades.size() == 2);
    CHECK(trades[1].price == 48.5);
    CHECK(trades[1].size == 4);
    CHECK(trades[1].updates == hub::TradeUpdatesVolume);
    CHECK(std::isnan(trades[1].last));

    // A chart closes: its tick-by-tick is cancelled and the next chart gets it.
    rig.apply({}, {charts[0].id});
    REQUIRE(wait_for([&] { return rig.sent("97").size() == 4; }));
    CHECK(rig.sent("98").size() == 1);
    CHECK(rig.live->tick_by_tick().contains(charts[3].id));

    // IB refuses a tick-by-tick request: that chart falls back to RT Trade Volume and the pool shrinks.
    rig.server.send_frame(error_frame(rig.sent("97")[3].value(1), 10190, "Max number of tick-by-tick requests has been reached."));
    REQUIRE(wait_for([&] { return rig.live->tick_by_tick_capacity() == 2; }));
    CHECK_FALSE(rig.live->tick_by_tick().contains(charts[3].id));
}

TEST_CASE("keepUpToDate: empty end time, a later minute finalises the forming one, late updates are ignored, an ending error restarts it",
          "[ib][live]") {
    IbRig rig;
    rig.live->set_restart_bars_ms(100);
    auto limits = rig.history->pacer().limits();
    limits.identical_ms = 50;  // the restart is an identical request
    rig.history->pacer().set_limits(limits);
    const Instrument in = rig.stock("BARS");
    std::vector<hub::LiveBar> bars;
    auto sub = rig.hub.subscribe(hub::LiveBarTopic{in.id}, &rig.ctx, [&](const hub::LiveBar& b) { bars.push_back(b); }, hub::Throttle::ordered());
    rig.apply({demand(in, hub::ChartDemand, market::Trades | market::FinalBars)});
    REQUIRE(wait_for([&] { return rig.sent("20").size() == 1; }));
    const auto req = rig.sent("20")[0];
    CHECK(req.value(15).isEmpty());  // keepUpToDate: no end time
    CHECK(req.value(16) == "1 min");
    CHECK(req.value(19) == "TRADES");
    CHECK(req.value(21) == "1");
    const QByteArray id = req.value(1);
    const qint64 m0 = minute_floor(QDateTime::currentMSecsSinceEpoch()) / 1000 - 600;
    rig.server.send_frame(bars_frame(id, {{m0, 1, 1, 1, 1, 1}, {m0 + 60, 2, 2, 2, 2, 2}}));  // m0 + 60 is forming
    rig.server.send_frame(update_frame(id, m0 + 60, 2, 2.5, 2.6, 1.9, 30));                 // still forming
    rig.server.send_frame(update_frame(id, m0 + 120, 2.5, 2.7, 2.8, 2.4, 5));               // a later minute
    rig.server.send_frame(update_frame(id, m0 + 60, 9, 9, 9, 9, 9));                        // late: ignored
    rig.server.send_frame(update_frame(id, m0 + 180, 2.7, 2.9, 3.0, 2.6, 8));
    REQUIRE(wait_for([&] { return bars.size() >= 7; }));
    swa_test::spin(100);
    REQUIRE(bars.size() == 7);
    for (const auto& b : bars) {
        CHECK(b.feed == "ib");
        CHECK(b.provider == "ib");
        CHECK(b.final == (b.bar.status == 0));
        CHECK_FALSE(b.from_trades);
    }
    // The first answer: its finished minute (stored by HistoryService) and the one still forming.
    CHECK(bars[0].final);
    CHECK(bars[0].bar.t == m0 * 1000);
    CHECK(bars[0].bar.c == 1);
    CHECK_FALSE(bars[1].final);
    CHECK(bars[1].bar.t == (m0 + 60) * 1000);
    CHECK(bars[1].bar.c == 2);
    // Updates of the forming minute.
    CHECK_FALSE(bars[2].final);
    CHECK(bars[2].bar.t == (m0 + 60) * 1000);
    CHECK(bars[2].bar.c == 2.5);
    CHECK(bars[2].bar.h == 2.6);
    CHECK(bars[2].bar.v == 30);
    CHECK(bars[3].final);
    CHECK(bars[3].bar.t == (m0 + 60) * 1000);
    CHECK(bars[3].bar.c == 2.5);  // the last update of that minute, not the late one
    CHECK(bars[3].bar.h == 2.6);
    CHECK(bars[3].bar.v == 30);
    CHECK_FALSE(bars[4].final);
    CHECK(bars[4].bar.t == (m0 + 120) * 1000);
    CHECK(bars[4].bar.c == 2.7);
    CHECK(bars[5].final);
    CHECK(bars[5].bar.t == (m0 + 120) * 1000);
    CHECK_FALSE(bars[6].final);
    CHECK(bars[6].bar.t == (m0 + 180) * 1000);
    CHECK(bars[6].bar.c == 2.9);

    // The stream ends with an error: the gap is fetched again and the stream restarts.
    rig.server.send_frame(error_frame(id, 162, "Historical Market Data Service error message:API historical data query cancelled: 1"));
    REQUIRE(wait_for([&] { return rig.sent("20").size() == 2; }));
    CHECK(rig.sent("20")[1].value(21) == "1");
    REQUIRE(wait_for([&] { return bars.size() == 8; }));
    CHECK(bars[7].refetch);
    CHECK(bars[7].bar.t == (m0 + 180) * 1000);  // from the minute after the last finished one

    // The restarted stream's first answer: only the minutes after the last finished one are new.
    const QByteArray id2 = rig.sent("20")[1].value(1);
    rig.server.send_frame(bars_frame(id2, {{m0 + 120, 7, 7, 7, 7, 7}, {m0 + 180, 3, 3.1, 2.9, 3, 9}, {m0 + 240, 3, 3, 3, 3, 1}}));
    REQUIRE(wait_for([&] { return bars.size() >= 10; }));
    swa_test::spin(100);
    REQUIRE(bars.size() == 10);
    CHECK(bars[8].final);
    CHECK(bars[8].bar.t == (m0 + 180) * 1000);
    CHECK(bars[8].bar.c == 3);
    CHECK_FALSE(bars[9].final);
    CHECK(bars[9].bar.t == (m0 + 240) * 1000);
}

TEST_CASE("snapshots carry no generic ticks, publish what they got, and fail at their deadline", "[ib][live]") {
    IbRig rig;
    const Instrument a = rig.stock("SNA"), b = rig.stock("SNB");
    std::vector<hub::TradeEvent> trades;
    std::vector<hub::SessionStats> sessions;
    auto s1 = rig.hub.subscribe(hub::TradeTopic{a.id}, &rig.ctx, [&](const hub::TradeEvent& e) { trades.push_back(e); }, hub::Throttle::ordered());
    auto s2 = rig.hub.subscribe(hub::SessionTopic{a.id}, &rig.ctx, [&](const hub::SessionStats& e) { sessions.push_back(e); }, hub::Throttle::ordered());
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) != "1" || f.value(4) != "SNA") return;  // SNB never answers
        const QByteArray id = f.value(2);
        rig.server.send_frame({"1", "6", id, "4", "77.5", "10", "0"});
        rig.server.send_frame({"1", "6", id, "9", "76", "0", "0"});
        rig.server.send_frame({"57", "1", id});
    };
    std::optional<QVector<market::SnapshotResult>> results;
    rig.live->snapshot({a, b}, market::Trades | market::SessionBar, QDateTime::currentMSecsSinceEpoch() + 400,
                       [&](QVector<market::SnapshotResult> r) { results = r; });
    REQUIRE(wait_for([&] { return results.has_value(); }));
    REQUIRE(rig.sent("1").size() == 2);
    for (const auto& f : rig.sent("1")) {
        CHECK(f.value(16).isEmpty());  // IB refuses generic ticks in a snapshot (error 321)
        CHECK(f.value(17) == "1");
        CHECK(f.value(18) == "0");
    }
    REQUIRE(results->size() == 2);
    for (const auto& r : *results) {
        if (r.id == a.id) CHECK(r.ok);
        else CHECK_FALSE(r.ok);
    }
    REQUIRE(wait_for([&] { return !trades.empty() && !sessions.empty(); }));
    CHECK(trades[0].price == 77.5);
    CHECK(trades[0].origin == hub::FieldOrigin::Snapshot);
    CHECK(sessions.back().previous_close == 76);
    CHECK(sessions.back().origin == hub::FieldOrigin::Snapshot);
    // The unanswered one was cancelled, so it holds no line.
    REQUIRE(wait_for([&] { return rig.sent("2").size() == 1; }));
    QByteArray b_id;
    for (const auto& f : rig.sent("1"))
        if (f.value(4) == "SNB") b_id = f.value(2);
    CHECK(rig.sent("2")[0].value(2) == b_id);
    CHECK(rig.live->lines_used() == 0);
    CHECK(rig.live->snapshot_batch_max() == 1);
}

TEST_CASE("error 101 lowers the line capacity for the session, keeps it only away from churn and never below 10", "[ib][live]") {
    auto run = [](int lines, int refuse_from, bool churn) {
        ib::IbLiveProvider::Options lo;
        lo.lines = lines;
        auto rig = std::make_unique<IbRig>(lo);
        int seen = 0;
        rig->script = [&rig, &seen, refuse_from](const QList<QByteArray>& f) {
            if (f.value(0) != "1") return;
            if (++seen >= refuse_from) rig->server.send_frame(error_frame(f.value(2), 101, "Max number of tickers has been reached"));
            else rig->server.send_frame({"81", f.value(2), "0.01", "9c0001", "3"});
        };
        int pool_changes = 0;
        rig->live->set_pools_listener([&pool_changes] { ++pool_changes; });
        const int n = lines - ib::IbLiveProvider::kSnapshotLines;
        QVector<market::LiveDemand> ds;
        for (int i = 0; i < n; ++i) ds.push_back(demand(rig->stock(QString("L%1").arg(i)), hub::WatchlistDemand, market::Trades));
        if (churn) {  // a line cancelled just before
            rig->apply({demand(rig->stock("GONE"), hub::WatchlistDemand, market::Trades)});
            REQUIRE(wait_for([&] { return rig->sent("1").size() == 1; }));
            seen = 0;  // its line does not count towards the refusals
            rig->apply({}, {rig->stock("GONE").id});
        }
        rig->apply(ds);
        REQUIRE(wait_for([&] { return pool_changes > 0 && rig->live->capacity() == refuse_from - 1; }));
        swa_test::spin(100);
        return std::make_pair(rig->live->capacity(), rig->stores.user->setting(store::keys::ib_learned_lines.name).toString());
    };
    SECTION("kept") {
        const auto [cap, kept] = run(20, 13, false);
        CHECK(cap == 12);
        CHECK(kept == "20:12");
    }
    SECTION("not kept during churn") {
        const auto [cap, kept] = run(20, 13, true);
        CHECK(cap == 12);
        CHECK(kept.isEmpty());
    }
    SECTION("not kept below the floor") {
        const auto [cap, kept] = run(12, 5, false);
        CHECK(cap == 4);
        CHECK(kept.isEmpty());
    }
}

TEST_CASE("a capacity kept from an earlier session applies only for the same configured number of lines", "[ib][live]") {
    {
        IbRig rig({}, false);
        rig.stores.user->set_setting(store::keys::ib_learned_lines.name, "100:64");
        ib::IbLiveProvider::Options lo;
        ib::IbLiveProvider again(rig.client, *rig.contracts, rig.hub, rig.cal, lo, nullptr, rig.stores.user.get());
        CHECK(again.capacity() == 64);
        CHECK(again.pools().front().capacity == 64 - ib::IbLiveProvider::kSnapshotLines);
        lo.lines = 200;  // a Quote Booster later: the old value no longer applies
        ib::IbLiveProvider boosted(rig.client, *rig.contracts, rig.hub, rig.cal, lo, nullptr, rig.stores.user.get());
        CHECK(boosted.capacity() == 200);
    }
}

TEST_CASE("a symbol IB does not entitle is refused and frees its line", "[ib][live]") {
    IbRig rig;
    const Instrument in = rig.stock("NOENT");
    std::vector<hub::FeedStatus> feed;
    auto sub = rig.hub.subscribe(hub::FeedStatusTopic{in.id}, &rig.ctx, [&](const hub::FeedStatus& e) { feed.push_back(e); }, hub::Throttle::ordered());
    rig.apply({demand(in, hub::WatchlistDemand, market::Trades)});
    REQUIRE(wait_for([&] { return rig.sent("1").size() == 1; }));
    rig.server.send_frame(error_frame(rig.sent("1")[0].value(2), 354, "Requested market data is not subscribed."));
    REQUIRE(wait_for([&] { return rig.live->not_entitled(in.id); }));
    REQUIRE(wait_for([&] { return !feed.empty() && feed.back().state == "refused"; }));
    CHECK(rig.live->lines_used() == 0);
    CHECK(rig.live->states().value(in.id) == market::SubState::Suspended);
}

TEST_CASE("after a reconnect the market data type and the granted lines are requested again", "[ib][live]") {
    IbRig rig;
    const Instrument a = rig.stock("RCA"), b = rig.stock("RCB");
    rig.apply({demand(a, hub::WatchlistDemand, market::Trades), demand(b, hub::WatchlistDemand, market::Trades)});
    REQUIRE(wait_for([&] { return rig.sent("1").size() == 2; }));
    const quint64 before = rig.client.connections();
    rig.server.drop();
    REQUIRE(wait_for([&] { return rig.client.connections() > before && rig.sent("1").size() == 4; }));
    CHECK(rig.sent("59").size() == 2);
    QSet<QByteArray> again;
    for (int i = 2; i < 4; ++i) again.insert(rig.sent("1")[i].value(4));
    CHECK(again == QSet<QByteArray>{"RCA", "RCB"});
    CHECK(rig.live->lines_used() == 2);
}

TEST_CASE("the IB lines pool: charts with final bars cost two lines, snapshots keep four, the budget holds under load", "[ib][live]") {
    IbRig rig({}, false);
    auto& live = *rig.live;
    CHECK(live.pools().size() == 1);
    CHECK(live.pools().front().id == "lines");
    CHECK(live.pools().front().capacity == 96);
    Instrument stock = rig.stock("POOL");
    CHECK(live.stream_cost(demand(stock, hub::ChartDemand, market::Trades | market::FinalBars)).front().units == 2);
    CHECK(live.stream_cost(demand(stock, hub::WatchlistDemand, market::Trades | market::Quotes)).front().units == 1);
    CHECK(live.snapshot_cost(stock).front().pool == "lines");

    // The pool gate, simulated: 100 shared lines, a ticket, charts, a watchlist and a 400-contract expiry.
    market::ResourceAllocator alloc;
    alloc.set_chain_priority(hub::ChainDemand);
    alloc.set_pools(live.pools());
    alloc.set_cost([&live](const market::LiveDemand& d) { return live.stream_cost(d); });
    QVector<market::LiveDemand> ds;
    ds.push_back(demand(rig.stock("TICKET"), hub::TicketDemand, market::Trades | market::Quotes));
    for (int i = 0; i < 4; ++i) ds.push_back(demand(rig.stock(QString("CH%1").arg(i)), hub::ChartDemand, market::Trades | market::FinalBars));
    for (int i = 0; i < 60; ++i) ds.push_back(demand(rig.stock(QString("W%1").arg(i)), hub::WatchlistDemand, market::Trades));
    for (int i = 0; i < 400; ++i) {
        Instrument o;
        o.id = 100000 + i;
        o.kind = InstrumentKind::Option;
        o.code = QString("POOL261218C%1").arg(10000 + i * 500, 8, 10, QChar('0'));
        auto d = demand(o, hub::ChainDemand, market::Quotes);
        d.pinned = i < 30;
        ds.push_back(d);
    }
    auto budget = [&](const QVector<market::LiveDemand>& granted) {
        int used = 0;
        for (const auto& d : granted) used += live.stream_cost(d).front().units;
        return used;
    };
    auto granted_ids = [](const market::ResourceAllocator::Result& r) {
        QSet<InstrumentId> s;
        for (const auto& d : r.granted) s.insert(d.instrument.id);
        return s;
    };
    const auto r1 = alloc.allocate(ds);
    CHECK(budget(r1.granted) <= 96);
    CHECK_FALSE(r1.overflow.isEmpty());
    const auto g1 = granted_ids(r1);
    CHECK(g1.contains(ds[0].instrument.id));  // the ticket
    for (int i = 1; i <= 4; ++i) CHECK(g1.contains(ds[i].instrument.id));  // every chart
    // Allocating the same demand again changes nothing (no churn).
    CHECK(granted_ids(alloc.allocate(ds)) == g1);
    // A learned lower capacity: still within the budget, charts and the ticket first.
    alloc.set_pools({{"lines", 40}});
    const auto r2 = alloc.allocate(ds);
    CHECK(budget(r2.granted) <= 40);
    const auto g2 = granted_ids(r2);
    for (int i = 0; i <= 4; ++i) CHECK(g2.contains(ds[i].instrument.id));
    // A reconnect asks again only for what was granted.
    for (const auto& d : r2.granted) alloc.acknowledge(d.instrument.id);
    const auto again = alloc.on_reconnect();
    CHECK(again.size() == r2.granted.size());
}

// ================================================================ symbols, calendar, defaults
TEST_CASE("IB liquid hours become trading days", "[ib][calendar]") {
    const auto days = ib::parse_liquid_hours("20261124:0930-20261124:1600;20261126:CLOSED;20261127:0930-20261127:1300;"
                                             "20261130:0930-20261130:1200,20261130:1300-20261130:1600;junk;20261201:0400-20261202:0100");
    REQUIRE(days.size() == 5);
    CHECK(days[0].date == QDate(2026, 11, 24));
    CHECK(days[0].open_min == 9 * 60 + 30);
    CHECK(days[0].close_min == 16 * 60);
    CHECK(days[0].source == "ib");
    CHECK(days[1].closed());                    // Thanksgiving
    CHECK(days[2].close_min == 13 * 60);        // early close
    CHECK(days[3].open_min == 9 * 60 + 30);     // two sessions: first open, last close
    CHECK(days[3].close_min == 16 * 60);
    CHECK(days[4].close_min == 24 * 60);        // runs past midnight: the day's part
    CHECK(ib::is_new_york_zone("US/Eastern"));
    CHECK_FALSE(ib::is_new_york_zone("Europe/London"));
}

TEST_CASE("IB symbol matches keep US stocks in USD, in the app's symbol form", "[ib][symbols]") {
    ibproto::SymbolMatch m;
    m.contract.symbol = "BRK B";
    m.contract.sec_type = "STK";
    m.contract.currency = "USD";
    m.contract.primary_exchange = "NYSE";
    m.description = "Synthetic Holdings";
    auto in = ib::IbSymbolProvider::to_instrument(m);
    REQUIRE(in);
    CHECK(in->code == "BRK.B");
    CHECK(in->name == "Synthetic Holdings");
    CHECK(in->primary_exchange == "NYSE");
    m.contract.primary_exchange = "ARCA";
    CHECK(ib::IbSymbolProvider::to_instrument(m)->primary_exchange == "NYSE Arca");
    m.contract.currency = "EUR";
    CHECK_FALSE(ib::IbSymbolProvider::to_instrument(m));
    m.contract.currency = "USD";
    m.contract.primary_exchange = "PINK";
    CHECK_FALSE(ib::IbSymbolProvider::to_instrument(m));
    m.contract.primary_exchange = "NYSE";
    m.contract.sec_type = "OPT";
    CHECK_FALSE(ib::IbSymbolProvider::to_instrument(m));
}

TEST_CASE("a typed search asks reqMatchingSymbols at most once a second; a newer search replaces a waiting one", "[ib][symbols]") {
    IbRig rig;
    auto& symbols = *rig.symbols;
    rig.script = [&](const QList<QByteArray>& f) {
        if (f.value(0) != "81") return;
        rig.server.send_frame({"79", f.value(1), "2", "7001", "SYNA", "STK", "NASDAQ", "USD", "1", "OPT", "Synthetic A Inc", "",
                               "7002", "SYNB", "STK", "VALUE", "USD", "0", "Synthetic B (foreign)", ""});
    };
    std::optional<QVector<Instrument>> first, second, third;
    symbols.search("SYN", 10, [&](auto r) { first = r; });
    REQUIRE(wait_for([&] { return first.has_value(); }));
    REQUIRE(first->size() == 1);
    CHECK(first->front().code == "SYNA");
    CHECK(rig.sent("81")[0].value(2) == "SYN");
    symbols.search("SYNX", 10, [&](auto r) { second = r; });
    symbols.search("SYNY", 10, [&](auto r) { third = r; });
    REQUIRE(wait_for([&] { return second.has_value(); }, 500));
    CHECK(second->isEmpty());          // replaced while it waited for its turn
    CHECK(rig.sent("81").size() == 1);  // within the second: nothing sent yet
    REQUIRE(wait_for([&] { return third.has_value(); }, 3000));
    REQUIRE(rig.sent("81").size() == 2);
    CHECK(rig.sent("81")[1].value(2) == "SYNY");
    CHECK(symbols.requests_sent() == 2);
}

TEST_CASE("the IB instance provides history, live data, symbols and the option chain; its calendar waits for the connection",
          "[ib][calendar]") {
    swa_test::FakeIbServer server;
    REQUIRE(server.listen());
    server.on_frame = [&server](const QList<QByteArray>& f) {
        if (f.value(0) != "9") return;
        server.send_frame(details_frame(f.value(2).toInt(), f.value(4), 756733,
                                        "20261210:0930-20261210:1600;20261211:0930-20261211:1300;20261212:CLOSED"));
        server.send_frame({"52", "1", f.value(2)});
    };
    hub::DataHub hub;
    swa_test::TempStores ts;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    QObject parent;
    const auto e = ib::registry_entry();
    market::BrokerSettings s;
    s.values = {{"host", "127.0.0.1"}, {"port", server.port()}, {"client_id", 17}, {"auto_connect", true}};
    auto inst = e.create(s, market::BrokerContext{&hub, &cal, ts.user.get(), &parent, ts.market.get()});
    REQUIRE(inst);
    CHECK(inst->history());
    CHECK(inst->live());
    CHECK(inst->symbols());
    REQUIRE(inst->chain());  // Phase 6
    CHECK(e.provides(market::OptionChain));
    CHECK(inst->chain()->id() == "ib");
    CHECK(inst->history()->id() == "ib");
    std::optional<QVector<store::CalendarDay>> days;
    inst->fetch_calendar(QDate(2026, 12, 1), QDate(2026, 12, 11), [&](QVector<store::CalendarDay> d) { days = d; });
    swa_test::spin(50);
    CHECK_FALSE(days);  // not connected yet: it waits
    inst->start();
    REQUIRE(wait_for([&] { return days.has_value(); }));
    REQUIRE(days->size() == 2);  // the 12th is outside the range asked for
    CHECK(days->at(1).date == QDate(2026, 12, 11));
    CHECK(days->at(1).close_min == 13 * 60);
    inst->stop();
}

TEST_CASE("IB becomes the default for history and live data once it connects at start; an explicit choice is kept", "[ib][brokers]") {
    swa_test::TempStores ts;
    market::BrokerRegistry reg;
    market::BrokerEntry stub;  // stands in for Alpaca: configured, rank 1
    stub.id = "alpaca";
    stub.features = market::History | market::Live;
    stub.default_rank = 1;
    reg.add(stub);
    reg.add(ib::registry_entry());
    CHECK(reg.selected(market::History, *ts.user) == "alpaca");  // IB's default address alone is not a choice
    CHECK(reg.selected(market::Live, *ts.user) == "alpaca");
    ts.user->set_setting(market::BrokerRegistry::setting_name("ib", "auto_connect"), true);
    CHECK(reg.selected(market::History, *ts.user) == "ib");
    CHECK(reg.selected(market::Live, *ts.user) == "ib");
    market::BrokerRegistry::set_selected(market::Live, *ts.user, "alpaca");  // the owner's explicit choice
    CHECK(reg.selected(market::Live, *ts.user) == "alpaca");
    CHECK(reg.selected(market::History, *ts.user) == "ib");
}
