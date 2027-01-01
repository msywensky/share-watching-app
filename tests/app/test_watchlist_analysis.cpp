// SPDX-License-Identifier: Apache-2.0
// The Analysis tab below the watchlist (watchlist analysis plan WA3, decision 0025): its words, its bars and requests, and
// what it leaves alone while the market trades. The calculations are test_analysis's. Synthetic fixtures only (P21).
#include <catch_amalgamated.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QSplitter>
#include <QTabBar>
#include <QThread>

#include <atomic>
#include <iostream>

#include "test_support.hpp"
#include "watchlist_rig.hpp"

#include "ui/analysis_feed.hpp"
#include "ui/analysis_text.hpp"
#include "ui/analysis_widgets.hpp"
#include "ui/symbol_header.hpp"

using namespace swa_test;
using analysis::Cross;
using analysis::Drift;
using analysis::Frame;
using analysis::LevelKind;
using analysis::Phase;
using analysis::Reading;
using analysis::Readings;
using analysis::Why;
using Tab = ui::WatchlistDetails::Tab;

namespace {

constexpr Millis kMin = 60000;

// ---------------------------------------------------------------- readings as in the mockup
void level(Readings& r, LevelKind k, double p) { r.levels[size_t(k)] = Reading<double>::of(p); }

Readings full() {
    Readings r;
    r.phase = Phase::Open;
    r.session.trading_day = QDate(1970, 1, 1).daysTo(QDate(2026, 12, 4));
    r.as_of = utc_ms(2026, 12, 4, 18, 42);
    r.price = 247.83;
    for (auto& a : r.arrows) a = Reading<Cross>::of({2, 1});
    r.arrows[size_t(Frame::H4)] = Reading<Cross>::of({1, 2});
    r.hourly = Reading<Cross>::of({246.30, 244.95});
    r.daily = Reading<Cross>::of({240.12, 228.40});
    r.atr = Reading<double>::of(4.15);
    r.vwap = Reading<analysis::Vwap>::of({246.92, 0.76, Drift::Away});
    r.move = Reading<analysis::Move>::of({0.42, 0.25, false});
    r.pace = Reading<analysis::Pace>::of({1.0});
    r.range = Reading<analysis::DayRange>::of({3.32, 4.15});
    r.volume = Reading<analysis::Volume>::of({18.2e6, 13.0e6});
    const std::pair<LevelKind, double> levels[] = {
        {LevelKind::YearHigh, 260.10},       {LevelKind::DayHigh, 248.42},         {LevelKind::PreMarketHigh, 248.10},
        {LevelKind::PreviousHigh, 247.30},   {LevelKind::Vwap, 246.92},            {LevelKind::OpeningRangeHigh, 246.85},
        {LevelKind::WhipTop, 246.40},        {LevelKind::DayOpen, 245.90},         {LevelKind::PreviousClose, 245.69},
        {LevelKind::DayLow, 245.10},         {LevelKind::OpeningRangeLow, 245.10}, {LevelKind::PreMarketLow, 244.80},
        {LevelKind::WhipBottom, 244.20},     {LevelKind::PreviousLow, 243.05},     {LevelKind::YearLow, 168.20}};
    for (const auto& [k, p] : levels) level(r, k, p);
    return r;
}

ui::AnalysisView seen(const Readings& r) {
    static const trading::time::TzDatabase db{SWA_TEST_TZDATA};
    ui::AnalysisView v;
    v.readings = &r;
    v.price = r.price;
    v.zone = db.get("America/New_York").value();
    return v;
}

QString marks(const QVector<ui::TrendCell>& cells) {
    QString out;
    for (const auto& c : cells) out += c.mark;
    return out;
}
QStringList names(const QVector<ui::LevelText>& rows) {
    QStringList out;
    for (const auto& r : rows) out << r.name;
    return out;
}

// ---------------------------------------------------------------- bars for the page
// Every trading day's bars up to `now` (a moment in the last whole session before today), at any interval, and what was
// asked. A request for an interval in `failing` fails; while `holding`, answers wait for release().
struct SessionHistory final : market::IHistoryProvider {
    struct Ask {
        QString code;
        SourceInterval iv;
        int priority;
    };
    struct Day {
        Millis midnight_utc, open, close;
    };
    QVector<Day> days;
    Millis now{0};
    std::mutex mu;
    QVector<Ask> asks;
    QSet<int> failing;
    bool holding{false};
    bool daily_goes_on{false};  // while holding
    std::atomic<double> scale{1};  // of every price: 0.5 after a 2-for-1 split
    QVector<std::function<void()>> held;

    explicit SessionHistory(const market::MarketCalendar& cal) {
        const auto regular = cal.calendar("US", SessionMode::Regular);
        const QDate today = cal.trading_date("US", now_ms());
        for (QDate d = today.addDays(-420); d < today; d = d.addDays(1)) {
            const Millis noon = regular.zone()->local_to_utc(QDateTime(d, QTime(12, 0), QTimeZone::UTC).toMSecsSinceEpoch());
            if (const auto s = regular.instance_at(noon)) days.push_back({QDateTime(d, QTime(0, 0), QTimeZone::UTC).toMSecsSinceEpoch(), s->start, s->end});
        }
        while (days.back().close - days.back().open < 390 * kMin) days.pop_back();  // not on an early close
        now = days.back().open + 252 * kMin + 30000;                                // 13:42:30
    }
    double price(Millis t) const { return scale * (200 + 3 * std::sin(double(t / kMin) / 400.0) + double(t / 86400000LL % 100) * 0.05); }

    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval iv) const override { return iv == SourceInterval::M1 || iv == SourceInterval::D1; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority, std::function<void(market::FetchResult)> done) override {
        std::lock_guard l(mu);
        // HistoryService's own look for a split, 2 s after a series first opens, isn't the tab's request.
        if (priority < market::Background) asks.push_back({in.code, iv, priority});
        market::FetchResult r;
        if (failing.contains(int(iv))) r.error = market::FetchError::Disconnected, r.message = "the test says no";
        else
            for (const auto& d : days) {
                if (iv == SourceInterval::D1) {
                    if (d.midnight_utc >= from && d.midnight_utc < to && d.open < now) r.bars.push_back(bar(d.midnight_utc, price(d.open), price(d.open) + 4, price(d.open) - 4, price(d.close), 39000, 86400000LL));
                    continue;
                }
                for (Millis t = std::max(from, d.open - 90 * kMin); t < std::min({to, d.close + 60 * kMin, now}); t += kMin) {
                    const double p = price(t);
                    r.bars.push_back(bar(t, p, p + 0.05, p - 0.05, p + 0.01, 100));
                }
            }
        if (holding && !(daily_goes_on && iv == SourceInterval::D1)) held.push_back([done, r]() mutable { done(std::move(r)); });
        else done(std::move(r));
    }
    int count(const QString& code, SourceInterval iv) {
        std::lock_guard l(mu);
        return int(std::count_if(asks.begin(), asks.end(), [&](const Ask& a) { return a.code == code && a.iv == iv; }));
    }
    int count(const QString& code) { return count(code, SourceInterval::M1) + count(code, SourceInterval::D1); }
    void fail(SourceInterval iv, bool on) {
        std::lock_guard l(mu);
        on ? (void)failing.insert(int(iv)) : (void)failing.remove(int(iv));
    }
    void hold(bool on) {
        QVector<std::function<void()>> go;
        {
            std::lock_guard l(mu);
            holding = on;
            if (!on) go.swap(held);
        }
        for (auto& f : go) f();
    }
};

struct Source {
    TempStores stores;
    market::MarketCalendar cal{*stores.market, SWA_TEST_TZDATA};
    SessionHistory history{cal};
};

// The panel with such bars, the page's clock at the provider's `now`.
struct PageRig : Source, WlRig {
    history::LiveBarBuilder builder{hub, *s.market};  // trades become minute bars, as in the app

    ui::WatchlistPanel& open(QSize size = {380, 900}, bool on = true) {
        hist.set_provider(&history);
        auto& p = make(false, size);
        for (const auto& in : {aapl, msft, spy, qqq}) builder.track(in.id);
        page().feed().clock = [this] { return history.now; };
        p.details()->set_tab(Tab::Analysis);
        if (on) p.set_chart_on(true);
        return p;
    }
    ui::WatchlistAnalysis& page() { return *panel->details()->analysis(); }
    ui::AnalysisFeed& feed() { return page().feed(); }
    // Loaded, and the last calculation shown.
    bool ready(InstrumentId id) {
        return wait_until([&] { return page().instrument().id == id && feed().loaded() && feed().readings() && feed().readings()->arrow(Frame::M1).ok(); }, 15000);
    }
    void trade(const Instrument& in, double price, Millis t) {
        hub::TradeEvent e;
        e.instrument = in.id;
        e.time = t;
        e.price = price;
        e.size = 100;
        hub.publish(hub::TradeTopic{in.id}, e);
    }
    // The feed streams the symbol shown; what that makes the service load again (in a session) is over.
    void stream(const Instrument& in, const QString& state = "live") {
        hub.publish(hub::FeedStatusTopic{in.id}, hub::FeedStatus{in.id, state, {}});
        spin(200);
        REQUIRE(wait_until([&] { return !feed().waiting(); }, 15000));
        spin(100);
    }
    int channels(const Instrument& in) { return int(hub.demand_channels("trade", key(in))); }
    SeriesKey m5(const Instrument& in) { return {in.id, Interval::M5, SessionMode::Extended}; }
    SeriesKey m1(const Instrument& in) { return {in.id, Interval::M1, SessionMode::Extended}; }
};

}  // namespace

// ================================================================ the words
TEST_CASE("the Analysis tab's words for a session under way are the mockup's", "[watchlist][analysis][text]") {
    const auto r = full();
    auto v = seen(r);
    CHECK(ui::trend_summary(v) == "5 of 6 up");
    CHECK(marks(ui::trend_cells(v)) == "▲▲▲▲▼▲");
    CHECK(ui::trend_cells(v)[4].frame == "4H");
    CHECK(ui::trend_cells(v)[4].dir == -1);
    CHECK(ui::hourly_text(v).value == "EMA 20 246.30 over EMA 50 244.95");
    CHECK(ui::hourly_text(v).mark == "▲");
    CHECK(ui::daily_text(v).value == "EMA 50 240.12 over EMA 200 228.40");
    CHECK(ui::today_heading(v) == "Today");
    CHECK(ui::as_of_text(v) == "13:42");  // New York's
    CHECK(ui::vwap_text(v).value == "246.92 · +0.37% · +1.2σ");
    CHECK(ui::vwap_text(v).note == "moving away");
    CHECK(ui::move_text(v).name == "Last 70 min");
    CHECK(ui::move_text(v).value == "+0.42% · 0.25 ATR");
    CHECK(ui::pace_text(v).value == "Normal");
    CHECK(ui::range_text(v).value == "3.32 · 80% of ATR 4.15");
    CHECK(ui::range_text(v).share == Catch::Approx(0.8));
    CHECK(ui::volume_text(v).value == "1.4× usual by now");
    CHECK(ui::volume_text(v).tip.startsWith("18,200,000 so far, against 13,000,000 on average"));
    for (const auto& t : {ui::hourly_text(v), ui::vwap_text(v), ui::pace_text(v)}) CHECK(t.ok);

    v.narrow = true;
    CHECK(ui::hourly_text(v).value == "EMA 20 / 50");
    CHECK(ui::daily_text(v).value == "EMA 50 / 200");
    CHECK(ui::vwap_text(v).note.isEmpty());
    CHECK(ui::range_text(v).value == "3.32 · 80% of ATR");

    // The price moves between calculations: its distances follow, the rest stays.
    v.price = 246.92;
    CHECK(ui::vwap_text(v).value == "246.92 · 0.00% · 0.0σ");  // no sign on nothing
    CHECK(ui::move_text(v).value == "+0.42% · 0.25 ATR");
}

TEST_CASE("the Analysis tab's words for down, level, fast, young and closed", "[watchlist][analysis][text]") {
    auto r = full();
    for (auto& a : r.arrows) a = Reading<Cross>::of({1, 2});
    CHECK(ui::trend_summary(seen(r)) == "6 of 6 down");
    for (const auto f : {Frame::M1, Frame::M5, Frame::M15}) r.arrows[size_t(f)] = Reading<Cross>::of({2, 1});
    CHECK(ui::trend_summary(seen(r)) == "3 up, 3 down");
    r.arrows[size_t(Frame::H4)] = r.arrows[size_t(Frame::D1)] = Reading<Cross>::too_little(21, 4);
    CHECK(ui::trend_summary(seen(r)) == "3 of 4 up");
    CHECK(marks(ui::trend_cells(seen(r))) == "▲▲▲▼——");
    CHECK(ui::trend_cells(seen(r))[5].tip == "Needs 21 closed bars, has 4");

    r.hourly = Reading<Cross>::of({10, 20});
    CHECK(ui::hourly_text(seen(r)).value.contains(" under "));
    CHECK(ui::hourly_text(seen(r)).dir == -1);
    r.hourly = Reading<Cross>::of({20, 20});
    CHECK(ui::hourly_text(seen(r)).mark == "—");
    CHECK(ui::hourly_text(seen(r)).value.contains(" at "));
    r.vwap.value.drift = Drift::Back;
    CHECK(ui::vwap_text(seen(r)).note == "coming back");
    r.vwap.value.drift = Drift::Crossed;
    CHECK(ui::vwap_text(seen(r)).note == "crossed");
    r.vwap.value.sd = 0;
    CHECK(ui::vwap_text(seen(r)).value == "246.92 · +0.37%");
    r.move = Reading<analysis::Move>::of({-0.5, kNaN, true});
    CHECK(ui::move_text(seen(r)).name == "Since the open");
    CHECK(ui::move_text(seen(r)).value == fmt::number_signed(-0.5, 2) + "%");
    r.pace.value.ratio = 1.5;
    CHECK(ui::pace_text(seen(r)).value == "Fast");
    r.pace.value.ratio = 0.7;
    CHECK(ui::pace_text(seen(r)).value == "Slow");

    // Left from another day, as when the page was hidden overnight: never "Today".
    auto later = seen(r);
    later.now = r.as_of + 20 * 60 * kMin;
    CHECK(ui::today_heading(later) == "Fri 4 Dec");
    CHECK(ui::as_of_text(later) == "13:42");
    later.now = r.as_of + 60 * kMin;
    CHECK(ui::today_heading(later) == "Today");
    r.phase = Phase::Closed;
    CHECK(ui::today_heading(seen(r)) == "Last session, Fri 4 Dec");
    CHECK(ui::as_of_text(seen(r)).isEmpty());
    CHECK(ui::volume_text(seen(r)).value == "1.4× a usual day");
    CHECK(ui::vwap_text(seen(r)).note.isEmpty());
    const auto l = ui::levels_text(seen(r), true);
    CHECK(names(l.rows).contains("Session high"));
    CHECK(names(l.rows).contains("Session low, opening range low"));
    CHECK(names(l.rows).contains("Last price"));
    CHECK_FALSE(names(l.rows).join(' ').contains("Today"));
}

TEST_CASE("the Analysis tab says why a reading can't be shown", "[watchlist][analysis][text]") {
    // No readings yet, then a failed request with nothing stored.
    ui::AnalysisView none;
    CHECK(marks(ui::trend_cells(none)) == "······");
    CHECK(ui::trend_summary(none) == "Loading…");
    CHECK(ui::as_of_text(none) == "Loading…");
    CHECK(ui::vwap_text(none).value == "·");
    CHECK(ui::levels_text(none, false).rows.isEmpty());
    // Only the daily bars so far: nothing yet that has a time.
    Readings part;
    part.phase = Phase::Open;
    part.daily = part.arrows[size_t(Frame::D1)] = Reading<Cross>::of({2, 1});
    CHECK(ui::trend_summary(seen(part)) == "Loading…");
    CHECK(ui::as_of_text(seen(part)) == "Loading…");
    CHECK(ui::daily_text(seen(part)).ok);
    none.failed = true;
    CHECK(marks(ui::trend_cells(none)) == "——————");
    CHECK(ui::trend_summary(none).isEmpty());
    CHECK(ui::as_of_text(none).isEmpty());
    CHECK(ui::vwap_text(none).value == "—");

    auto r = full();
    const auto volume = [&](Reading<analysis::Volume> x) {
        r.volume = x;
        const auto t = ui::volume_text(seen(r));
        CHECK_FALSE(t.ok);
        CHECK(t.name == "Volume");
        return t.value;
    };
    using V = Reading<analysis::Volume>;
    CHECK(volume(V::no(Why::Loading)) == "·");
    CHECK(volume(V::no(Why::Unavailable)) == "Not available for this symbol");
    CHECK(volume(V::too_little(20, 3)) == "Needs 20 sessions, has 3");
    CHECK(volume(V::no(Why::NoVolume)) == "No volume for this symbol");
    CHECK(volume(V::no(Why::NoTrades)) == "No trades");
    CHECK(volume(V::no(Why::Incomplete)) == "Incomplete data");
    CHECK(volume(V::no(Why::BeforeOpen)) == "After the open");
    CHECK(volume(V::no(Why::TooEarly)) == "After the first 5 minutes");
    r.hourly = Reading<Cross>::too_little(50, 26);
    CHECK(ui::hourly_text(seen(r)).value == "Needs 50 hourly bars, has 26");
    CHECK(ui::hourly_text(seen(r)).mark.isEmpty());
    r.daily = Reading<Cross>::too_little(200, 4);
    CHECK(ui::daily_text(seen(r)).value == "Needs 200 daily bars, has 4");
    r.range = Reading<analysis::DayRange>::too_little(14, 4);
    CHECK(ui::range_text(seen(r)).value == "Needs 14 daily bars, has 4");
    CHECK(ui::range_text(seen(r)).share < 0);  // no bar

    // Levels: one note for each reason. Waiting for its time, or nothing traded before the open, is no fault.
    r.levels[size_t(LevelKind::DayHigh)] = r.levels[size_t(LevelKind::Vwap)] = Reading<double>::no(Why::Incomplete);
    r.levels[size_t(LevelKind::WhipTop)] = r.levels[size_t(LevelKind::WhipBottom)] = Reading<double>::too_little(200, 90);
    r.levels[size_t(LevelKind::PreMarketHigh)] = Reading<double>::no(Why::NoTrades);
    r.levels[size_t(LevelKind::OpeningRangeHigh)] = Reading<double>::no(Why::TooEarly);
    const auto l = ui::levels_text(seen(r), true);
    CHECK(l.notes == QStringList{"Today, VWAP: incomplete data", "Whip zone: needs 200 2-minute bars, has 90"});
    CHECK(l.rows.size() == l.total + 1);
}

TEST_CASE("key levels: three each side of the price, or all, with their distances", "[watchlist][analysis][text]") {
    const auto r = full();
    auto v = seen(r);
    const auto near = ui::levels_text(v, false), all = ui::levels_text(v, true);
    CHECK(names(near.rows) == QStringList{"52-week high", "Today's high", "Pre-market high", "Price", "Previous high", "VWAP", "Opening range high"});
    CHECK(near.total == 14);
    CHECK(near.hidden == 8);
    CHECK(all.rows.size() == 15);
    CHECK(all.hidden == 8);  // what the link takes away again
    CHECK(near.rows[1].price == "248.42");
    CHECK(near.rows[1].points == "+0.59");
    CHECK(near.rows[1].percent == "+0.24%");
    CHECK(near.rows[4].points == fmt::number_signed(-0.53, 2));
    CHECK(near.rows[3].now);
    CHECK(near.rows[3].price == "247.83");
    CHECK(near.rows[3].points.isEmpty());
    CHECK(names(all.rows).contains("Today's low, opening range low"));
    v.price = 248.42;  // at a level: below the price, and no sign
    const auto at = ui::levels_text(v, false);
    CHECK(names(at.rows).indexOf("Today's high") == names(at.rows).indexOf("Price") + 1);
    CHECK(at.rows[names(at.rows).indexOf("Today's high")].points == "0.00");
    CHECK(at.rows[names(at.rows).indexOf("Today's high")].percent == "0.00%");
    // Few levels: nothing to show more of.
    Readings few;
    few.phase = Phase::Open;
    few.price = 10;
    level(few, LevelKind::DayHigh, 11);
    CHECK(ui::levels_text(seen(few), false).hidden == 0);
}

// ================================================================ the bars
TEST_CASE("the Analysis tab loads, calculates and shows a symbol, and closes its daily series", "[watchlist][analysis]") {
    PageRig r;
    r.open();
    REQUIRE(r.ready(r.aapl.id));
    auto& an = r.page();
    const auto* x = r.feed().readings();
    CHECK(x->phase == Phase::Open);
    CHECK(x->as_of == r.history.now);
    for (const auto& a : x->arrows) CHECK(a.ok());
    for (const auto& t : an.rows()) {
        INFO(t.name.toStdString() << ": " << t.value.toStdString());
        CHECK(t.ok);
    }
    CHECK(an.today_text() == "Today 13:42");
    CHECK(an.problem().isEmpty());
    CHECK(an.levels().rows().size() >= 4);
    // The daily series is closed: left open, each trade would add up the day's minutes. 5m and 1m stay.
    CHECK(r.hist.snapshot(r.m5(r.aapl)));
    CHECK_FALSE(r.feed().calculations() == 0);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{r.aapl.id});
    const int asked = r.history.count("AAPL");
    CHECK(r.history.count("AAPL", SourceInterval::D1) == 1);
    // A symbol seen before costs nothing.
    r.select(1);
    REQUIRE(r.ready(r.msft.id));
    r.select(0);
    REQUIRE(r.ready(r.aapl.id));
    CHECK(r.history.count("AAPL") == asked);
}

TEST_CASE("a new symbol costs the Analysis tab no more requests than a 5-minute chart and daily bars", "[watchlist][analysis][requests]") {
    PageRig r;
    r.hist.set_provider(&r.history);
    const SeriesKey chart{r.msft.id, Interval::M5, SessionMode::Regular}, daily{r.spy.id, Interval::D1, SessionMode::Regular};
    auto load = [&](const SeriesKey& k) {
        r.hist.open(k);
        REQUIRE(wait_until([&] {
            const auto s = r.hist.snapshot(k);
            return s && !s->empty() && s->pending.isEmpty() && !r.hist.loading(k);
        }, 15000));
        r.hist.close(k);
    };
    load(chart);
    load(daily);
    const int limit = r.history.count("MSFT") + r.history.count("SPY");
    REQUIRE(limit >= 2);
    r.open();
    REQUIRE(r.ready(r.aapl.id));
    INFO("asked " << r.history.count("AAPL") << ", a chart and daily bars " << limit);
    CHECK(r.history.count("AAPL") <= limit);
    CHECK(r.history.count("AAPL", SourceInterval::D1) == r.history.count("SPY", SourceInterval::D1));
    for (const auto& a : r.history.asks)
        if (a.code == "AAPL") CHECK(a.priority == market::PanelRefresh);  // behind the charts' (E13)
}

TEST_CASE("bars stored before a split are replaced while the Analysis tab shows them, the daily ones too", "[watchlist][analysis]") {
    PageRig r;
    {  // the last time the app ran
        history::HistoryService before(*r.s.market, r.WlRig::cal, r.master, r.hub);
        before.set_provider(&r.history);
        for (const auto& k : {r.m5(r.aapl), SeriesKey{r.aapl.id, Interval::D1, SessionMode::Regular}}) {
            before.open(k);
            REQUIRE(wait_until([&] {
                const auto b = before.snapshot(k);
                return b && !b->empty() && b->pending.isEmpty() && !before.loading(k);
            }, 15000));
        }
        spin(200);  // written
    }
    r.history.scale = 0.5;
    r.open();
    bool again = false;  // emptied in between, and no reading of the old prices after that
    double worst = 0;
    QObject scope;
    QObject::connect(&r.feed(), &ui::AnalysisFeed::changed, &scope, [&] {
        const auto* x = r.feed().readings();
        if (!x) again = true;
        else if (again && x->daily.ok()) worst = std::max(worst, x->daily.value.slow);
    });
    CHECK(wait_until([&] {
        const auto* x = r.feed().readings();
        return again && r.feed().loaded() && x && x->daily.ok() && x->hourly.ok() && x->hourly.value.slow < 110;
    }, 15000));
    CHECK(worst > 90);
    CHECK(worst < 110);
    CHECK(r.hist.split_probes() == 1);
}

TEST_CASE("series already open in charts, which send no signal, still let the 1-minute one open", "[watchlist][analysis]") {
    PageRig r;
    r.hist.set_provider(&r.history);
    const SeriesKey charts[] = {r.m5(r.aapl), {r.aapl.id, Interval::D1, SessionMode::Regular}};
    for (const auto& k : charts) {
        r.hist.open(k);
        REQUIRE(wait_until([&] {
            const auto s = r.hist.snapshot(k);
            return s && !s->empty() && s->pending.isEmpty() && !r.hist.loading(k);
        }, 15000));
    }
    spin(100);  // their signals are over
    r.open();
    CHECK(r.ready(r.aapl.id));
    for (const auto& k : charts) r.hist.close(k);
}

TEST_CASE("after a failed request the page says so, shows what the stored bars allow, and doesn't ask for 1-minute bars",
          "[watchlist][analysis]") {
    PageRig r;
    r.history.fail(SourceInterval::M1, true);
    r.open();
    REQUIRE(wait_until([&] { return r.feed().failed() && r.feed().readings() && r.feed().readings()->daily.ok(); }, 15000));
    spin(200);
    CHECK(r.page().problem().startsWith("Prices could not be loaded: "));
    const auto rows = r.page().rows();
    CHECK(rows[1].ok);           // Daily
    CHECK(rows[2].value == "—");  // VWAP: not "·", nothing is on its way
    CHECK_FALSE(r.hist.snapshot(r.m1(r.aapl)));
    CHECK_FALSE(r.feed().loaded());
    // It works again: the message goes, and the 1-minute bars follow.
    r.history.fail(SourceInterval::M1, false);
    r.page().hide();
    r.page().show();
    CHECK(r.ready(r.aapl.id));
    CHECK(r.page().problem().isEmpty());
}

TEST_CASE("another row, or closing the panel, drops the calculation that is running", "[watchlist][analysis]") {
    PageRig r;
    r.open();
    REQUIRE(r.ready(r.aapl.id));
    // The run started for AAPL ends after the page has left it.
    r.stream(r.aapl);
    r.history.hold(true);
    r.feed().minute_ended();
    r.panel->details()->show_row(r.msft, r.msft);
    CHECK_FALSE(r.feed().readings());
    CHECK(r.page().trend_text() == "Loading…");
    QStringList seen;
    QObject scope;
    QObject::connect(&r.feed(), &ui::AnalysisFeed::changed, &scope, [&] {
        if (r.feed().readings()) seen << (r.feed().readings()->arrow(Frame::M5).ok() ? "bars" : "no bars");
    });
    spin(300);
    CHECK_FALSE(seen.contains("bars"));  // AAPL's would have them; MSFT's are held back
    r.history.hold(false);
    REQUIRE(r.ready(r.msft.id));
    r.stream(r.msft);
    // Switched off, then the panel destroyed, each with a run under way.
    r.feed().minute_ended();
    r.panel->set_chart_on(false);
    CHECK_FALSE(r.feed().active());
    spin(100);
    CHECK_FALSE(r.feed().readings());
    r.panel->set_chart_on(true);
    REQUIRE(wait_until([&] { return r.feed().readings() != nullptr; }, 15000));
    r.feed().minute_ended();
    r.panel.reset();
    spin(100);
    CHECK(r.hist.open_instruments().isEmpty());
}

TEST_CASE("the first calculation uses the price already known, not the last bar's", "[watchlist][analysis][live]") {
    PageRig r;
    r.open({380, 900}, false);
    const auto hold = r.quotes.hold(r.aapl);
    r.trade(r.aapl, 207.25, now_ms());
    REQUIRE(wait_until([&] { return r.quotes.snapshot(r.aapl.id) && r.quotes.snapshot(r.aapl.id)->last == 207.25; }, 3000));
    QVector<double> prices;
    QObject scope;
    QObject::connect(&r.feed(), &ui::AnalysisFeed::changed, &scope, [&] {
        if (r.feed().readings()) prices << r.feed().readings()->price;
    });
    r.panel->set_chart_on(true);
    REQUIRE(r.ready(r.aapl.id));
    REQUIRE_FALSE(prices.isEmpty());
    for (const double p : prices) CHECK(p == 207.25);
}

TEST_CASE("without live minutes the readings keep the time their bars end, not the clock's", "[watchlist][analysis][live]") {
    PageRig r;
    auto& p = r.open();
    REQUIRE(r.ready(r.aapl.id));
    auto* live = button(p, "Live");
    REQUIRE(live);
    r.stream(r.aapl);
    Millis now = r.history.now;
    r.feed().clock = [&] { return now; };
    r.feed().minute_ended();
    REQUIRE(wait_until([&] { return r.feed().readings()->as_of == now; }, 3000));
    const auto shown = r.page().rows();
    auto an_hour_on = [&] {
        const int before = r.feed().calculations();
        now += 60 * kMin;
        r.feed().minute_ended();
        spin(100);
        CHECK(r.feed().calculations() == before);
        CHECK(r.page().today_text() == "Today 13:42");
        CHECK(r.page().rows() == shown);
        now -= 60 * kMin;
    };
    live->setChecked(false);
    an_hour_on();
    live->setChecked(true);
    r.hub.publish(hub::LiveMutedTopic{}, QStringList{"AAPL"});
    spin(50);
    an_hour_on();
    r.hub.publish(hub::LiveMutedTopic{}, QStringList{});
    spin(50);
    for (const char* state : {"snapshot", "delayed", "connecting"}) {
        INFO(state);
        r.stream(r.aapl, state);
        an_hour_on();
    }
    // It streams again: so does the time.
    r.stream(r.aapl);
    now += 60 * kMin;
    r.feed().minute_ended();
    CHECK(wait_until([&] { return r.page().today_text() == "Today 14:42"; }, 3000));
}

TEST_CASE("after a failed request the readings are as of the last stored bar", "[watchlist][analysis]") {
    PageRig r;
    // Bars stored up to 11:00, as a failed or interrupted load leaves them: no record that the rest was asked for.
    const Millis now = r.history.now, eleven = r.history.days.back().open + 90 * kMin;
    r.history.now = eleven;
    r.history.fetch(r.aapl, SourceInterval::M1, now - 60 * 86400000LL, now, market::Background, [&](market::FetchResult x) {
        r.hist.set_provider(&r.history);
        r.s.market->write_bars(r.hist.series_id(r.aapl, SourceInterval::M1), x.bars);
    });
    r.history.now = now;
    r.history.fail(SourceInterval::M1, true);
    r.open();
    REQUIRE(wait_until([&] { return r.feed().failed() && !r.feed().waiting() && r.feed().readings() && r.feed().readings()->volume.ok(); }, 15000));
    CHECK(r.feed().readings()->as_of == eleven);
    CHECK(r.page().today_text() == "Today 11:00");
    CHECK(r.page().rows()[6].value == "1.0× usual by now");  // not 90 minutes' volume against four hours'
    CHECK_FALSE(r.page().problem().isEmpty());
}

TEST_CASE("a failed request is made again after 5 minutes, and the daily series isn't left open", "[watchlist][analysis][requests]") {
    PageRig r;
    const SeriesKey daily{r.aapl.id, Interval::D1, SessionMode::Regular};
    int live_daily = 0;
    QObject scope;
    QObject::connect(&r.hist, &history::HistoryService::series_live, &scope, [&](const SeriesKey& k) { live_daily += k == daily; });
    r.history.fail(SourceInterval::D1, true);
    r.open();
    REQUIRE(wait_until([&] { return r.feed().failed() && !r.feed().waiting() && r.feed().readings() && r.page().rows()[1].value == "—"; }, 15000));
    CHECK(r.page().rows()[2].ok);  // the rest is there
    for (int i = 0; i < 20; ++i) r.trade(r.aapl, 200 + i, now_ms() + i);
    spin(300);
    CHECK(live_daily == 0);  // open, each trade would add up the day's minutes for it

    Millis now = r.feed().clock();
    r.feed().clock = [&] { return now; };
    const int asked = r.history.count("AAPL", SourceInterval::D1);
    r.history.fail(SourceInterval::D1, false);
    now += 60000;
    r.feed().minute_ended();
    spin(200);
    CHECK(r.history.count("AAPL", SourceInterval::D1) == asked);  // not every minute
    now += ui::AnalysisFeed::kRetryMs;
    r.feed().minute_ended();
    CHECK(wait_until([&] { return r.feed().loaded() && r.page().rows()[1].ok; }, 15000));
    CHECK(r.history.count("AAPL", SourceInterval::D1) == asked + 1);
    CHECK(r.page().problem().isEmpty());
    // The same for the minute bars.
    r.history.fail(SourceInterval::M1, true);
    r.panel->details()->show_row(r.msft, r.msft);
    REQUIRE(wait_until([&] { return r.feed().failed() && !r.feed().waiting(); }, 15000));
    r.history.fail(SourceInterval::M1, false);
    now += ui::AnalysisFeed::kRetryMs;
    r.history.now = now;
    r.feed().minute_ended();
    CHECK(wait_until([&] { return r.feed().loaded() && r.page().problem().isEmpty() && r.page().rows()[2].ok; }, 15000));
}

TEST_CASE("a failed request doesn't make rows that are still loading look final", "[watchlist][analysis]") {
    PageRig r;
    r.history.fail(SourceInterval::D1, true);
    r.history.daily_goes_on = true;
    r.history.hold(true);
    r.open();
    REQUIRE(wait_until([&] { return r.feed().readings() && !r.page().problem().isEmpty(); }, 15000));
    CHECK(r.page().rows()[2].value == "·");  // VWAP: its bars are on their way
    CHECK(r.page().trend_text() == "Loading…");
    r.history.hold(false);
    CHECK(wait_until([&] { return r.page().rows()[2].ok && r.page().rows()[1].value == "—"; }, 15000));
}

TEST_CASE("a split found while the Analysis tab is hidden leaves nothing of the old prices", "[watchlist][analysis]") {
    PageRig r;
    auto& p = r.open();
    REQUIRE(r.ready(r.aapl.id));
    p.hide();
    REQUIRE(r.feed().readings());
    Q_EMIT r.hist.instrument_reloaded(r.msft.id);  // another symbol's
    CHECK(r.feed().readings());
    Q_EMIT r.hist.instrument_reloaded(r.aapl.id);
    CHECK_FALSE(r.feed().readings());
    CHECK_FALSE(r.feed().active());
    CHECK(r.hist.open_instruments().isEmpty());
    p.show();
    CHECK(r.page().trend_text() == "Loading…");
    CHECK(r.ready(r.aapl.id));
}

// ================================================================ trading comes first
TEST_CASE("a thousand trades start no calculation; a minute's end starts one", "[watchlist][analysis][live]") {
    PageRig r;
    r.open();
    REQUIRE(r.ready(r.aapl.id));
    r.stream(r.aapl);
    const int before = r.feed().calculations();
    const Millis t = now_ms();
    for (int i = 0; i < 1000; ++i) {
        r.trade(r.aapl, 200 + i * 0.001, t + i);
        if (i % 50 == 0) spin(5);
    }
    REQUIRE(wait_until([&] { return r.page().price_text() == fmt::price(200.999, auto_decimals(200.999)); }, 3000));
    CHECK(r.feed().calculations() == before);
    // The price and what is measured from it did follow.
    const auto& rows = r.page().levels().rows();
    const auto now = std::find_if(rows.begin(), rows.end(), [](const auto& l) { return l.now; });
    REQUIRE(now != rows.end());
    CHECK(now->price == r.page().price_text());
    r.feed().minute_ended();
    CHECK(r.feed().calculations() == before + 1);
    REQUIRE(wait_until([&] { return r.feed().readings()->price == Catch::Approx(200.999); }, 3000));  // from the live price
    // Several ends during a run: one more, not one each.
    r.feed().minute_ended();
    r.feed().minute_ended();
    r.feed().minute_ended();
    spin(300);
    CHECK(r.feed().calculations() >= before + 2);
    CHECK(r.feed().calculations() <= before + 3);
}

TEST_CASE("a row left within 5 seconds never asks for finished minute bars", "[watchlist][analysis][live]") {
    PageRig r;
    r.open();
    auto& d = *r.panel->details();
    r.panel->view()->setCurrentIndex({});
    spin(ui::WatchlistPanel::kChartRowDelayMs + 50);
    // Given to the area itself, for symbols the table doesn't have: every channel seen is the page's own.
    const auto a = make_stock(r.master, "FIRST"), b = make_stock(r.master, "SECOND");
    const int basic = hub::TradesChannel | hub::SessionBarChannel;
    d.show_row(a, a);
    spin(ui::WatchlistAnalysis::kMinuteBarsDelayMs / 2);
    CHECK(r.channels(a) == basic);
    d.show_row(b, b);
    CHECK(r.channels(a) == 0);
    spin(ui::WatchlistAnalysis::kMinuteBarsDelayMs * 3 / 5);  // over 5 s in all, but not on this row
    CHECK(r.channels(b) == basic);
    CHECK(wait_until([&] { return r.channels(b) == (basic | hub::FinalBarsChannel); }, ui::WatchlistAnalysis::kMinuteBarsDelayMs));
    CHECK(r.channels(a) == 0);
    // Hidden and shown again: no second start of the same stream's wait is needed, and hidden holds none.
    r.page().hide();
    CHECK(r.channels(b) == 0);
    r.page().show();
    CHECK(r.channels(b) == (basic | hub::FinalBarsChannel));
}

TEST_CASE("hidden, the Analysis tab holds no series, timer or demand, and shows its last readings when it is back",
          "[watchlist][analysis][live]") {
    PageRig r;
    auto& p = r.open();
    REQUIRE(r.ready(r.aapl.id));
    REQUIRE(r.page().holds_demand());
    const auto timers = [&] {
        int n = 0;
        for (const auto* t : r.page().findChildren<QTimer*>()) n += t->isActive();  // the feed's are among them
        return n;
    };
    CHECK(timers() >= 2);
    for (const bool dock : {true, false}) {
        INFO((dock ? "a closed dock" : "the Hide button"));
        auto* hide = button(p, "Hide");
        REQUIRE(hide);
        dock ? p.hide() : hide->setChecked(true);
        CHECK_FALSE(r.feed().active());
        CHECK_FALSE(r.page().holds_demand());
        CHECK(r.hist.open_instruments().isEmpty());
        CHECK(timers() == 0);
        const int before = r.feed().calculations();
        r.feed().minute_ended();
        spin(100);
        CHECK(r.feed().calculations() == before);
        dock ? p.show() : hide->setChecked(false);
        CHECK(r.feed().active());
        CHECK(r.page().holds_demand());
        CHECK(r.page().trend_text() != "Loading…");  // at once
        REQUIRE(r.ready(r.aapl.id));
    }
    // The other tab, and Details off: nothing either, and nothing kept.
    p.details()->set_tab(Tab::Chart);
    CHECK_FALSE(r.feed().active());
    CHECK_FALSE(r.feed().readings());
    p.details()->set_tab(Tab::Analysis);
    CHECK(r.feed().active());
    p.set_chart_on(false);
    CHECK_FALSE(r.feed().active());
    CHECK(r.hist.open_instruments().isEmpty());
}

// ================================================================ the page
TEST_CASE("an option row shows the readings of its underlying, and another option of it loads nothing again", "[watchlist][analysis]") {
    PageRig r;
    auto& p = r.open();
    REQUIRE(r.ready(r.aapl.id));
    auto option = [&](double strike) {
        Instrument call;
        call.code = "AAPL261218C00" + QString::number(int(strike)) + "000";
        call.kind = InstrumentKind::Option;
        call.exchange = "USOPT";
        call.currency = "USD";
        call.multiplier = 100;
        call.option_root = "AAPL";
        call.underlying = r.aapl.id;
        call.expiry = QDate(2026, 12, 18);
        call.strike = strike;
        call.right = 'C';
        call.id = r.master.ensure(call);
        return call;
    };
    const int before = r.feed().calculations();
    p.details()->show_row(option(250), r.aapl);
    CHECK(r.page().header().name().startsWith("underlying of AAPL"));
    CHECK(r.feed().readings());
    p.details()->show_row(option(260), r.aapl);
    spin(100);
    CHECK(r.feed().calculations() == before);
    CHECK(r.feed().readings()->arrow(Frame::M5).ok());
    p.details()->show_row(option(270), Instrument{});  // its underlying isn't known
    CHECK_FALSE(r.feed().active());
    CHECK(r.page().message().contains("its underlying stock isn't known"));
}

TEST_CASE("Show all and Show nearest, saved with the workspace", "[watchlist][analysis][workspace]") {
    PageRig r;
    auto& p = r.open();
    REQUIRE(r.ready(r.aapl.id));
    int saves = 0;
    QObject::connect(&p, &ui::WatchlistPanel::state_changed, [&] { ++saves; });
    auto* link = [&]() -> QLabel* {
        for (auto* l : r.page().findChildren<QLabel*>())
            if (l->text().contains("href")) return l;
        return nullptr;
    }();
    REQUIRE(link);
    CHECK(link->text().contains("Show all "));
    CHECK_FALSE(p.state()["chart"].toObject()["levels_all"].toBool(true));
    const auto near = r.page().levels().rows().size();
    Q_EMIT link->linkActivated("levels");
    CHECK(saves == 1);
    CHECK(r.page().levels().rows().size() > near);
    CHECK(link->text().contains("Show nearest"));
    const auto saved = p.state();
    CHECK(saved["chart"].toObject()["levels_all"].toBool());
    Q_EMIT link->linkActivated("levels");
    CHECK(r.page().levels().rows().size() == near);
    p.restore(saved);
    CHECK(r.page().levels_all());
    // A workspace from before it: the nearest.
    auto old = saved;
    auto c = old["chart"].toObject();
    c.remove("levels_all");
    old["chart"] = c;
    p.restore(old);
    CHECK_FALSE(r.page().levels_all());
}

TEST_CASE("the Analysis tab's short forms come with a narrow watchlist, which it never widens", "[watchlist][analysis]") {
    PageRig r;
    auto& p = r.open({600, 900});
    REQUIRE(r.ready(r.aapl.id));
    CHECK(r.page().rows()[0].value.contains("over") != r.page().rows()[0].value.contains("under"));
    p.resize(260, 900);
    spin(30);
    CHECK(r.page().rows()[0].value == "EMA 20 / 50");
    const int with_page = p.minimumSizeHint().width();
    p.details()->set_tab(Tab::Chart);
    CHECK(with_page <= p.minimumSizeHint().width());
    p.details()->set_tab(Tab::Analysis);
    REQUIRE(r.ready(r.aapl.id));
    CHECK(r.page().rows()[0].value == "EMA 20 / 50");
    CHECK(r.page().minimumSizeHint().width() <= r.chart().minimumSizeHint().width());
    // Painted at both widths.
    (void)r.page().grab();
    p.resize(600, 900);
    spin(30);
    CHECK(r.page().rows()[0].value.startsWith("EMA 20 "));
}

TEST_CASE("without a provider the Analysis tab says what the chart says", "[watchlist][analysis]") {
    WlRig r;
    auto& p = r.make();
    p.details()->set_tab(Tab::Analysis);
    p.set_chart_on(true);
    CHECK(p.details()->analysis()->problem() == "No data provider is connected, so only prices already in the cache are shown.");
    r.ctx.demo = true;
    p.details()->show_row(r.msft, r.msft);
    CHECK(p.details()->analysis()->problem().startsWith("Demo mode has data for the demo symbols only"));
}

// ================================================================ measured, and pictures
TEST_CASE("what the Analysis tab costs the GUI thread", "[.analysis-measure]") {
    // The limits of the plan's "Trading comes first", printed: a trade at most 10 us more than with the Chart tab, 400
    // minutes into the session; 2 ms to show a calculation; 0.2 ms to show a price.
    // The GUI thread's work until nothing is left of what was published, without the waiting.
    auto work_us = [](int ms) {
        QElapsedTimer all, one;
        all.start();
        double us = 0;
        while (all.elapsed() < ms) {
            one.start();
            QCoreApplication::processEvents();
            const double took = one.nsecsElapsed() / 1000.0;
            if (took > 15) us += took;  // less is an empty turn of the loop
            else QThread::usleep(200);
        }
        return us;
    };
    auto per_trade = [&](bool on, Tab tab) {
        PageRig r;
        r.history.now = r.history.days.back().open + 400 * kMin;
        auto& p = r.open({380, 900}, false);
        p.details()->set_tab(tab);
        p.set_chart_on(on);
        if (on && tab == Tab::Analysis) REQUIRE(r.ready(r.aapl.id));
        else if (on) {
            const SeriesKey k{r.aapl.id, Interval::M5, SessionMode::Regular};
            REQUIRE(wait_until([&] { const auto s = r.hist.snapshot(k); return s && !s->empty() && !r.hist.loading(k); }, 15000));
        }
        spin(300);
        // 400 live minutes behind the trades, as late in a session.
        // They end now, or at the end of the last extended session: trades outside one reach no bar and would cost nothing.
        const auto hours = r.WlRig::cal.calendar("US", SessionMode::Extended);
        Millis last = now_ms();
        while (!hours.instance_at(last)) last -= 15 * kMin;
        last = std::min<Millis>(last, hours.instance_at(last)->end - 10 * kMin);
        const Millis t = last / kMin * kMin - 400 * kMin;
        for (int i = 0; i < 400; ++i) r.trade(r.aapl, 200, t + i * kMin);
        spin(1500);
        if (on) {  // the trades reach the open series
            const auto live = r.hist.snapshot(SeriesKey{r.aapl.id, Interval::M5, tab == Tab::Chart ? SessionMode::Regular : SessionMode::Extended});
            REQUIRE(live);
            std::cout << (tab == Tab::Chart ? "Chart" : "Analysis") << " tab: " << live->bars.size() << " history bars, " << live->count() - live->bars.size() << " live\n";
        }
        QVector<double> us;
        for (int round = 0; round < 11; ++round) {
            for (int i = 0; i < 1000; ++i) r.trade(r.aapl, 200 + i * 0.001, t + 400 * kMin + i);
            us << work_us(600) / 1000;
        }
        std::sort(us.begin(), us.end());
        return us[us.size() / 2];
    };
    const double none = per_trade(false, Tab::Chart), chart = per_trade(true, Tab::Chart), page = per_trade(true, Tab::Analysis);
    std::cout << "a trade, GUI thread, painting included: Details off " << none << " us, Chart tab " << chart << " us, Analysis tab " << page << " us\n";

    PageRig r;
    r.open();
    REQUIRE(r.ready(r.aapl.id));
    r.page().set_levels_all(true);
    auto median = [](auto&& f) {
        QVector<double> ms;
        for (int i = 0; i < 201; ++i) {
            QElapsedTimer el;
            el.start();
            f(i);
            ms << el.nsecsElapsed() / 1e6;
        }
        std::sort(ms.begin(), ms.end());
        return std::pair{ms[100], ms[190]};
    };
    const auto shown = median([&](int) { Q_EMIT r.feed().changed(); });
    const auto repaint = median([&](int i) { r.page().resize(r.page().width(), 700 + i % 2); (void)r.page().grab(); });
    hub::QuoteSnapshot q;
    q.instrument = r.aapl.id;
    const auto price = median([&](int i) {
        q.last = 200 + i * 0.01;
        r.page().show_quote(q);
    });
    std::cout << "texts of a calculation: median " << shown.first << " ms, p95 " << shown.second << " ms\n"
              << "the whole page painted: median " << repaint.first << " ms, p95 " << repaint.second << " ms\n"
              << "a price change shown: median " << price.first << " ms, p95 " << price.second << " ms\n";
}

TEST_CASE("the Analysis tab, as pictures in both themes", "[.screenshot][watchlist][analysis][gallery]") {
    // SWA_ANALYSIS_SHOT=<folder>: the texts of the mockup on the page's own widgets, and the page over synthetic bars.
    const QString dir = qEnvironmentVariable("SWA_ANALYSIS_SHOT");
    if (dir.isEmpty()) return;
    REQUIRE(QDir().mkpath(dir));
    const auto was = qApp->palette();
    const auto font = qApp->font();
    qApp->setFont(QFont("Segoe UI", 9));
    for (const bool dark : {true, false}) {
        QPalette pal = was;
        if (dark) {
            pal.setColor(QPalette::Window, QColor("#171b26"));
            pal.setColor(QPalette::Base, QColor("#131722"));
            pal.setColor(QPalette::AlternateBase, QColor("#1e222d"));
            pal.setColor(QPalette::WindowText, QColor("#d1d4dc"));
            pal.setColor(QPalette::Text, QColor("#d1d4dc"));
            pal.setColor(QPalette::ButtonText, QColor("#d1d4dc"));
            pal.setColor(QPalette::Button, QColor("#1e222d"));
            pal.setColor(QPalette::Mid, QColor("#363a45"));
            pal.setColor(QPalette::PlaceholderText, QColor("#868b98"));
            pal.setColor(QPalette::Link, QColor("#5b8dff"));
        }
        qApp->setPalette(pal);
        const QString end = dark ? ".png" : "-light.png";
        PageRig r;
        r.history.hold(true);
        r.open({420, 900});
        spin(200);
        r.panel->grab().save(dir + "/loading" + end);
        r.history.hold(false);
        REQUIRE(r.ready(r.aapl.id));
        r.trade(r.aapl, r.feed().readings()->price, now_ms());
        spin(400);
        auto shot = [&](const QString& name, QSize size) {
            r.panel->resize(size);
            spin(50);
            r.panel->splitter()->setSizes({120, size.height() - 120});
            spin(50);
            r.panel->grab().save(dir + "/" + name + end);
        };
        shot("open", {700, 900});
        shot("narrow", {300, 900});
        r.page().set_levels_all(true);
        shot("all", {700, 1000});
        r.page().set_levels_all(false);
        r.history.now = r.history.days.back().close + 120 * kMin;  // after the close, for a symbol not loaded yet
        r.select(2);
        REQUIRE(r.ready(r.spy.id));
        shot("closed", {700, 900});
        r.history.fail(SourceInterval::M1, true);
        r.select(1);
        REQUIRE(wait_until([&] { return r.feed().failed() && r.feed().readings(); }, 15000));
        spin(300);
        shot("failed", {700, 900});
    }
    qApp->setPalette(was);
    qApp->setFont(font);
}
