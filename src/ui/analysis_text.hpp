// SPDX-License-Identifier: Apache-2.0
// swa_ui: the words of the watchlist's Analysis tab (watchlist analysis plan, "The readings" and "When a reading can't be
// shown"): readings in, texts out. No widget here, so each case is tested on its own.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

#include <trading/time/tz.hpp>

#include "analysis/analysis.hpp"

namespace swa::ui {

// What the texts are made from. No readings yet: every row is "·".
struct AnalysisView {
    const analysis::Readings* readings{nullptr};
    double price{kNaN};   // the live price, else the readings'
    bool failed{false};   // a request failed and nothing is on its way: what isn't there won't come ("—", not "·")
    bool narrow{false};   // the short forms
    Millis now{0};        // the clock; 0: the readings' own time
    std::shared_ptr<const trading::time::TimeZone> zone;  // the exchange's
};

// One row: a name, then at the right an up or down mark in its colour, the value and a dimmed note.
struct ReadingText {
    QString name;
    QString mark;
    int dir{0};
    QString value;
    QString note;
    bool ok{false};    // false: `value` says why there is none, and is dimmed
    double share{-1};  // of the bar under the row (1 = full); negative: none
    QString tip;
    friend bool operator==(const ReadingText&, const ReadingText&) = default;
};
struct TrendCell {
    QString frame, mark;
    int dir{0};
    QString tip;
    friend bool operator==(const TrendCell&, const TrendCell&) = default;
};
struct LevelText {
    QString name, price, points, percent;  // the distances are the level less the price
    bool now{false};                       // the price itself
    friend bool operator==(const LevelText&, const LevelText&) = default;
};
struct LevelsText {
    QVector<LevelText> rows;
    int total{0};       // levels there are, in rows, shown or not
    int hidden{0};      // of them, beyond the nearest: what "Show all" adds
    QStringList notes;  // the levels that can't be shown, and why
};

QString trend_summary(const AnalysisView& v);        // "5 of 6 up"
QVector<TrendCell> trend_cells(const AnalysisView& v);
ReadingText hourly_text(const AnalysisView& v);
ReadingText daily_text(const AnalysisView& v);
QString today_heading(const AnalysisView& v);        // "Today"; "Last session, Fri 4 Dec"; "Fri 4 Dec": readings left from that day
QString as_of_text(const AnalysisView& v);           // "13:42", the exchange's time the readings are for; the heading has the date when closed
// "13:42", or "30 Dec 15:59" for another day than `now`'s.
QString time_text(Millis t, Millis now, const trading::time::TimeZone* zone);
ReadingText vwap_text(const AnalysisView& v);
ReadingText move_text(const AnalysisView& v);
ReadingText pace_text(const AnalysisView& v);
ReadingText range_text(const AnalysisView& v);
ReadingText volume_text(const AnalysisView& v);
LevelsText levels_text(const AnalysisView& v, bool all);
constexpr int kNearestLevels = 3;  // each side of the price (E4)

}  // namespace swa::ui
