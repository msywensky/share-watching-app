// SPDX-License-Identifier: Apache-2.0
// swa_analysis: the readings of the watchlist's Analysis tab (docs/watchlist-analysis-plan.md, decision 0025). Pure
// functions: bars, session times and a price in, values out. No widget, network, store or service, so calculate() runs
// on any thread. Every reading is either a value or the reason why there is none; the words for both are the tab's.
//
// Bars are closed when their end is in the past (never by kBarProvisional, which marks any recent bar), and
// placeholders are left out before anything is calculated. Regular-session bars unless a reading says otherwise.
#pragma once

#include <QVector>

#include <array>
#include <cmath>

#include <trading/time/session.hpp>

#include "base/types.hpp"

namespace swa::analysis {

// Why a reading has no value.
enum class Why {
    None,         // it has one
    Loading,      // its series isn't there yet
    Unavailable,  // the provider has no bars fine enough for this symbol
    TooLittle,    // too little history: `needs` and `has`
    NoVolume,     // the symbol has none (an index)
    NoTrades,     // nothing traded in the time it covers
    Incomplete,   // bars of that time are missing
    BeforeOpen,   // the session shown hasn't opened yet
    TooEarly,     // the session is too young: no 5-minute bar has closed, or the opening range isn't over
};

template <class T>
struct Reading {
    T value{};
    Why why{Why::Loading};
    int needs{0}, has{0};  // TooLittle
    bool ok() const { return why == Why::None; }
    static Reading of(T v) { return {std::move(v), Why::None}; }
    static Reading no(Why w) { return {T{}, w}; }
    static Reading too_little(int needs, int has) { return {T{}, Why::TooLittle, needs, has}; }
};

// ---------------------------------------------------------------- Trend
enum class Frame { M1, M5, M15, H1, H4, D1 };
constexpr int kFrames = 6;

// A fast moving average against a slow one, both on closed bars.
struct Cross {
    double fast{kNaN}, slow{kNaN};
    int dir() const { return fast > slow ? 1 : fast < slow ? -1 : 0; }
};

// ---------------------------------------------------------------- Today
enum class Drift { None, Away, Back, Crossed };

struct Vwap {
    double vwap{kNaN};
    double sd{0};               // 0: the price hasn't moved
    Drift drift{Drift::None};   // against 10 minutes ago; None: about the same, or nothing to compare with
    double percent(double price) const { return (price / vwap - 1) * 100; }
    double sigma(double price) const { return sd > 0 ? (price - vwap) / sd : kNaN; }
};

// The change over the last fourteen 5-minute bars.
struct Move {
    double percent{0};
    double atr_share{kNaN};  // of the daily ATR; NaN without one
    bool since_open{false};  // the session is younger than that: from its open
};

struct Pace {
    double ratio{1};  // the average range of the last five 5-minute bars, against that of the last twenty
    int speed() const { return ratio >= 1.5 ? 1 : ratio <= 0.7 ? -1 : 0; }  // fast, slow, normal
};

struct DayRange {
    double range{0}, atr{0};  // the session's true range
    double share() const { return range / atr; }
};

struct Volume {
    double so_far{0}, usual{0};  // to the last closed 5-minute bar; `usual`: to the same time after the open, on average
    double ratio() const { return so_far / usual; }
};

// ---------------------------------------------------------------- Key levels
enum class LevelKind {
    YearHigh, DayHigh, DayOpen, DayLow, PreMarketHigh, PreMarketLow, PreviousHigh, PreviousClose, PreviousLow,
    Vwap, OpeningRangeHigh, OpeningRangeLow, WhipTop, WhipBottom, YearLow
};
constexpr int kLevels = 15;

using Levels = std::array<Reading<double>, kLevels>;  // by LevelKind

// ---------------------------------------------------------------- the calculation
enum class Phase {
    Unknown,     // no session is known
    BeforeOpen,  // the session shown opens later today, and its pre-market has begun
    Open,
    Closed,      // the session shown is the last one
};

// A null series is "not loaded yet". What is given is used as it is, so a series whose request failed still gives what its
// stored bars allow.
struct Inputs {
    BarSeriesPtr m5, m1;  // extended hours
    BarSeriesPtr d1;
    // The hours the charts place their bars by (MarketCalendar::calendar), for the same bars as theirs.
    trading::time::SessionCalendar regular, extended;
    Millis now{0};
    double price{kNaN};  // the live price; NaN: the newest bar's close
};

struct Readings {
    Phase phase{Phase::Unknown};
    trading::time::SessionInstance session;  // the regular session shown; its own length, early closes included
    Millis as_of{0};
    double price{kNaN};

    std::array<Reading<Cross>, kFrames> arrows;  // EMA 8 and 21, by Frame
    Reading<Cross> hourly;                       // EMA 20 and 50
    Reading<Cross> daily;                        // EMA 50 and 200
    int up() const { return count(1); }
    int down() const { return count(-1); }

    Reading<double> atr;  // 14 days, Wilder's, over the daily bars before the session
    Reading<Vwap> vwap;
    Reading<Move> move;
    Reading<Pace> pace;
    Reading<DayRange> range;
    Reading<Volume> volume;
    Levels levels;

    const Reading<double>& level(LevelKind k) const { return levels[size_t(k)]; }
    const Reading<Cross>& arrow(Frame f) const { return arrows[size_t(f)]; }

private:
    int count(int dir) const {
        int n = 0;
        for (const auto& a : arrows) n += a.ok() && a.value.dir() == dir;
        return n;
    }
};

Readings calculate(const Inputs& in);

// ---------------------------------------------------------------- the levels around a price (cheap: with every price)
struct LevelRow {
    QVector<LevelKind> kinds;  // more than one when they show as the same price; empty: the price itself
    double price{kNaN};
    bool is_price() const { return kinds.isEmpty(); }
};
// Highest first, with the price among them (a level at the price is below it). `decimals` as in fmt::price; `nearest`:
// only so many rows on each side, 0 for all.
QVector<LevelRow> level_rows(const Levels& levels, double price, int decimals, int nearest);

// ---------------------------------------------------------------- the averages (the EMA is held to the built-in by a test)
double sma(const QVector<double>& v, int length);  // of the last `length`; NaN with fewer
double ema(const QVector<double>& v, int length);  // seeded with the mean of the first `length`; NaN with fewer

}  // namespace swa::analysis
