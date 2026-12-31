// SPDX-License-Identifier: Apache-2.0
// SWA tests: the readings of the watchlist's Analysis tab (docs/watchlist-analysis-plan.md, WA1). Expected values are worked
// out by hand, or come from the built-in indicators and HistoryService over the same bars. Synthetic fixtures only (P21).
#define NTF_TEST_TZDATA SWA_TEST_TZDATA
#include <chrono>
#include <iostream>

#include "../../indicators/swa_atr/study.hpp"
#include "../../indicators/swa_ma/study.hpp"
#include "../../indicators/swa_vwap/study.hpp"
#include "../framework/test_support.hpp"
#include "analysis/analysis.hpp"
#include "history/transforms.hpp"
#include "test_support.hpp"

using namespace swa::analysis;

namespace {
constexpr Millis kMin = 60000;
constexpr Millis kFive = 5 * kMin;

struct Hours {
    trading::time::TzDatabase db{SWA_TEST_TZDATA};
    std::shared_ptr<const trading::time::TimeZone> zone = db.get("America/New_York").value();
    market::ExchangeSessions s = market::builtin_sessions("US");
    trading::time::SessionCalendar regular{zone, s.regular}, extended{zone, s.extended};
    // New York time.
    Millis at(const QDate& d, int h, int m = 0) const {
        return zone->local_to_utc(QDateTime(d, QTime(h, m), QTimeZone::UTC).toMSecsSinceEpoch());
    }
};
const Hours& ny() {
    static const Hours h;
    return h;
}

// Wednesday, with an ordinary day before it. No holiday in the eight weeks before but Memorial Day, Juneteenth and Independence Day.
const QDate kDate(2026, 7, 22);
const QDate kBefore(2026, 7, 21);

BarRec candle(Millis t, Millis len, double o, double h, double l, double c, double v = 100) { return bar(t, o, h, l, c, v, len); }

using Price = std::function<double(const QDate&, int)>;  // of a day and its minute from midnight, New York

// 1-minute bars of `price`, 0.1 to each side of it, from `open` to `close` (minutes) on every trading day in [from, to],
// up to `now`.
QVector<BarRec> minutes(const QDate& from, const QDate& to, Millis now, const Price& price, int open = 570, int close = 960, double volume = 100) {
    QVector<BarRec> out;
    for (QDate d = from; d <= to; d = d.addDays(1)) {
        const auto inst = ny().regular.next_start_at_or_after(ny().at(d, 0));
        if (!inst || inst->start >= ny().at(d.addDays(1), 0)) continue;
        const int last = std::min<int>(close, 570 + int((inst->end - inst->start) / kMin) + (close > 960 ? close - 960 : 0));
        for (int m = open; m < last; ++m) {
            const Millis t = ny().at(d, m / 60, m % 60);
            if (t >= now) return out;
            const double p = price(d, m);
            out.push_back(candle(t, kMin, p, p + 0.1, p - 0.1, p, volume));
        }
    }
    return out;
}

BarSeriesPtr series(const QVector<BarRec>& bars, const QString& source, Millis built = 0) {
    auto s = std::make_shared<BarSeries>();
    s->bars = bars;
    s->source = source;
    s->source_end = built;
    return s;
}
BarSeriesPtr five_of(const QVector<BarRec>& ones) {
    return series(history::aggregate_intraday(ones, 5, ny().extended, false, nullptr, &ny().regular), "1m");
}

// Daily bars of every trading day from `from` up to `to`: high 2 over and low 1 under the close.
QVector<BarRec> days(const QDate& from, const QDate& to, const std::function<double(const QDate&)>& close) {
    QVector<BarRec> out;
    for (QDate d = from; d <= to; d = d.addDays(1)) {
        const auto inst = ny().regular.next_start_at_or_after(ny().at(d, 0));
        if (!inst || inst->start >= ny().at(d.addDays(1), 0)) continue;
        const double c = close(d);
        out.push_back(candle(inst->start, 86400000, c, c + 2, c - 1, c, 1e6));
    }
    return out;
}

Inputs inputs(Millis now) {
    Inputs in;
    in.regular = ny().regular;
    in.extended = ny().extended;
    in.now = now;
    return in;
}
Inputs inputs(Millis now, const QVector<BarRec>& ones, const QVector<BarRec>& daily = {}) {
    Inputs in = inputs(now);
    in.m5 = five_of(ones);
    in.m1 = series(ones, "1m");
    in.d1 = series(daily, "1d", now);
    return in;
}
const Price kFlat = [](const QDate&, int) { return 100.0; };
const auto kFlatDays = [](const QDate&) { return 100.0; };

// A wave with a drift, and a pre-market: enough shape for every average to differ.
double wave(const QDate& d, int m) { return 100 + 0.05 * double(kDate.toJulianDay() - d.toJulianDay()) + 0.004 * m + 2 * std::sin(m / 17.0) + std::cos(m / 53.0); }

// A placeholder for each 5 minutes in [from, to), in place of the bars.
QVector<BarRec> with_hole(QVector<BarRec> bars, Millis from, Millis to, Millis len = kFive) {
    bars.removeIf([&](const BarRec& b) { return b.t >= from && b.t < to; });
    for (Millis t = from; t < to; t += len) {
        BarRec b = candle(t, len, kNaN, kNaN, kNaN, kNaN, kNaN);
        b.status = kBarMissing;
        bars.push_back(b);
    }
    std::sort(bars.begin(), bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
    return bars;
}

std::vector<trading::data::Bar> ntf(const QVector<BarRec>& bars) {
    std::vector<trading::data::Bar> out;
    for (const auto& b : bars) out.push_back(history::HistoryService::to_ntf(b, true));
    return out;
}
double last_of(const std::vector<double>& v) { return v.empty() ? kNaN : v.back(); }
}  // namespace

// ================================================================ against the built-in indicators and HistoryService
TEST_CASE("the averages and ATR equal the built-in indicators' on the same bars", "[analysis]") {
    const auto bars = days(QDate(2025, 1, 2), kBefore, [](const QDate& d) { return 100 + 10 * std::sin(d.toJulianDay() / 9.0); });
    QVector<double> closes;
    for (const auto& b : bars) closes.push_back(b.c);
    for (const int n : {8, 21, 50, 200}) {
        CAPTURE(n);
        const auto m = ntf_test::run_static<MaStudy>(ntf(bars), R"({"ma_type":"ema","length":)" + std::to_string(n) + "}", ntf_test::us_equity(), "1d");
        const double want = last_of(ntf_test::plot_values(m, 1));
        REQUIRE(std::isfinite(want));
        CHECK(ema(closes, n) == Approx(want).epsilon(1e-12));
    }
    const auto m = ntf_test::run_static<AtrStudy>(ntf(bars), "{}", ntf_test::us_equity(), "1d");
    REQUIRE(std::isfinite(last_of(ntf_test::plot_values(m, 1))));
    CHECK(history::atr_of(bars, 14) == Approx(last_of(ntf_test::plot_values(m, 1))).epsilon(1e-12));
}

TEST_CASE("VWAP and its deviation equal the built-in indicator's, forming bar included", "[analysis][vwap]") {
    for (const auto& [h, m] : {std::pair{9, 33}, {10, 0}, {12, 47}, {15, 59}}) {
        CAPTURE(h, m);
        const Millis now = ny().at(kDate, h, m);
        const auto ones = minutes(kBefore, kDate, now, wave, 240, 1200, 130);
        const auto in = inputs(now, ones);
        const auto r = calculate(in);
        REQUIRE(r.vwap.ok());
        const auto model = ntf_test::run_static<VwapStudy>(ntf(in.m5->bars), R"({"anchor":"regular"})", ntf_test::us_equity(), "5m");
        const double vwap = last_of(ntf_test::plot_values(model, 1)), upper = last_of(ntf_test::plot_values(model, 2));
        CHECK(r.vwap.value.vwap == Approx(vwap).epsilon(1e-12));
        CHECK(r.vwap.value.sigma(upper) == Approx(1).epsilon(1e-6));  // +1 sigma is on the first band
        CHECK(r.vwap.value.percent(vwap * 1.01) == Approx(1));
    }
}

TEST_CASE("the 15m, 1H and 4H bars behind the arrows are HistoryService's", "[analysis][history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market);
    history::HistoryService hist(*s.market, cal, master, hub);
    Instrument in;
    in.code = "SAMEBARS";
    in.id = master.ensure(in);
    // Recent days, since HistoryService measures its range from the clock.
    const QDate today = QDate::currentDate();
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const auto ones = minutes(today.addDays(-25), today.addDays(-1), now, wave, 240, 1200);
    REQUIRE(ones.size() > 5000);
    REQUIRE(s.market->write_bars(hist.series_id(in, SourceInterval::M1), ones));
    const Millis from = ones.front().t;
    const auto five = hist.build_now({in.id, Interval::M5, SessionMode::Extended}, from);
    REQUIRE(five);
    const auto regular = history::filter_session(five->bars, cal.calendar(in.exchange, SessionMode::Regular));
    const std::pair<Interval, int> frames[] = {{Interval::M15, 15}, {Interval::H1, 60}, {Interval::H4, 240}};
    for (const auto& [interval, n] : frames) {
        CAPTURE(n);
        const auto want = hist.build_now({in.id, interval, SessionMode::Regular}, from);
        const auto got = history::aggregate_intraday(regular, n, cal.calendar(in.exchange, SessionMode::Regular), false, nullptr);
        REQUIRE(want);
        REQUIRE(got.size() == want->bars.size());
        REQUIRE(got.size() > 20);
        for (int i = 0; i < got.size(); ++i) {
            const auto &a = got[i], &b = want->bars[i];
            CHECK((a.t == b.t && a.t_end == b.t_end && a.o == b.o && a.h == b.h && a.l == b.l && a.c == b.c && a.v == Approx(b.v)));
        }
        // And the arrow is worked out from them.
        QVector<double> closes;
        for (const auto& b : want->bars) closes.push_back(b.c);
        Inputs i;
        i.regular = cal.calendar(in.exchange, SessionMode::Regular);
        i.extended = cal.calendar(in.exchange, SessionMode::Extended);
        i.now = now;
        i.m5 = five;
        const auto r = calculate(i);
        const Frame f = n == 15 ? Frame::M15 : n == 60 ? Frame::H1 : Frame::H4;
        REQUIRE(r.arrow(f).ok());
        CHECK(r.arrow(f).value.fast == ema(closes, 8));
        CHECK(r.arrow(f).value.slow == ema(closes, 21));
        if (f == Frame::H1) CHECK((r.hourly.value.fast == ema(closes, 20) && r.hourly.value.slow == ema(closes, 50)));
    }
}

// ================================================================ Trend
TEST_CASE("trend arrows compare EMA 8 with EMA 21 on closed bars of every timeframe", "[analysis][trend]") {
    const Millis now = ny().at(kDate, 11);
    // Rising by the minute over ten weeks, then falling for the last half hour.
    const auto price = [](const QDate& d, int m) {
        const double trend = 100 + 0.2 * double(d.toJulianDay() - kDate.toJulianDay()) + 0.0005 * m;
        return d == kDate && m >= 630 ? trend - 0.02 * (m - 630) : trend;
    };
    const auto r = calculate(inputs(now, minutes(kDate.addDays(-59), kDate, now, price),
                                    days(kDate.addDays(-400), kBefore, [](const QDate& d) { return 300 - 0.1 * double(d.toJulianDay() - kDate.toJulianDay()); })));
    CHECK(r.phase == Phase::Open);
    REQUIRE(std::all_of(r.arrows.begin(), r.arrows.end(), [](const auto& a) { return a.ok(); }));
    CHECK(r.arrow(Frame::M1).value.dir() == -1);
    CHECK(r.arrow(Frame::H1).value.dir() == 1);
    CHECK(r.arrow(Frame::H4).value.dir() == 1);
    CHECK(r.arrow(Frame::D1).value.dir() == -1);
    CHECK(r.up() + r.down() == 6);
    REQUIRE(r.hourly.ok());
    CHECK(r.hourly.value.dir() == 1);
    REQUIRE(r.daily.ok());
    CHECK(r.daily.value.dir() == -1);
}

TEST_CASE("an average that hasn't enough bars says what it needs and has", "[analysis][trend]") {
    // A stock listed two days ago: 78 + 78 five-minute bars, 14 hourly ones, 4 of four hours, 2 daily.
    const Millis now = ny().at(kDate, 17);
    const auto r = calculate(inputs(now, minutes(kBefore, kDate, now, wave), days(kBefore, kDate, kFlatDays)));
    CHECK(r.arrow(Frame::M5).ok());
    CHECK(r.arrow(Frame::M15).ok());
    CHECK(r.arrow(Frame::H1).why == Why::TooLittle);
    CHECK(r.arrow(Frame::H1).needs == 21);
    CHECK(r.arrow(Frame::H1).has == 14);
    CHECK(r.arrow(Frame::H4).has == 4);
    CHECK(r.arrow(Frame::D1).has == 2);
    CHECK((r.hourly.why == Why::TooLittle && r.hourly.needs == 50 && r.hourly.has == 14));
    CHECK((r.daily.why == Why::TooLittle && r.daily.needs == 200 && r.daily.has == 2));
    CHECK((r.atr.why == Why::TooLittle && r.atr.needs == 14 && r.atr.has == 1));
    CHECK((r.range.why == Why::TooLittle && r.range.needs == 14 && r.range.has == 1));
    CHECK((r.volume.why == Why::TooLittle && r.volume.needs == 20 && r.volume.has == 1));
    CHECK((r.level(LevelKind::WhipTop).why == Why::TooLittle && r.level(LevelKind::WhipTop).needs == 200 && r.level(LevelKind::WhipTop).has == 195));
    CHECK((r.level(LevelKind::YearHigh).why == Why::TooLittle && r.level(LevelKind::YearHigh).needs == 52 && r.level(LevelKind::YearHigh).has == 0));
}

TEST_CASE("equal averages point nowhere", "[analysis][trend]") {
    const Millis now = ny().at(kDate, 11);
    const auto r = calculate(inputs(now, minutes(kDate.addDays(-59), kDate, now, kFlat), days(kDate.addDays(-400), kBefore, kFlatDays)));
    for (const auto& a : r.arrows) {
        REQUIRE(a.ok());
        CHECK(a.value.dir() == 0);
    }
    CHECK((r.up() == 0 && r.down() == 0));
}

TEST_CASE("no arrow moves while its bar is forming, nor a daily reading before the close", "[analysis][trend]") {
    const auto history = minutes(kDate.addDays(-59), kDate, ny().at(kDate, 11), wave);
    const auto daily = days(kDate.addDays(-400), kBefore, [](const QDate& d) { return 100 + std::sin(d.toJulianDay() / 9.0); });
    auto at = [&](Millis now, double last) {
        auto ones = history;
        for (Millis t = ny().at(kDate, 11); t < now; t += kMin) ones.push_back(candle(t, kMin, last, last, last, last));
        auto d = daily;
        d.push_back(candle(ny().at(kDate, 9, 30), 86400000, 100, std::max(100.0, last), std::min(100.0, last), last));  // today's, forming
        d.back().status = kBarProvisional;
        return calculate(inputs(now, ones, d));
    };
    const auto before = at(ny().at(kDate, 11), 100);
    const auto spike = at(ny().at(kDate, 11, 4), 500);
    for (const Frame f : {Frame::M5, Frame::M15, Frame::H1, Frame::H4, Frame::D1}) {
        CAPTURE(int(f));
        CHECK(spike.arrow(f).value.fast == before.arrow(f).value.fast);
        CHECK(spike.arrow(f).value.slow == before.arrow(f).value.slow);
    }
    CHECK(spike.arrow(Frame::M1).value.fast > before.arrow(Frame::M1).value.fast);  // four of its bars have closed
    CHECK(spike.hourly.value.fast == before.hourly.value.fast);
    CHECK(spike.daily.value.fast == before.daily.value.fast);
    CHECK(spike.atr.value == before.atr.value);
    // The 5-minute bar closes, the coarser ones go on.
    const auto closed = at(ny().at(kDate, 11, 5), 500);
    CHECK(closed.arrow(Frame::M5).value.fast > before.arrow(Frame::M5).value.fast);
    CHECK(closed.arrow(Frame::M15).value.fast == before.arrow(Frame::M15).value.fast);
}

TEST_CASE("hours start at the open when the 5-minute bars start at 04:00", "[analysis][trend]") {
    // 21 closed hours need three sessions (7 + 7 + 7); at 10:29 of the fourth its first hour hasn't closed.
    const QDate from(2026, 7, 17);  // Friday, Monday, Tuesday, Wednesday
    const auto has = [&](int h, int m) {
        const Millis now = ny().at(kDate, h, m);
        return calculate(inputs(now, minutes(from, kDate, now, wave, 240, 1200))).hourly.has;
    };
    CHECK(has(10, 29) == 21);
    CHECK(has(10, 30) == 22);
}

TEST_CASE("today's daily bar counts after the close, from the 5-minute bars when it was loaded earlier", "[analysis][trend]") {
    const Millis open = ny().at(kDate, 11), closed = ny().at(kDate, 16, 1);
    const auto history = days(kDate.addDays(-400), kBefore, kFlatDays);
    auto daily = history;
    daily.push_back(candle(ny().at(kDate, 9, 30), 86400000, 100, 101, 99, 100.5));  // as at 11:00
    daily.back().status = kBarProvisional;
    const auto rising = [](const QDate& d, int m) { return d == kDate ? 100 + (m - 570) * 0.1 : 100.0; };
    auto in = inputs(open, minutes(kDate.addDays(-40), kDate, open, rising), daily);
    CHECK(calculate(in).daily.value.fast == 100);
    in = inputs(closed, minutes(kDate.addDays(-40), kDate, closed, rising), daily);
    in.d1 = series(daily, "1d", open);
    const double close = 100 + 389 * 0.1;
    CHECK(calculate(in).daily.value.fast == Approx(100 + (close - 100) * 2 / 51));
    CHECK(calculate(in).atr.value == Approx(3));  // the days before the session only
    // When the 5-minute bars can't give the day, the part loaded at 11:00 is not taken for it, whenever the series was built.
    const auto five = in.m5;
    in.d1 = series(daily, "1d", closed);
    in.m5 = series(with_hole(five->bars, ny().at(kDate, 12), ny().at(kDate, 12, 20)), "1m");
    CHECK(calculate(in).daily.why == Why::Incomplete);
    CHECK(calculate(in).arrow(Frame::D1).why == Why::Incomplete);
    CHECK(calculate(in).atr.ok());  // the days before the session
    in.m5 = nullptr;
    CHECK(calculate(in).daily.why == Why::Loading);
    // A final daily bar is the provider's own close.
    daily.back().status = 0;
    in = inputs(closed, minutes(kDate.addDays(-40), kDate, closed, rising), daily);
    CHECK(calculate(in).daily.value.fast == Approx(100 + 0.5 * 2 / 51));
}

TEST_CASE("yesterday's daily bar loaded during its session, or with after-hours trades in it, is replaced", "[analysis][trend]") {
    // Yesterday rose from 100 to 120. The daily series has it as at 11:00, or as a chart held open overnight: 130 at 18:00.
    auto part = candle(ny().at(kBefore, 9, 30), 86400000, 100, 101, 99, 100.5);
    auto after = candle(ny().at(kBefore, 9, 30), 86400000, 100, 130, 99, 130);
    part.status = after.status = kBarProvisional;
    const auto price = [](const QDate& d, int m) { return d == kBefore ? 100 + (m - 570) * 20.0 / 389 : d == kDate ? 119.0 : 100.0; };
    auto whole = days(kDate.addDays(-400), kBefore, kFlatDays);
    whole.back() = candle(whole.back().t, 86400000, 100, 120.1, 99.9, 120);
    for (const auto& own : {part, after}) {
        for (const auto& [h, m] : {std::pair{3, 0}, {8, 0}, {12, 0}}) {
            CAPTURE(own.c, h);
            const Millis now = ny().at(kDate, h, m);
            const auto ones = minutes(kDate.addDays(-59), kDate, now, price);
            const auto want = calculate(inputs(now, ones, whole));
            auto daily = whole;
            daily.back() = own;
            auto in = inputs(now, ones, daily);
            auto got = calculate(in);
            CHECK(got.daily.value.fast == Approx(want.daily.value.fast));
            CHECK(got.arrow(Frame::D1).value.fast == Approx(want.arrow(Frame::D1).value.fast));
            CHECK(got.atr.value == Approx(want.atr.value));
            CHECK(got.level(LevelKind::PreviousClose).value == Approx(want.level(LevelKind::PreviousClose).value));
            CHECK(got.level(LevelKind::PreviousHigh).value == Approx(want.level(LevelKind::PreviousHigh).value));
            CHECK(got.level(LevelKind::YearHigh).value == Approx(120.1));
            // The same without the day at all: the series was loaded before it opened.
            in.d1 = series(daily.first(daily.size() - 1), "1d", now);
            got = calculate(in);
            CHECK(got.daily.value.fast == Approx(want.daily.value.fast));
            CHECK(got.level(LevelKind::YearHigh).value == Approx(120.1));
            if (h == 3) continue;
            CHECK(got.level(LevelKind::PreviousClose).value == Approx(120));
            // Until the 5-minute bars are there, and when they can't tell, it isn't shown as it is.
            in = inputs(now, ones, daily);
            in.m5 = series(with_hole(in.m5->bars, ny().at(kBefore, 12), ny().at(kBefore, 12, 20)), "1m");
            got = calculate(in);
            for (const Why why : {got.level(LevelKind::PreviousClose).why, got.level(LevelKind::PreviousHigh).why, got.daily.why, got.atr.why,
                                  got.level(LevelKind::YearHigh).why})
                CHECK(why == Why::Incomplete);
            in.m5 = nullptr;
            got = calculate(in);
            CHECK((got.level(LevelKind::PreviousClose).why == Why::Loading && got.atr.why == Why::Loading && got.daily.why == Why::Loading));
        }
    }
}

// ================================================================ Today
TEST_CASE("VWAP starts at today's open", "[analysis][today]") {
    const Millis now = ny().at(kDate, 10);
    // Yesterday at 50 and a pre-market at 80 don't count: 15 minutes at 100, 15 at 102.
    const auto r = calculate(inputs(now, minutes(kBefore, kDate, now, [](const QDate& d, int m) { return d != kDate ? 50.0 : m < 570 ? 80.0 : m < 585 ? 100.0 : 102.0; }, 240, 1200)));
    REQUIRE(r.vwap.ok());
    CHECK(r.vwap.value.vwap == Approx(101));
    CHECK(r.vwap.value.sd == Approx(1));
    CHECK(r.vwap.value.sigma(r.price) == Approx(1));
    CHECK(r.vwap.value.percent(r.price) == Approx(100.0 / 101));
    CHECK(r.level(LevelKind::Vwap).value == r.vwap.value.vwap);
}

TEST_CASE("VWAP says whether the price is moving away from it, coming back or has crossed", "[analysis][today]") {
    auto drift = [](int h, int m, const std::function<double(int)>& price, bool ones_there = true) {
        const Millis now = ny().at(kDate, h, m);
        auto in = inputs(now, minutes(kBefore, kDate, now, [&](const QDate& d, int x) { return d == kDate ? price(x - 570) : 100.0; }));
        if (!ones_there) in.m1 = nullptr;
        const auto r = calculate(in);
        REQUIRE(r.vwap.ok());
        return r.vwap.value.drift;
    };
    const auto jump = [](int k) { return k < 25 ? 100 + 0.01 * k : 103.0; };
    CHECK(drift(9, 57, jump) == Drift::Away);
    const auto fade = [](int k) { return k < 20 ? 100 + 0.01 * k : k < 50 ? 103.0 : 102.4; };
    CHECK(drift(10, 21, fade) == Drift::Back);
    const auto cross = [](int k) { return k < 20 ? 100.0 : k < 40 ? 103.0 : 99.0; };
    CHECK(drift(10, 11, cross) == Drift::Crossed);
    CHECK(drift(10, 15, cross, false) == Drift::Crossed);  // from the 5-minute bars until the 1-minute ones are there
    CHECK(drift(11, 0, [](int k) { return 100.0 + (k % 2); }) == Drift::None);
    // Nothing to compare with in the first 10 minutes.
    const auto young = [](int k) { return k < 5 ? 100 + 0.1 * (k % 2) : 104.0; };
    CHECK(drift(9, 40, young) == Drift::None);
}

TEST_CASE("a flat price has no deviation, and no volume no VWAP", "[analysis][today]") {
    const Millis now = ny().at(kDate, 10, 32);
    auto ones = minutes(kDate.addDays(-59), kDate, now, [](const QDate&, int) { return 100.07; });
    auto r = calculate(inputs(now, ones, days(kDate.addDays(-59), kBefore, kFlatDays)));
    REQUIRE(r.vwap.ok());
    CHECK(r.vwap.value.sd == 0);
    CHECK(std::isnan(r.vwap.value.sigma(101)));
    CHECK(r.vwap.value.drift == Drift::None);
    for (const double none : {kNaN, 0.0}) {  // an index
        for (auto& b : ones) b.v = none;
        r = calculate(inputs(now, ones, days(kDate.addDays(-59), kBefore, kFlatDays)));
        CHECK(r.vwap.why == Why::NoVolume);
        CHECK(r.volume.why == Why::NoVolume);
        CHECK(r.level(LevelKind::Vwap).why == Why::NoVolume);
        CHECK(r.move.ok());
        CHECK(r.level(LevelKind::DayHigh).ok());
    }
}

TEST_CASE("the last 70 minutes are fourteen closed 5-minute bars, and since the open before that", "[analysis][today]") {
    const auto daily = days(kDate.addDays(-60), kBefore, kFlatDays);  // each day's true range is 3
    auto move = [&](int h, int m) {
        const Millis now = ny().at(kDate, h, m);
        // Yesterday closed at 100: the overnight gap must not count. Today up 0.01 a minute from 110.
        return calculate(inputs(now, minutes(kBefore, kDate, now, [](const QDate& d, int x) { return d == kDate ? 110 + 0.01 * (x - 570) : 100.0; }), daily)).move;
    };
    CHECK(move(9, 34).why == Why::TooEarly);
    auto v = move(9, 35);
    REQUIRE(v.ok());
    CHECK(v.value.since_open);
    CHECK(v.value.percent == Approx(4.0 / 110));  // 110 to 110.04
    CHECK(v.value.atr_share == Approx(0.04 / 3));
    CHECK(move(10, 39).value.since_open);
    v = move(10, 40);
    CHECK_FALSE(v.value.since_open);
    CHECK(v.value.percent == Approx(69.0 / 110));
    v = move(11, 3);  // to 11:00, from the close at 09:50 (110.19)
    CHECK(v.value.percent == Approx((110.89 / 110.19 - 1) * 100));
    v = move(17, 0);  // after the close: the session's last 70 minutes
    CHECK(v.value.percent == Approx((113.89 / 113.19 - 1) * 100));
}

TEST_CASE("pace compares the range of the last five 5-minute bars with the last twenty", "[analysis][today]") {
    const auto pace = [](double before, double last) {
        const Millis now = ny().at(kDate, 12);
        QVector<BarRec> bars;
        for (int i = 0; i < 30; ++i) {
            const double half = (i < 25 ? before : last) / 2;
            bars.push_back(candle(ny().at(kDate, 9, 30) + i * kFive, kFive, 100, 100 + half, 100 - half, 100));
        }
        Inputs in = inputs(now);
        in.m5 = series(bars, "5m");
        return calculate(in).pace;
    };
    CHECK(pace(1, 1).value.ratio == Approx(1));
    CHECK(pace(1, 1).value.speed() == 0);
    CHECK(pace(1, 2).value.ratio == Approx(2 / 1.25));
    CHECK(pace(1, 2).value.speed() == 1);
    CHECK(pace(1, 0.5).value.ratio == Approx(0.5 / 0.875));
    CHECK(pace(1, 0.5).value.speed() == -1);
    CHECK(pace(0, 0).value.speed() == 0);  // nothing moves
    CHECK((Pace{1.5}.speed() == 1 && Pace{0.7}.speed() == -1 && Pace{0.71}.speed() == 0));
}

TEST_CASE("the day's range counts a gap from the previous close, as a share of the ATR", "[analysis][today]") {
    const Millis now = ny().at(kDate, 10);
    // The previous close is 100; today trades at 104 to 105, 0.1 to each side.
    const auto r = calculate(inputs(now, minutes(kBefore, kDate, now, [](const QDate& d, int m) { return d == kDate ? (m < 580 ? 104.0 : 105.0) : 100.0; }),
                                    days(kDate.addDays(-60), kBefore, kFlatDays)));
    REQUIRE(r.range.ok());
    CHECK(r.atr.value == Approx(3));
    CHECK(r.range.value.range == Approx(5.1));
    CHECK(r.range.value.share() == Approx(1.7));
}

TEST_CASE("volume is compared with the average to the same time of the last twenty sessions", "[analysis][today]") {
    auto at = [](Millis now, double today_volume, const std::function<void(QVector<BarRec>&)>& change = {}) {
        auto ones = minutes(kDate.addDays(-59), kDate, now, kFlat);
        for (auto& b : ones)
            if (b.t >= ny().at(kDate, 0)) b.v = today_volume;
        if (change) change(ones);
        return calculate(inputs(now, ones)).volume;
    };
    CHECK(at(ny().at(kDate, 9, 33), 150).why == Why::TooEarly);
    auto v = at(ny().at(kDate, 11, 3), 150);
    REQUIRE(v.ok());
    CHECK(v.value.so_far == Approx(90 * 150));  // to 11:00, not the forming bar's
    CHECK(v.value.usual == Approx(90 * 100));
    CHECK(v.value.ratio() == Approx(1.5));
    CHECK(at(ny().at(kDate, 17), 80).value.ratio() == Approx(0.8));
    // Only the last twenty: older sessions with ten times the volume change nothing, the newest of them does.
    const auto heavy = [](const QDate& before) {
        return [before](QVector<BarRec>& ones) {
            for (auto& b : ones)
                if (b.t < ny().at(before, 0)) b.v = 1000;
        };
    };
    // Twenty sessions back from 21 July, without 19 June (Juneteenth) and 3 July (Independence Day, observed): 23 June.
    CHECK(at(ny().at(kDate, 11), 100, heavy(QDate(2026, 6, 23))).value.usual == Approx(9000));
    CHECK(at(ny().at(kDate, 11), 100, heavy(QDate(2026, 6, 24))).value.usual == Approx((19 * 9000 + 90000) / 20.0));
}

TEST_CASE("volume leaves out sessions that closed earlier or have missing bars, and takes older ones", "[analysis][today]") {
    // Friday 27 November 2026 closes at 13:00; the Monday after compares with it until then, and not later.
    const QDate monday(2026, 11, 30), half(2026, 11, 27);
    auto usual = [&](int h, bool hole) {
        const Millis now = ny().at(monday, h);
        auto ones = minutes(monday.addDays(-59), monday, now, kFlat);
        for (auto& b : ones)
            if (b.t >= ny().at(half, 0) && b.t < ny().at(half.addDays(1), 0)) b.v = 2100;
        auto in = inputs(now, ones);
        if (hole) in.m5 = series(with_hole(in.m5->bars, ny().at(half, 10), ny().at(half, 10, 15)), "1m");
        const auto v = calculate(in).volume;
        REQUIRE(v.ok());
        return v.value.usual;
    };
    CHECK(usual(13, false) == Approx(210 * 100 * (19 + 21) / 20.0));
    CHECK(usual(13, true) == Approx(210 * 100));
    CHECK(usual(14, false) == Approx(270 * 100));
    // On the half day itself, after its close: its 210 minutes against the others' first 210.
    const Millis evening = ny().at(half, 15);
    const auto r = calculate(inputs(evening, minutes(half.addDays(-59), half, evening, kFlat)));
    CHECK(r.phase == Phase::Closed);
    CHECK(r.session.end == ny().at(half, 13));
    REQUIRE(r.volume.ok());
    CHECK(r.volume.value.so_far == Approx(21000));
    CHECK(r.volume.value.usual == Approx(21000));
}

TEST_CASE("a session loaded only in part isn't counted in the usual volume", "[analysis][today]") {
    // The range asked for starts a number of days ago to the minute, so in the middle of a session: here 23 June, the twentieth.
    const Millis now = ny().at(kDate, 11);
    auto ones = minutes(QDate(2026, 6, 23), kDate, now, kFlat);
    CHECK(calculate(inputs(now, ones)).volume.ok());
    ones.removeIf([](const BarRec& b) { return b.t < ny().at(QDate(2026, 6, 23), 10); });
    const auto v = calculate(inputs(now, ones)).volume;
    CHECK((v.why == Why::TooLittle && v.needs == 20 && v.has == 19));
}

// ================================================================ Key levels
TEST_CASE("key levels come from the session, the day before, the pre-market, the first 15 minutes and the year", "[analysis][levels]") {
    const Millis now = ny().at(kDate, 11);
    const auto price = [](const QDate& d, int m) {
        if (d != kDate) return 100.0;
        if (m < 570) return m == 300 ? 107.0 : m == 400 ? 93.0 : 100.0;  // pre-market
        if (m < 585) return m == 575 ? 104.0 : 101.0;                    // opening range
        return m == 600 ? 106.0 : m == 640 ? 98.0 : 102.0;
    };
    auto daily = days(kDate.addDays(-500), kBefore, kFlatDays);
    daily.back() = candle(daily.back().t, 86400000, 99, 103, 97, 98);
    for (auto& b : daily) {
        if (b.t == ny().at(QDate(2025, 11, 3), 9, 30)) b.h = 140;
        if (b.t == ny().at(QDate(2026, 2, 3), 9, 30)) b.l = 60;
        if (b.t == ny().at(QDate(2025, 6, 3), 9, 30)) b.h = 200;  // more than a year ago
    }
    const auto r = calculate(inputs(now, minutes(kDate.addDays(-20), kDate, now, price, 240, 1200), daily));
    const auto level = [&](LevelKind k) {
        REQUIRE(r.level(k).ok());
        return r.level(k).value;
    };
    CHECK(level(LevelKind::DayOpen) == Approx(101));
    CHECK(level(LevelKind::DayHigh) == Approx(106.1));
    CHECK(level(LevelKind::DayLow) == Approx(97.9));
    CHECK(level(LevelKind::PreMarketHigh) == Approx(107.1));
    CHECK(level(LevelKind::PreMarketLow) == Approx(92.9));
    CHECK(level(LevelKind::OpeningRangeHigh) == Approx(104.1));
    CHECK(level(LevelKind::OpeningRangeLow) == Approx(100.9));
    CHECK(level(LevelKind::PreviousHigh) == 103);
    CHECK(level(LevelKind::PreviousLow) == 97);
    CHECK(level(LevelKind::PreviousClose) == 98);
    CHECK(level(LevelKind::YearHigh) == 140);
    CHECK(level(LevelKind::YearLow) == 60);
    // A new high today is the year's at once: the regular session's, not a pre-market print in a live daily bar.
    for (auto& b : daily)
        if (b.h == 140) b.h = 102;
    daily.push_back(candle(ny().at(kDate, 9, 30), 86400000, 101, 150, 98, 102));
    auto in = inputs(now, minutes(kDate.addDays(-20), kDate, now, price), daily);
    CHECK(calculate(in).level(LevelKind::YearHigh).value == Approx(106.1));
    in.m5 = nullptr;  // until the 5-minute bars are there, the daily one is what is known
    CHECK(calculate(in).level(LevelKind::YearHigh).value == 150);
}

TEST_CASE("the whip zone is the band of five values at the previous day's close", "[analysis][levels]") {
    const Millis now = ny().at(kDate, 10);
    // Monday at 90, Tuesday at 100 with its last ten minutes at 104 and a print at 97 half an hour before the close.
    const auto price = [](const QDate& d, int m) { return d == kDate ? 500.0 : d < kBefore ? 90.0 : m >= 950 ? 104.0 : m == 930 ? 97.0 : 100.0; };
    auto r = calculate(inputs(now, minutes(kDate.addDays(-7), kDate, now, price)));
    REQUIRE(r.level(LevelKind::WhipTop).ok());
    CHECK(r.level(LevelKind::WhipTop).value == Approx(104.1));
    CHECK(r.level(LevelKind::WhipBottom).value == Approx(96.9));
    // Flat but for the day before: SMA 200 takes five bars at 80 from Monday, and is the lowest of the five.
    r = calculate(inputs(now, minutes(kDate.addDays(-7), kDate, now, [](const QDate& d, int) { return d < kBefore ? 80.0 : 100.0; })));
    CHECK(r.level(LevelKind::WhipBottom).value == Approx((5 * 80 + 195 * 100) / 200.0));
    CHECK(r.level(LevelKind::WhipTop).value == Approx(100.1));
    // After a half day: its last hour is before 13:00.
    const QDate monday(2026, 11, 30), half(2026, 11, 27);
    const Millis then = ny().at(monday, 10);
    r = calculate(inputs(then, minutes(monday.addDays(-10), monday, then, [&](const QDate& d, int m) { return d == half && m == 730 ? 103.0 : 100.0; })));
    CHECK(r.level(LevelKind::WhipTop).value == Approx(103.1));
}

TEST_CASE("levels are listed around the price, equal ones share a row and the nearest come first", "[analysis][levels]") {
    Levels l;
    for (auto& x : l) x = Reading<double>::no(Why::NoTrades);
    auto set = [&](LevelKind k, double v) { l[size_t(k)] = Reading<double>::of(v); };
    set(LevelKind::YearHigh, 130);
    set(LevelKind::DayHigh, 105);
    set(LevelKind::PreviousHigh, 104);
    set(LevelKind::PreMarketHigh, 103);
    set(LevelKind::Vwap, 100);
    set(LevelKind::DayLow, 98.001);
    set(LevelKind::OpeningRangeLow, 97.999);
    set(LevelKind::PreviousLow, 90);
    set(LevelKind::YearLow, 60);
    auto rows = level_rows(l, 100, 2, 0);
    QVector<double> prices;
    for (const auto& r : rows) prices << r.price;
    CHECK(prices == QVector<double>{130, 105, 104, 103, 100, 100, 98.001, 90, 60});
    CHECK(rows[4].is_price());  // a level at the price is under it
    CHECK(rows[5].kinds == QVector<LevelKind>{LevelKind::Vwap});
    CHECK(rows[6].kinds == QVector<LevelKind>{LevelKind::DayLow, LevelKind::OpeningRangeLow});
    CHECK(level_rows(l, 100, 3, 0).size() == 10);  // with three decimals they differ
    rows = level_rows(l, 100, 2, 3);
    REQUIRE(rows.size() == 7);
    CHECK((rows.front().price == 105 && rows[3].is_price() && rows.back().price == 90));
    CHECK(level_rows(l, 200, 2, 3).size() == 4);  // nothing above
    CHECK(level_rows(l, kNaN, 2, 0).size() == 8);  // no price yet
}

// ================================================================ the time of day
TEST_CASE("before the open the levels are the day before's and the pre-market's", "[analysis][phase]") {
    const auto daily = days(kDate.addDays(-400), kBefore, kFlatDays);
    auto at = [&](Millis now) { return calculate(inputs(now, minutes(kDate.addDays(-59), kDate, now, wave, 240, 1200), daily)); };
    auto r = at(ny().at(kDate, 8));
    CHECK(r.phase == Phase::BeforeOpen);
    CHECK(r.session.start == ny().at(kDate, 9, 30));
    CHECK(r.vwap.why == Why::BeforeOpen);
    CHECK(r.move.why == Why::BeforeOpen);
    CHECK(r.pace.why == Why::BeforeOpen);
    CHECK(r.range.why == Why::BeforeOpen);
    CHECK(r.volume.why == Why::BeforeOpen);
    CHECK(r.level(LevelKind::DayHigh).why == Why::BeforeOpen);
    CHECK(r.level(LevelKind::OpeningRangeHigh).why == Why::BeforeOpen);
    CHECK(r.level(LevelKind::PreviousClose).value == 100);
    CHECK(r.level(LevelKind::PreMarketHigh).ok());
    CHECK(r.level(LevelKind::WhipTop).ok());
    CHECK(r.level(LevelKind::YearHigh).value == 102);
    CHECK(r.arrow(Frame::M5).ok());
    CHECK(r.atr.ok());
    // At night the last session is still the one shown.
    r = at(ny().at(kDate, 2));
    CHECK(r.phase == Phase::Closed);
    CHECK(r.session.start == ny().at(kBefore, 9, 30));
    CHECK(r.vwap.ok());
    CHECK(r.vwap.value.drift == Drift::None);
}

TEST_CASE("the first minutes, the close and the weekend", "[analysis][phase]") {
    const auto daily = days(kDate.addDays(-400), kDate, kFlatDays);
    auto at = [&](Millis now, const QDate& to = kDate) { return calculate(inputs(now, minutes(kDate.addDays(-59), to, now, wave, 240, 1200), daily)); };
    auto r = at(ny().at(kDate, 9, 34));
    CHECK(r.phase == Phase::Open);
    CHECK(r.vwap.ok());  // with the forming bar
    CHECK(r.level(LevelKind::DayHigh).ok());
    CHECK(r.pace.why == Why::TooEarly);
    CHECK(r.volume.why == Why::TooEarly);
    r = at(ny().at(kDate, 9, 35));
    CHECK((r.pace.ok() && r.volume.ok() && r.move.ok()));
    CHECK(r.level(LevelKind::OpeningRangeHigh).why == Why::TooEarly);
    CHECK(at(ny().at(kDate, 9, 44)).level(LevelKind::OpeningRangeHigh).why == Why::TooEarly);
    CHECK(at(ny().at(kDate, 9, 45)).level(LevelKind::OpeningRangeHigh).ok());
    CHECK(at(ny().at(kDate, 15, 59)).phase == Phase::Open);
    r = at(ny().at(kDate, 16));
    CHECK(r.phase == Phase::Closed);
    CHECK(r.session.start == ny().at(kDate, 9, 30));
    CHECK(r.volume.ok());
    const QDate friday(2026, 7, 24);
    r = calculate(inputs(ny().at(friday.addDays(1), 12), minutes(friday.addDays(-59), friday, ny().at(friday.addDays(1), 12), wave), daily));
    CHECK(r.phase == Phase::Closed);
    CHECK(r.session.start == ny().at(friday, 9, 30));
}

TEST_CASE("the day before a session skips the weekend and a holiday, and must be that very day", "[analysis][phase]") {
    // Friday 3 July 2026 is a holiday: on Monday the day before is Thursday.
    const QDate monday(2026, 7, 6), thursday(2026, 7, 2);
    const Millis now = ny().at(monday, 10);
    auto daily = days(monday.addDays(-400), thursday, [&](const QDate& d) { return d == thursday ? 111.0 : 100.0; });
    auto in = inputs(now, minutes(monday.addDays(-30), monday, now, kFlat), daily);
    CHECK(calculate(in).level(LevelKind::PreviousClose).value == 111);
    daily.removeLast();  // never Wednesday's under the same name
    in.d1 = series(daily, "1d", now);
    CHECK(calculate(in).level(LevelKind::PreviousClose).value == 100);  // Thursday's, from its 5-minute bars
    in.m5 = series(with_hole(in.m5->bars, ny().at(thursday, 12), ny().at(thursday, 12, 20)), "1m");
    CHECK(calculate(in).level(LevelKind::PreviousClose).why == Why::Incomplete);
    CHECK(calculate(in).range.why == Why::Incomplete);
}

TEST_CASE("sessions follow the change to and from summer time", "[analysis][phase]") {
    // Clocks change on 8 March and 1 November 2026: the open moves from 14:30 to 13:30 UTC and back.
    for (const auto& [day, utc_open] : {std::pair{QDate(2026, 3, 9), utc(2026, 3, 9, 13, 30)}, {QDate(2026, 11, 2), utc(2026, 11, 2, 14, 30)}}) {
        const Millis now = ny().at(day, 11);
        auto ones = minutes(day.addDays(-59), day, now, kFlat, 240, 1200);
        for (auto& b : ones)
            if (b.t < utc_open || b.t >= utc_open + 90 * kMin) b.v = b.t < ny().at(day, 0) ? 100 : 7777;  // today's pre-market
        const auto r = calculate(inputs(now, ones));
        CHECK(r.session.start == utc_open);
        REQUIRE(r.volume.ok());
        CHECK(r.volume.value.so_far == Approx(9000));
        CHECK(r.volume.value.usual == Approx(9000));
    }
}

TEST_CASE("a stock that hardly trades outside regular hours has its whip zone and pre-market levels", "[analysis][levels]") {
    const Millis now = ny().at(kDate, 11);
    const auto ones = minutes(kDate.addDays(-29), kDate, now, wave, 240, 1200);
    const auto want = calculate(inputs(now, ones));
    // Trades only from 08:00 to 08:10 and 16:00 to 16:10 beside the regular session: the rest is placeholders.
    auto thin = ones;
    for (QDate d = kDate.addDays(-29); d <= kDate; d = d.addDays(1)) {
        if (d.dayOfWeek() > 5) continue;
        for (const auto& [from, to] : {std::pair{240, 480}, {490, 570}, {970, 1200}}) {
            if (ny().at(d, from / 60, from % 60) >= now) continue;
            thin = with_hole(thin, ny().at(d, from / 60, from % 60), ny().at(d, to / 60, to % 60), kMin);
        }
    }
    auto in = inputs(now, thin);
    QVector<BarRec> traded;
    for (const auto& b : thin)
        if (!is_placeholder(b)) traded.push_back(b);
    in.m5 = series(with_hole(five_of(traded)->bars, ny().at(kDate, 8, 10), ny().at(kDate, 9, 30)), "1m");
    const auto r = calculate(in);
    REQUIRE(r.level(LevelKind::WhipTop).ok());
    CHECK(r.level(LevelKind::WhipTop).value == want.level(LevelKind::WhipTop).value);
    CHECK(r.level(LevelKind::WhipBottom).value == want.level(LevelKind::WhipBottom).value);
    CHECK(r.level(LevelKind::PreMarketHigh).ok());
}

TEST_CASE("a session without a trade yet shows nothing of the day before's as today's", "[analysis][missing]") {
    const Millis now = ny().at(kDate, 12);
    const auto r = calculate(inputs(now, minutes(kDate.addDays(-59), kBefore, now, wave), days(kDate.addDays(-400), kBefore, kFlatDays)));
    CHECK(r.phase == Phase::Open);
    for (const Why why : {r.vwap.why, r.move.why, r.pace.why, r.volume.why, r.range.why, r.level(LevelKind::DayHigh).why}) CHECK(why == Why::NoTrades);
    CHECK(r.arrow(Frame::M5).ok());
}

// ================================================================ what is missing
TEST_CASE("a series that isn't there yet leaves its readings loading, and the others show", "[analysis][missing]") {
    const Millis now = ny().at(kDate, 11);
    const auto all = inputs(now, minutes(kDate.addDays(-59), kDate, now, wave, 240, 1200), days(kDate.addDays(-400), kBefore, kFlatDays));
    auto in = all;
    in.m5 = nullptr;
    in.m1 = nullptr;
    auto r = calculate(in);
    CHECK(r.phase == Phase::Open);
    CHECK((r.arrow(Frame::M1).why == Why::Loading && r.arrow(Frame::H4).why == Why::Loading && r.arrow(Frame::D1).ok()));
    CHECK((r.vwap.why == Why::Loading && r.pace.why == Why::Loading && r.volume.why == Why::Loading && r.range.why == Why::Loading));
    CHECK((r.level(LevelKind::PreviousClose).ok() && r.level(LevelKind::YearHigh).ok() && r.level(LevelKind::DayHigh).why == Why::Loading));
    CHECK(r.level(LevelKind::PreMarketHigh).why == Why::Loading);
    CHECK(r.price == 100);  // the newest daily close
    in = all;
    in.d1 = nullptr;
    r = calculate(in);
    CHECK((r.daily.why == Why::Loading && r.range.why == Why::Loading && r.atr.why == Why::Loading));
    CHECK((r.level(LevelKind::PreviousClose).why == Why::Loading && r.level(LevelKind::YearHigh).why == Why::Loading));
    REQUIRE(r.move.ok());
    CHECK(std::isnan(r.move.value.atr_share));
    r = calculate(inputs(now));  // nothing at all
    CHECK((r.phase == Phase::Open && r.vwap.why == Why::Loading && std::isnan(r.price)));
}

TEST_CASE("coarser bars are never passed off as finer ones", "[analysis][missing]") {
    const Millis now = ny().at(kDate, 11);
    const auto ones = minutes(kDate.addDays(-59), kDate, now, wave, 240, 1200);
    auto in = inputs(now, ones, days(kDate.addDays(-400), kBefore, kFlatDays));
    in.m1 = series(in.m5->bars, "5m");  // the provider has 5-minute bars at best
    in.m5 = series(in.m5->bars, "5m");
    auto r = calculate(in);
    CHECK(r.arrow(Frame::M1).why == Why::Unavailable);
    CHECK(r.level(LevelKind::WhipTop).why == Why::Unavailable);
    CHECK((r.arrow(Frame::M5).ok() && r.vwap.ok() && r.volume.ok()));
    for (const QString source : {"1h", "1d"}) {
        in.m5 = series(days(kDate.addDays(-59), kBefore, kFlatDays), source);
        r = calculate(in);
        CHECK((r.arrow(Frame::M5).why == Why::Unavailable && r.arrow(Frame::H1).why == Why::Unavailable && r.hourly.why == Why::Unavailable));
        CHECK((r.vwap.why == Why::Unavailable && r.volume.why == Why::Unavailable && r.level(LevelKind::DayHigh).why == Why::Unavailable));
        CHECK((r.daily.ok() && r.level(LevelKind::PreviousClose).ok()));
    }
}

TEST_CASE("missing bars make the session's readings incomplete, and single quiet minutes don't", "[analysis][missing]") {
    const Millis now = ny().at(kDate, 11);
    const auto daily = days(kDate.addDays(-400), kBefore, kFlatDays);
    auto ones = minutes(kDate.addDays(-59), kDate, now, wave, 240, 1200);
    auto in = inputs(now, ones, daily);
    in.m5 = series(with_hole(in.m5->bars, ny().at(kDate, 10, 15), ny().at(kDate, 10, 30)), "1m");
    auto r = calculate(in);
    CHECK((r.vwap.why == Why::Incomplete && r.volume.why == Why::Incomplete && r.range.why == Why::Incomplete));
    CHECK((r.level(LevelKind::DayHigh).why == Why::Incomplete && r.level(LevelKind::DayOpen).why == Why::Incomplete && r.level(LevelKind::Vwap).why == Why::Incomplete));
    CHECK((r.level(LevelKind::OpeningRangeHigh).ok() && r.level(LevelKind::PreMarketHigh).ok()));  // theirs are all there
    CHECK(r.move.why == Why::Incomplete);
    in.m5 = series(with_hole(in.m5->bars, ny().at(kDate, 8), ny().at(kDate, 8, 15)), "1m");
    CHECK(calculate(in).level(LevelKind::PreMarketLow).ok());  // a quiet quarter of an hour is usual before the open
    in.m1 = series(with_hole(ones, ny().at(kBefore, 12), ny().at(kBefore, 12, 20), kMin), "1m");
    CHECK(calculate(in).level(LevelKind::WhipTop).why == Why::Incomplete);
    // A 5-minute slot or two without a trade is a quiet market, also where the provider has no 1-minute bars.
    in = inputs(now, ones, daily);
    in.m5 = series(with_hole(in.m5->bars, ny().at(kDate, 10, 15), ny().at(kDate, 10, 25)), "5m");
    CHECK((calculate(in).vwap.ok() && calculate(in).volume.ok()));
    // A quiet stock: every third minute has a trade, and nobody says bars are missing.
    QVector<BarRec> quiet;
    for (int i = 0; i < ones.size(); i += 3) quiet.push_back(ones[i]);
    r = calculate(inputs(now, quiet, daily));
    CHECK((r.vwap.ok() && r.volume.ok() && r.move.ok() && r.range.ok()));
    CHECK((r.level(LevelKind::DayHigh).ok() && r.level(LevelKind::WhipTop).ok()));
}

TEST_CASE("live bars after the history, one that replaces its last bar, and provisional closed bars all count", "[analysis][live]") {
    const Millis now = ny().at(kDate, 11, 7);
    const auto daily = days(kDate.addDays(-400), kBefore, kFlatDays);
    const auto ones = minutes(kDate.addDays(-59), kDate, now, wave, 240, 1200);
    const auto want = calculate(inputs(now, ones, daily));
    // The same bars, the newest three live: the first of them is the newer version of the last history bar.
    auto split = [&](const BarSeriesPtr& whole) {
        auto s = std::make_shared<BarSeries>(*whole);
        s->tail = s->bars.last(3);
        s->bars.resize(s->bars.size() - 2);
        s->bars.last() = candle(s->bars.last().t, s->bars.last().t_end - s->bars.last().t, 1, 1, 1, 1, 1);  // superseded
        s->replace_last = true;
        for (auto& b : s->tail) b.status = kBarProvisional;
        for (int i = int(s->bars.size()) - 6; i < s->bars.size(); ++i) s->bars[i].status = kBarProvisional;
        return s;
    };
    auto in = inputs(now, ones, daily);
    in.m5 = split(in.m5);
    in.m1 = split(in.m1);
    const auto got = calculate(in);
    CHECK(got.price == want.price);
    for (int f = 0; f < kFrames; ++f) CHECK(got.arrows[size_t(f)].value.fast == want.arrows[size_t(f)].value.fast);
    CHECK(got.vwap.value.vwap == want.vwap.value.vwap);
    CHECK(got.volume.value.so_far == want.volume.value.so_far);
    CHECK(got.move.value.percent == want.move.value.percent);
    for (int k = 0; k < kLevels; ++k) {
        CHECK(got.levels[size_t(k)].why == want.levels[size_t(k)].why);
        if (want.levels[size_t(k)].ok()) CHECK(got.levels[size_t(k)].value == want.levels[size_t(k)].value);
    }
}

TEST_CASE("the calculation doesn't copy the bars it is given", "[analysis][live]") {
    const Millis now = ny().at(kDate, 11);
    const auto in = inputs(now, minutes(kDate.addDays(-5), kDate, now, wave), days(kDate.addDays(-30), kBefore, kFlatDays));
    const QVector<BarRec> five = in.m5->bars, one = in.m1->bars, day = in.d1->bars;  // shared with the series
    calculate(in);
    CHECK(five.constData() == in.m5->bars.constData());
    CHECK(one.constData() == in.m1->bars.constData());
    CHECK(day.constData() == in.d1->bars.constData());
}

// swa_tests "[analysis][.bench]"
TEST_CASE("the time of one symbol's calculation", "[analysis][.bench]") {
    const Millis now = ny().at(kDate, 15, 58);
    const auto ones = minutes(kDate.addDays(-59), kDate, now, wave, 240, 1200);
    auto in = inputs(now, ones, days(kDate.addDays(-3650), kBefore, kFlatDays));
    const auto recent = std::lower_bound(ones.begin(), ones.end(), ny().at(kDate.addDays(-29), 0), [](const BarRec& b, Millis t) { return b.t < t; });
    in.m1 = series(QVector<BarRec>(recent, ones.end()), "1m");
    std::vector<double> ms;
    for (int i = 0; i < 200; ++i) {
        const auto t = std::chrono::steady_clock::now();
        const auto r = calculate(in);
        ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
        REQUIRE(r.volume.ok());
    }
    std::sort(ms.begin(), ms.end());
    std::cout << "analysis: " << in.m5->bars.size() << " 5m, " << in.m1->bars.size() << " 1m, " << in.d1->bars.size() << " 1D bars: median "
              << ms[ms.size() / 2] << " ms, 95% " << ms[ms.size() * 95 / 100] << " ms\n";
}
