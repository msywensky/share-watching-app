// SPDX-License-Identifier: Apache-2.0
#include "ui/analysis_text.hpp"

#include <QDateTime>
#include <QTimeZone>

#include <algorithm>
#include <cmath>

#include "base/format.hpp"

namespace swa::ui {

using analysis::Cross;
using analysis::Drift;
using analysis::LevelKind;
using analysis::Phase;
using analysis::Reading;
using analysis::Why;

namespace {
const QString kUp = QStringLiteral("▲"), kDown = QStringLiteral("▼"), kNothing = QStringLiteral("—"), kWaiting = QStringLiteral("·");
const QString kDot = QStringLiteral(" · ");

QString mark_of(int dir) { return dir > 0 ? kUp : dir < 0 ? kDown : kNothing; }

// `unit`: what TooLittle counts.
QString why_text(Why why, int needs, int has, const char* unit, bool failed) {
    switch (why) {
        case Why::None: return {};
        case Why::Loading: return failed ? kNothing : kWaiting;
        case Why::Unavailable: return "Not available for this symbol";
        case Why::TooLittle: return QString("Needs %1 %2, has %3").arg(fmt::quantity(needs), unit, fmt::quantity(has));
        case Why::NoVolume: return "No volume for this symbol";
        case Why::NoTrades: return "No trades";
        case Why::Incomplete: return "Incomplete data";
        case Why::BeforeOpen: return "After the open";
        case Why::TooEarly: return "After the first 5 minutes";
    }
    return {};
}
template <class T>
QString why_text(const Reading<T>& r, const char* unit, const AnalysisView& v) {
    return why_text(r.why, r.needs, r.has, unit, v.failed);
}

// The row with why there is no value in it: true when there is one.
template <class T>
bool filled(ReadingText& t, const AnalysisView& v, const Reading<T> analysis::Readings::*field, const char* unit) {
    if (!v.readings) {
        t.value = v.failed ? kNothing : kWaiting;
        return false;
    }
    const auto& r = v.readings->*field;
    t.ok = r.ok();
    if (!t.ok) t.value = why_text(r, unit, v);
    return t.ok;
}

QString lower_first(QString s) {
    if (!s.isEmpty()) s[0] = s[0].toLower();
    return s;
}

// The 5-minute bars, which most readings need, aren't there.
bool no_minutes(const AnalysisView& v) { return !v.readings || v.readings->arrow(analysis::Frame::M5).why == Why::Loading; }

QString price_text(double p, double like) { return fmt::price(p, auto_decimals(std::isfinite(like) ? like : p)); }

// "+0.37%"; no sign on a distance that shows as 0.
QString signed_text(double v, int decimals, const QString& unit = {}) {
    if (!std::isfinite(v)) return kNothing;
    const QString plain = fmt::number(std::fabs(v), decimals);
    return (plain == fmt::number(0, decimals) ? plain : fmt::number_signed(v, decimals)) + unit;
}

ReadingText cross_text(const QString& name, const AnalysisView& v, const Reading<Cross> analysis::Readings::*field, int fast, int slow,
                       const char* unit) {
    ReadingText t;
    t.name = name;
    t.tip = QString("The average of the last %1 bars (EMA) against that of the last %2, on closed bars").arg(fast).arg(slow);
    if (!filled(t, v, field, unit)) return t;
    const Cross& c = (v.readings->*field).value;
    t.dir = c.dir();
    t.mark = mark_of(t.dir);
    if (v.narrow) t.value = QString("EMA %1 / %2").arg(fast).arg(slow);
    else
        t.value = QString("EMA %1 %2 %3 EMA %4 %5")
                      .arg(QString::number(fast), price_text(c.fast, v.readings->price), t.dir > 0 ? "over" : t.dir < 0 ? "under" : "at", QString::number(slow),
                           price_text(c.slow, v.readings->price));
    return t;
}

QString level_name(LevelKind k, bool closed) {
    const QString day = closed ? "Session " : "Today's ";
    switch (k) {
        case LevelKind::YearHigh: return "52-week high";
        case LevelKind::YearLow: return "52-week low";
        case LevelKind::DayHigh: return day + "high";
        case LevelKind::DayOpen: return day + "open";
        case LevelKind::DayLow: return day + "low";
        case LevelKind::PreMarketHigh: return "Pre-market high";
        case LevelKind::PreMarketLow: return "Pre-market low";
        case LevelKind::PreviousHigh: return "Previous high";
        case LevelKind::PreviousClose: return "Previous close";
        case LevelKind::PreviousLow: return "Previous low";
        case LevelKind::Vwap: return "VWAP";
        case LevelKind::OpeningRangeHigh: return "Opening range high";
        case LevelKind::OpeningRangeLow: return "Opening range low";
        case LevelKind::WhipTop: return "Whip zone top";
        case LevelKind::WhipBottom: return "Whip zone bottom";
    }
    return {};
}
// "Today's low, opening range low"
QString level_names(const QVector<LevelKind>& kinds, bool closed) {
    QString out;
    for (const auto k : kinds) {
        const QString n = level_name(k, closed);
        out += out.isEmpty() ? n : ", " + (k == LevelKind::Vwap ? n : lower_first(n));
    }
    return out;
}
}  // namespace

QString trend_summary(const AnalysisView& v) {
    if (no_minutes(v) && !v.failed) return "Loading…";
    if (!v.readings) return {};
    int have = 0;
    for (const auto& a : v.readings->arrows) have += a.ok();
    if (!have) return {};
    const int up = v.readings->up(), down = v.readings->down();
    if (up == down) return QString("%1 up, %2 down").arg(up).arg(down);
    return QString("%1 of %2 %3").arg(std::max(up, down)).arg(have).arg(up > down ? "up" : "down");
}

QVector<TrendCell> trend_cells(const AnalysisView& v) {
    static const char* const frames[] = {"1m", "5m", "15m", "1H", "4H", "1D"};
    QVector<TrendCell> out;
    for (int i = 0; i < analysis::kFrames; ++i) {
        TrendCell c{frames[i], v.failed ? kNothing : kWaiting, 0, {}};
        if (v.readings) {
            const auto& a = v.readings->arrows[size_t(i)];
            if (a.ok()) {
                c.dir = a.value.dir();
                c.mark = mark_of(c.dir);
                c.tip = QString("EMA 8 %1 EMA 21 on closed %2 bars").arg(c.dir > 0 ? "above" : c.dir < 0 ? "below" : "at", c.frame);
            } else if (a.why != Why::Loading) {
                c.mark = kNothing;
                c.tip = why_text(a, "closed bars", v);
            }
        }
        out.push_back(c);
    }
    return out;
}

ReadingText hourly_text(const AnalysisView& v) { return cross_text("Hourly", v, &analysis::Readings::hourly, 20, 50, "hourly bars"); }
ReadingText daily_text(const AnalysisView& v) { return cross_text("Daily", v, &analysis::Readings::daily, 50, 200, "daily bars"); }

QString today_heading(const AnalysisView& v) {
    if (!v.readings || v.readings->phase == Phase::Unknown) return "Today";
    const QDate day = QDate(1970, 1, 1).addDays(v.readings->session.trading_day);
    const QString name = fmt::english_dates().toString(day, "ddd d MMM");
    if (v.readings->phase == Phase::Closed) return "Last session, " + name;
    const Millis now = v.now > 0 ? v.now : v.readings->as_of;
    const QDate today = QDateTime::fromMSecsSinceEpoch(v.zone ? v.zone->utc_to_local(now) : now, QTimeZone::UTC).date();
    return day == today ? "Today" : name;
}

QString time_text(Millis t, Millis now, const trading::time::TimeZone* zone) {
    const auto local = [zone](Millis ms) { return QDateTime::fromMSecsSinceEpoch(zone ? zone->utc_to_local(ms) : ms, QTimeZone::UTC); };
    const QDateTime at = local(t);
    return fmt::english_dates().toString(at, at.date() == local(now).date() ? "HH:mm" : "d MMM HH:mm");
}

QString as_of_text(const AnalysisView& v) {
    if (no_minutes(v)) return v.failed ? QString() : "Loading…";
    if (v.readings->phase == Phase::Closed) return {};
    return time_text(v.readings->as_of, v.readings->as_of, v.zone.get());
}

ReadingText vwap_text(const AnalysisView& v) {
    ReadingText t;
    t.name = "VWAP";
    t.tip = "The price against the volume-weighted average since the open, in % and in standard deviations (σ)";
    if (!filled(t, v, &analysis::Readings::vwap, "bars")) return t;
    const auto& w = v.readings->vwap.value;
    t.value = price_text(w.vwap, v.readings->price);
    if (std::isfinite(v.price)) {
        t.value += kDot + signed_text(w.percent(v.price), 2, "%");
        if (const double s = w.sigma(v.price); std::isfinite(s)) t.value += kDot + signed_text(s, 1, "σ");
    }
    if (!v.narrow && v.readings->phase != Phase::Closed)
        t.note = w.drift == Drift::Away ? "moving away" : w.drift == Drift::Back ? "coming back" : w.drift == Drift::Crossed ? "crossed" : "";
    return t;
}

ReadingText move_text(const AnalysisView& v) {
    ReadingText t;
    t.name = "Last 70 min";
    t.tip = "The change over the last fourteen 5-minute bars, and as a share of the 14-day ATR";
    if (!filled(t, v, &analysis::Readings::move, "bars")) return t;
    const auto& m = v.readings->move.value;
    if (m.since_open) t.name = "Since the open";
    t.value = signed_text(m.percent, 2, "%");
    if (std::isfinite(m.atr_share)) t.value += kDot + fmt::number(std::fabs(m.atr_share), 2) + " ATR";
    return t;
}

ReadingText pace_text(const AnalysisView& v) {
    ReadingText t;
    t.name = "Pace";
    t.tip = "The average range of the last five 5-minute bars, against that of the last twenty";
    if (!filled(t, v, &analysis::Readings::pace, "5-minute bars")) return t;
    const int s = v.readings->pace.value.speed();
    t.value = s > 0 ? "Fast" : s < 0 ? "Slow" : "Normal";
    return t;
}

ReadingText range_text(const AnalysisView& v) {
    ReadingText t;
    t.name = "Day's range";
    t.tip = "The session's range, with a gap from the previous close, as a share of the 14-day ATR";
    if (!filled(t, v, &analysis::Readings::range, "daily bars")) return t;
    const auto& d = v.readings->range.value;
    t.value = price_text(d.range, v.readings->price) + kDot + fmt::percent(d.share(), 0) + " of ATR";
    if (!v.narrow) t.value += " " + price_text(d.atr, v.readings->price);
    t.share = d.share();
    return t;
}

ReadingText volume_text(const AnalysisView& v) {
    ReadingText t;
    t.name = "Volume";
    t.tip = "To the last closed 5-minute bar, against the average to the same time after the open over the last 20 sessions";
    if (!filled(t, v, &analysis::Readings::volume, "sessions")) return t;
    const auto& u = v.readings->volume.value;
    t.value = fmt::number(u.ratio(), 1) + (v.readings->phase == Phase::Closed ? "× a usual day" : "× usual by now");
    t.tip = QString("%1 so far, against %2 on average. ").arg(fmt::quantity(std::round(u.so_far)), fmt::quantity(std::round(u.usual))) + t.tip;
    return t;
}

LevelsText levels_text(const AnalysisView& v, bool all) {
    LevelsText out;
    if (!v.readings) return out;
    const auto& r = *v.readings;
    const bool closed = r.phase == Phase::Closed;
    const double price = std::isfinite(v.price) ? v.price : r.price;
    const int decimals = auto_decimals(price);
    const auto every = analysis::level_rows(r.levels, price, decimals, 0);
    const auto nearest = analysis::level_rows(r.levels, price, decimals, kNearestLevels);
    const bool priced = std::isfinite(price);
    out.total = int(every.size()) - priced;
    out.hidden = int(every.size() - nearest.size());
    if (out.total > 0)
        for (const auto& l : all ? every : nearest) {
            if (l.is_price()) {
                out.rows.push_back({closed ? "Last price" : "Price", fmt::price(price, decimals), {}, {}, true});
                continue;
            }
            LevelText t{level_names(l.kinds, closed), fmt::price(l.price, decimals), {}, {}, false};
            if (priced) {
                t.points = signed_text(l.price - price, decimals);
                t.percent = signed_text((l.price / price - 1) * 100, 2, "%");
            }
            out.rows.push_back(t);
        }
    // The rest, by reason: not what is only waiting for its time, or didn't trade.
    QVector<QPair<QString, QString>> why;  // reason, names
    static const struct {
        const char* name;
        LevelKind kind;
        const char* unit;
    } groups[] = {{"52 weeks", LevelKind::YearHigh, "weeks"},
                  {"Today", LevelKind::DayHigh, "bars"},
                  {"Pre-market", LevelKind::PreMarketHigh, "bars"},
                  {"Previous day", LevelKind::PreviousHigh, "bars"},
                  {"VWAP", LevelKind::Vwap, "bars"},
                  {"Opening range", LevelKind::OpeningRangeHigh, "bars"},
                  {"Whip zone", LevelKind::WhipTop, "2-minute bars"}};
    for (const auto& g : groups) {
        const auto& l = r.level(g.kind);
        if (l.why != Why::Unavailable && l.why != Why::TooLittle && l.why != Why::Incomplete) continue;
        const QString reason = lower_first(why_text(l, g.unit, v)), name = closed && g.kind == LevelKind::DayHigh ? "Session" : g.name;
        const auto same = std::find_if(why.begin(), why.end(), [&](const auto& w) { return w.first == reason; });
        if (same == why.end()) why.push_back({reason, name});
        else same->second += ", " + (g.kind == LevelKind::Vwap ? name : lower_first(name));
    }
    for (const auto& [reason, names] : std::as_const(why)) out.notes << names + ": " + reason;
    return out;
}

}  // namespace swa::ui
