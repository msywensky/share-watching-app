// SPDX-License-Identifier: Apache-2.0
// SWA tests: VWAP is the same on every intraday chart, because a chart bar carries the prices of the 1-minute bars it
// was built from. The real aggregation, live merge and VWAP script. Synthetic fixtures only (P21).
#define NTF_TEST_TZDATA SWA_TEST_TZDATA
#include "../../indicators/swa_vwap/study.hpp"
#include "../framework/test_support.hpp"
#include "test_support.hpp"

namespace {
constexpr Millis kMin = 60000;

// 2026-07-01 04:00 to 20:00 New York (08:00 to 24:00 UTC), a trending, waving price and uneven volume, busiest at the open.
QVector<BarRec> synthetic_day() {
    QVector<BarRec> out;
    for (int k = 0; k < 960; ++k) {
        const double mid = 100 + 0.01 * k + 2 * std::sin(k / 7.0) + std::cos(k / 53.0);
        const double v = 10 + (k * 37) % 90 + (k >= 330 && k < 720 ? 1000.0 + 20000.0 / (1 + k - 330) : 0);
        out.push_back(bar(utc(2026, 7, 1, 8, 0) + k * kMin, mid - 0.1, mid + 0.4, mid - 0.3, mid + 0.2, v));
    }
    return out;
}

struct Lines {
    std::vector<Millis> end;
    std::vector<double> vwap, upper;
    // The values once every minute before `t` is in.
    std::pair<double, double> at(Millis t) const {
        for (std::size_t i = 0; i < end.size(); ++i)
            if (end[i] == t) return {vwap[i], upper[i]};
        return {kNaN, kNaN};
    }
};
Lines run_vwap(const QVector<BarRec>& bars, const std::string& anchor, const std::string& tf, const std::string& source = "hlc3") {
    std::vector<trading::data::Bar> in;
    Lines l;
    for (const auto& b : bars) {
        in.push_back(history::HistoryService::to_ntf(b, true));
        l.end.push_back(b.t_end);
    }
    const auto m = ntf_test::run_static<VwapStudy>(in, R"({"anchor":")" + anchor + R"(","source":")" + source + "\"}", ntf_test::us_equity(), tf);
    l.vwap = ntf_test::plot_values(m, 1);
    l.upper = ntf_test::plot_values(m, 2);
    return l;
}

struct Sessions {
    trading::time::TzDatabase db{SWA_TEST_TZDATA};
    market::ExchangeSessions s = market::builtin_sessions("US");
    trading::time::SessionCalendar regular{db.get("America/New_York").value(), s.regular};
    trading::time::SessionCalendar extended{db.get("America/New_York").value(), s.extended};
};
}  // namespace

TEST_CASE("VWAP and its bands are the same on every intraday chart as on the 1-minute one", "[history][vwap]") {
    const Sessions cal;
    const auto day = synthetic_day();
    for (const bool extended : {false, true}) {
        const auto& grid = extended ? cal.extended : cal.regular;
        const auto minutes = history::filter_session(day, grid);
        for (const std::string anchor : {"regular", "extended", "week"}) {
            const auto one = run_vwap(minutes, anchor, "1m");
            for (const int n : {2, 5, 15, 30, 45, 60, 120, 240}) {
                CAPTURE(extended, anchor, n);
                const auto bars = history::aggregate_intraday(minutes, n, grid, false, nullptr, extended ? &cal.regular : nullptr);
                const auto got = run_vwap(bars, anchor, n < 60 ? std::to_string(n) + "m" : std::to_string(n / 60) + "h");
                int compared = 0;
                for (std::size_t i = 0; i < got.end.size(); ++i) {
                    const auto [vwap, upper] = one.at(got.end[i]);
                    // A bar that runs past the regular close has only its regular part; the 1-minute one has stopped.
                    if (std::isnan(vwap)) continue;
                    CHECK(got.vwap[i] == Approx(vwap).epsilon(1e-9));
                    CHECK(got.upper[i] == Approx(upper).epsilon(1e-9));
                    ++compared;
                }
                CHECK(compared >= 2);
            }
        }
    }
}

TEST_CASE("a bar over the regular open counts in the regular VWAP with its part after the open", "[history][vwap]") {
    const Sessions cal;
    const auto day = synthetic_day();
    const auto bars = history::aggregate_intraday(day, 60, cal.extended, false, nullptr, &cal.regular);
    REQUIRE(bars.size() == 16);
    double before = 0, after = 0;
    for (int k = 300; k < 360; ++k) (k < 330 ? before : after) += day[k].v;
    CHECK(bars[5].t == utc(2026, 7, 1, 13, 0));  // 09:00 to 10:00
    CHECK(bars[5].v == Approx(before + after));
    CHECK(bars[5].reg_v == Approx(after));
    // The bars wholly inside or outside the regular session have no separate part.
    for (int i = 0; i < bars.size(); ++i)
        if (i != 5) CHECK(std::isnan(bars[i].reg_v));
    const auto n = history::HistoryService::to_ntf(bars[5], true);
    REQUIRE(n.regular_volume.has_value());
    CHECK(n.regular_volume.value() == Approx(after));
}

TEST_CASE("VWAP keeps the chart bars' own prices for another source or without minutes", "[history][vwap]") {
    const Sessions cal;
    const auto minutes = history::filter_session(synthetic_day(), cal.regular);
    const auto bars = history::aggregate_intraday(minutes, 30, cal.regular, false, nullptr);
    auto plain = bars;
    double closes = 0, typical = 0, v = 0;
    for (auto& b : plain) {
        b.vw = kNaN;  // as from a provider with 30-minute bars only
        closes += b.c * b.v;
        typical += history::typical_price(b) * b.v;
        v += b.v;
    }
    CHECK(run_vwap(bars, "regular", "30m", "close").vwap.back() == Approx(closes / v));
    CHECK(run_vwap(plain, "regular", "30m").vwap.back() == Approx(typical / v));
}

TEST_CASE("VWAP on Heikin Ashi candles is of the traded prices", "[history][vwap]") {
    const Sessions cal;
    const auto minutes = history::filter_session(synthetic_day(), cal.regular);
    const double want = run_vwap(minutes, "regular", "1m").vwap.back();
    CHECK(run_vwap(history::heikin_ashi(minutes), "regular", "1m").vwap.back() == Approx(want).epsilon(1e-9));
    const auto fifteen = history::aggregate_intraday(minutes, 15, cal.regular, false, nullptr);
    CHECK(run_vwap(history::heikin_ashi(fifteen), "regular", "15m").vwap.back() == Approx(want).epsilon(1e-9));
}

namespace {
// 1-minute bars of price 20 and volume 100, up to and including the minute in progress.
struct FlatHistory final : market::IHistoryProvider {
    QString id() const override { return "test"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    QString feed(const Instrument&) const override { return "test"; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        market::FetchResult r;
        const Millis now = QDateTime::currentMSecsSinceEpoch();
        if (iv == SourceInterval::M1)
            for (Millis t = std::max(from, now - 3 * 3600000LL) / kMin * kMin; t < std::min(to, now); t += kMin)
                r.bars.push_back(bar(t, 20, 21, 19, 20, 100));
        if (r.bars.isEmpty()) r.error = market::FetchError::NoData;
        done(std::move(r));
    }
};
}  // namespace

TEST_CASE("live minutes join VWAP's prices as they do the volume, also over the regular open", "[history][live][vwap]") {
    const QTime clock = QDateTime::currentDateTimeUtc().time();
    const int minute_of_day = clock.hour() * 60 + clock.minute();
    if (minute_of_day < 5 || minute_of_day > 1430) SKIP("too close to the UTC day boundary");
    if (minute_of_day % 60 > 55) SKIP("the test's minutes would fall in two hours");
    TempStores ts;
    hub::DataHub hub;
    market::MarketCalendar cal(*ts.market, SWA_TEST_TZDATA);
    // Extended hours all day (UTC); the regular session opens with the next minute, in the middle of an hourly bar.
    market::ExchangeSessions s = market::builtin_sessions("TEST");
    s.regular.day_mask = 0x7F;
    s.extended = s.regular;
    s.regular.segments = {{minute_of_day + 1, 1440}};
    cal.override_sessions("US", s);
    market::InstrumentMaster master(*ts.market);
    Instrument in;
    in.code = "LIVEVW";
    in.id = master.ensure(in);
    FlatHistory src;
    history::HistoryService hist(*ts.market, cal, master, hub);
    hist.set_provider(&src);
    const Millis next = (QDateTime::currentMSecsSinceEpoch() / kMin + 1) * kMin;
    for (const Interval iv : {Interval::M5, Interval::H1}) {
        CAPTURE(int(iv));
        const SeriesKey key{in.id, iv, SessionMode::Extended};
        hist.open(key);
        for (int i = 0; i < 200 && !(hist.snapshot(key) && !hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
        REQUIRE(hist.snapshot(key));
        REQUIRE_FALSE(hist.snapshot(key)->bars.isEmpty());
        auto send = [&](Millis t, double price, double v) {
            hub::LiveBar lb;
            lb.instrument = in.id;
            lb.bar = bar(t, price, price + 1, price - 1, price, v);
            lb.bar.status = kBarProvisional;
            lb.provider = "test";
            hub.publish(hub::LiveBarTopic{in.id}, lb);
            spin(50);
        };
        send(next, 28, 500);
        send(next, 30, 1000);  // the same minute again: replaced, not added
        send(next + kMin, 40, 3000);
        const auto snap = hist.snapshot(key);
        // Over the whole chart: what the minutes give, whichever bars they fall in.
        double v = 0, pv = 0, p2v = 0;
        for (int i = 0; i < snap->count(); ++i) {
            const auto& b = snap->at(i);
            REQUIRE(std::isfinite(b.vw));
            v += b.v;
            pv += b.vw * b.v;
            p2v += (b.vvar + b.vw * b.vw) * b.v;
        }
        const double old = v - 4000;
        CHECK(old > 0);
        CHECK(pv == Approx(old * 20 + 1000 * 30 + 3000 * 40));
        CHECK(p2v == Approx(old * 400 + 1000 * 900 + 3000 * 1600));
        if (iv == Interval::H1) {
            const auto& last = snap->at(snap->count() - 1);
            CHECK(last.reg_v == 4000);  // the history in this bar was before the open
            CHECK(last.reg_vw == Approx(37.5));
            CHECK(last.reg_vvar == Approx(18.75));
        }
        hist.close(key);
    }
}
