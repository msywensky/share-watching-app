// SPDX-License-Identifier: Apache-2.0
// Built-in indicator: anchored VWAP (swa.vwap).
//
// Inputs (per chart instance, no rebuild):
//   VWAP Settings  Hide VWAP on 1D or Above; Anchor Period; Source; Offset
//   Bands Settings Calculation mode (Standard Deviation or Percentage) and three bands, each with
//                  a switch and a multiplier
//
// Anchor periods:
//   Session (regular)  resets at the regular open (09:30 ET for US instruments); bars outside the
//                      regular session have no value
//   Session (extended) resets at the pre-market open (04:00 ET for US) and includes pre-market
//   Week, Month, Quarter, Year, Decade, Century  reset at the first bar of each period, in the
//                      exchange's time zone (weeks start on Monday)
// On daily and longer bars a session anchor resets on every bar.
// Prices: with the HLC3 source, a chart bar counts with the volume-weighted HLC3 of the 1-minute bars it was built
// from, so VWAP is the same on every intraday chart; a bar without that (1-minute charts, history the provider only
// has in coarser bars) counts as its own HLC3. Any other source is the chart bar's.
// A bar that starts before the regular open and ends after it (09:00-10:00 with pre-market shown) counts in the
// regular session with its part after the open.
// Bands: Standard Deviation = VWAP +/- multiplier x volume-weighted standard deviation since the
// anchor; Percentage = VWAP +/- multiplier % of VWAP.
#pragma once

#include <cmath>
#include <cstdint>
#include <string>

#include <trading/trading.hpp>

class VwapStudy final : public trading::IStudy {
public:
    struct Acc {
        std::int64_t key{INT64_MIN};
        double pv{0}, v{0}, p2v{0};
    };

    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"VWAP", "vwap", "volume", true, false}));
        TRADING_TRY_ASSIGN(hide_daily, b.inputs().group("VWAP Settings").boolean("hide_on_daily", "Hide VWAP on 1D or Above", true));
        TRADING_TRY_ASSIGN(anchor, b.inputs().options("anchor", "Anchor Period", "regular",
                                                       {{"regular", "Session (regular, 09:30 ET for US)"},
                                                        {"extended", "Session (extended, from 04:00 ET)"},
                                                        {"week", "Week"},
                                                        {"month", "Month"},
                                                        {"quarter", "Quarter"},
                                                        {"year", "Year"},
                                                        {"decade", "Decade"},
                                                        {"century", "Century"}}));
        TRADING_TRY_ASSIGN(source, b.inputs().source("source", "Source", "hlc3"));
        TRADING_TRY_ASSIGN(offset, b.inputs().integer("offset", "Offset", 0, -500, 500));
        TRADING_TRY_ASSIGN(mode, b.inputs().group("Bands Settings").options("bands_mode", "Bands Calculation Mode", "stdev",
                                                                             {{"stdev", "Standard Deviation"}, {"percent", "Percentage"}}));
        TRADING_TRY_ASSIGN(on1, b.inputs().boolean("band1", "Bands Multiplier #1", true));
        TRADING_TRY_ASSIGN(m1, b.inputs().floating("band1_mult", "Multiplier #1", 1.0, 0.0, 100.0, 0.5));
        TRADING_TRY_ASSIGN(on2, b.inputs().boolean("band2", "Bands Multiplier #2", false));
        TRADING_TRY_ASSIGN(m2, b.inputs().floating("band2_mult", "Multiplier #2", 2.0, 0.0, 100.0, 0.5));
        TRADING_TRY_ASSIGN(on3, b.inputs().boolean("band3", "Bands Multiplier #3", false));
        TRADING_TRY_ASSIGN(m3, b.inputs().floating("band3_mult", "Multiplier #3", 3.0, 0.0, 100.0, 0.5));

        const std::string a = anchor.value();
        const bool session = a == "regular" || a == "extended";
        intraday_ = b.context().timeframe.is_intraday();
        hidden_ = !intraday_ && hide_daily.value();
        needs_extended_data_ = intraday_ && a == "extended" && b.context().session != SessionSelection::Extended;
        anchor_ = a;
        source_ = source;
        minutes_ = source.value().raw_id() == b.market().hlc3().raw_id();

        // VWAP and its volume-weighted standard deviation since the anchor.
        Series<double> vwap, sd;
        TRADING_TRY_ASSIGN(cv, b.series().computed<double>("vwap"));
        TRADING_TRY_ASSIGN(cs, b.series().computed<double>("stdev"));
        if (hidden_) {
            vwap = cv;  // never set: no values, and the layer shows the notice
            sd = cs;
        } else if (session && intraday_) {
            TRADING_TRY_ASSIGN(an, b.time().anchor(a == "extended" ? SessionSelection::Extended : SessionSelection::Regular));
            if (minutes_) {
                session_ = an.calendar;
            } else {
                TRADING_TRY_ASSIGN(v, b.ta().session_vwap_bands(source, an));
                vwap = v.vwap;
                sd = v.stdev;
            }
        }
        if (!hidden_ && (!session || !intraday_ || minutes_)) {
            computed_ = true;  // from the 1-minute prices, period anchors, and session anchors on daily bars: on_bar()
            vwap = cv;
            sd = cs;
            vwap_out_ = cv;
            sd_out_ = cs;
            TRADING_TRY_ASSIGN(acc, b.state().persistent<Acc>("acc", Acc{}));
            acc_ = acc;
        }

        chart::PlotOptions o;
        o.offset = offset;
        o.line_width = 2.0;
        TRADING_TRY(b.chart().plot("VWAP", vwap, PlotStyle::Line, Color::rgb(41, 98, 255), o));
        const bool pct = mode.value() == "percent";
        const struct {
            bool on;
            double mult;
            Color color;
        } bands[3] = {{on1, m1, Color::rgb(76, 175, 80)}, {on2, m2, Color::rgb(128, 128, 0)}, {on3, m3, Color::rgb(0, 137, 123)}};
        o.line_width = 1.0;
        for (int k = 0; k < 3; ++k) {
            // Always declared (stable plot ids for the Style tab); hidden when switched off.
            const Series<double> width = pct ? vwap * (bands[k].mult / 100.0) : sd * bands[k].mult;
            o.visible = bands[k].on;
            const std::string n = std::to_string(k + 1);
            TRADING_TRY_ASSIGN(up, b.chart().plot("Upper Band #" + n, vwap + width, PlotStyle::Line, bands[k].color, o));
            TRADING_TRY_ASSIGN(dn, b.chart().plot("Lower Band #" + n, vwap - width, PlotStyle::Line, bands[k].color, o));
            if (bands[k].on) TRADING_TRY(b.chart().fill(up, dn, bands[k].color.with_transparency(95), "Bands Fill #" + n));
        }
        return {};
    }

    trading::Result<void> on_bar(trading::BarContext& ctx) override {
        using namespace trading;
        if (ctx.bar_state().is_first_dataset_bar) {
            if (hidden_)
                ctx.diagnostics().log(LogLevel::Warning, "VWAP is hidden on 1D and above (switch off 'Hide VWAP on 1D or Above')");
            else if (needs_extended_data_)
                ctx.diagnostics().log(LogLevel::Warning,
                                      "The extended anchor needs Extended session data; the chart shows the regular session only");
        }
        if (!computed_) return {};
        const auto& bar = ctx.market().bar();
        Value<double> price = ctx.value(source_), volume = bar.volume;
        double variance = 0;  // of the price inside the bar
        if (minutes_ && bar.vwap.has_value()) {
            price = bar.vwap;
            if (bar.vwap_variance.has_value()) variance = bar.vwap_variance.value();
        }
        std::int64_t key;
        if (session_.valid()) {
            auto inst = session_.instance_at(bar.time_open);
            if (anchor_ == "regular" && bar.regular_volume.has_value()) {
                if (!inst) inst = session_.instance_at(bar.time_close - 1);
                price = bar.regular_vwap;
                volume = bar.regular_volume;
                variance = bar.regular_variance.has_value() ? bar.regular_variance.value() : 0;
            }
            if (!inst) return {};  // outside the anchored session
            key = inst->start;
        } else {
            if (bar.missing) return {};  // no data for this slot: VWAP and its bands are missing here
            key = period_key(ctx, bar.time_open);
        }
        Acc& acc = ctx.state().modify(acc_);
        if (key != acc.key) acc = Acc{key};
        if (price.has_value() && volume.has_value() && volume.value() > 0) {
            const double p = price.value(), v = volume.value();
            acc.pv += p * v;
            acc.v += v;
            acc.p2v += (p * p + variance) * v;
        }
        if (acc.v > 0) {
            const double vw = acc.pv / acc.v;
            TRADING_TRY(ctx.series().set(vwap_out_, Value<double>::of(vw)));
            TRADING_TRY(ctx.series().set(sd_out_, Value<double>::of(std::sqrt(std::max(0.0, acc.p2v / acc.v - vw * vw)))));
        }
        return {};
    }

private:
    // The anchor period a bar belongs to, from its open time in the exchange's time zone.
    std::int64_t period_key(trading::BarContext& ctx, trading::Timestamp t) const {
        using namespace trading;
        const auto* zone = ctx.time().exchange_zone();
        const std::int64_t local = zone ? zone->utc_to_local(t) : t;
        const std::int64_t days = time::floor_div(local, 86400000LL);
        int y = 0;
        unsigned m = 0, d = 0;
        time::civil_from_days(days, y, m, d);
        if (anchor_ == "week") return days - time::weekday_from_days(days);
        if (anchor_ == "month") return std::int64_t(y) * 12 + m;
        if (anchor_ == "quarter") return std::int64_t(y) * 4 + (m - 1) / 3;
        if (anchor_ == "year") return y;
        if (anchor_ == "decade") return time::floor_div(y, 10);
        if (anchor_ == "century") return time::floor_div(y, 100);
        return days;  // a session anchor on daily or longer bars: every bar starts a new period
    }

    std::string anchor_;
    trading::Series<double> source_;
    trading::time::SessionCalendar session_;  // session anchors with the HLC3 source on intraday bars
    bool minutes_{false};                     // the HLC3 source: the 1-minute prices behind each bar
    trading::ComputedSeries<double> vwap_out_, sd_out_;
    trading::StateCell<Acc> acc_;
    bool computed_{false};
    bool intraday_{true};
    bool hidden_{false};
    bool needs_extended_data_{false};
};

TRADING_REGISTER_STUDY(VwapStudy, "swa.vwap", 1)
