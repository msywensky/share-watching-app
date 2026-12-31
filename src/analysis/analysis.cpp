// SPDX-License-Identifier: Apache-2.0
#include "analysis/analysis.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>

#include "base/format.hpp"
#include "history/history.hpp"
#include "history/transforms.hpp"

namespace swa::analysis {

using trading::time::SessionCalendar;
using trading::time::SessionInstance;

namespace {
constexpr Millis kMinute = 60000;
constexpr Millis kBar5 = 5 * kMinute;
constexpr Millis kDay = 86400000;
constexpr Millis kQuiet = 15 * kMinute;          // a shorter run without bars is a quiet market
constexpr Millis kOpeningRange = 15 * kMinute;  // E3
constexpr Millis kMoveSpan = 14 * kBar5;
constexpr Millis kDriftSpan = 10 * kMinute;
constexpr double kDriftStep = 0.25;             // standard deviations
constexpr int kFast = 8, kSlow = 21;
constexpr int kAtrDays = 14;
constexpr int kPaceBars = 5, kPaceUsual = 20;
constexpr int kVolumeSessions = 20;
constexpr int kWhipFast = 20, kWhipSlow = 200;  // 2-minute bars
constexpr int kMinuteSessions = 10;             // of the 1-minute bars: ten are plenty for EMA 21 and SMA 200

using Bars = std::span<const BarRec>;

// The bars that start in [from, to).
Bars between(const QVector<BarRec>& v, Millis from, Millis to) {
    const auto before = [](const BarRec& b, Millis t) { return b.t < t; };
    const auto a = std::lower_bound(v.cbegin(), v.cend(), from, before);
    const auto b = std::lower_bound(a, v.cend(), std::max(from, to), before);
    return Bars(v.constData() + (a - v.cbegin()), size_t(b - a));
}

double high_of(Bars bars) {
    double h = kNaN;
    for (const auto& b : bars) h = std::fmax(h, std::max({b.h, b.o, b.c}));
    return h;
}
double low_of(Bars bars) {
    double l = kNaN;
    for (const auto& b : bars) l = std::fmin(l, std::min({b.l, b.o, b.c}));
    return l;
}

QVector<double> closes(const QVector<BarRec>& bars, Millis closed_by) {
    QVector<double> out;
    out.reserve(bars.size());
    for (const auto& b : bars)
        if (b.t_end <= closed_by) out.push_back(b.c);
    return out;
}

Reading<Cross> cross(const QVector<double>& v, int fast, int slow) {
    if (v.size() < slow) return Reading<Cross>::too_little(slow, int(v.size()));
    return Reading<Cross>::of({ema(v, fast), ema(v, slow)});
}

// The bars of a series with its live ones, from `from` on, and the slots it has no data for.
struct Loaded {
    QVector<BarRec> bars;
    QVector<Millis> holes;  // in runs of kQuiet and more (HistoryService marks shorter ones for a source of 5-minute bars)
    Millis first{0};  // where the series starts: what is before it isn't loaded
    Loaded() = default;
    Loaded(const BarSeries& s, Millis from) {
        const int n = s.count();
        if (n > 0) first = s.at(0).t;
        int i = 0;
        for (int end = n; i < end;) {  // the first bar from `from` on
            const int mid = i + (end - i) / 2;
            if (s.at(mid).t < from) i = mid + 1;
            else end = mid;
        }
        bars.reserve(n - i);
        qsizetype run = 0;  // where the current run starts in `holes`
        Millis run_from = 0, run_to = 0;
        auto end_run = [&] {
            if (run_to - run_from < kQuiet) holes.resize(run);
            run = holes.size();
        };
        for (; i < n; ++i) {
            const BarRec& b = s.at(i);
            if (!is_placeholder(b)) {
                bars.push_back(b);
                continue;
            }
            if (b.t != run_to || holes.size() == run) {
                end_run();
                run_from = b.t;
            }
            holes.push_back(b.t);
            run_to = b.t_end;
        }
        end_run();
    }
    bool hole(Millis from, Millis to) const {
        const auto it = std::lower_bound(holes.cbegin(), holes.cend(), from);
        return it != holes.cend() && *it < to;
    }
};

QVector<SessionInstance> sessions_between(const SessionCalendar& cal, Millis from, Millis to) {
    QVector<SessionInstance> out;
    auto s = cal.instance_at(from);
    if (!s) s = cal.next_start_at_or_after(from);
    for (; s && s->start < to; s = cal.next_start_at_or_after(s->end)) out.push_back(*s);
    return out;
}

struct Calculation {
    const Inputs& in;
    Readings r;
    const Millis now;
    Loaded five, one;              // every hour of the day
    QVector<BarRec> five_regular;  // the regular session's
    QVector<BarRec> one_regular;
    Why five_why{Why::Loading}, one_why{Why::Loading};  // None: usable
    QVector<SessionInstance> sessions;                  // up to the one shown, which is the last
    const BarRec* previous_day{nullptr};  // its daily bar, in run()'s `days`
    Millis session_to{0};  // now, or the session's end
    Millis closed_to{0};   // the end of its last whole 5 minutes

    explicit Calculation(const Inputs& i) : in(i), now(i.now) {}

    bool shown_open() const { return r.phase == Phase::Open; }
    const SessionInstance& shown() const { return r.session; }
    const SessionInstance* previous() const { return sessions.size() > 1 ? &sessions[sessions.size() - 2] : nullptr; }
    Bars today() const { return between(five_regular, shown().start, session_to); }
    // Why nothing can be said about the session shown from the 5-minute bars, or None.
    Why today_why() const {
        if (five_why != Why::None) return five_why;
        if (r.phase == Phase::BeforeOpen) return Why::BeforeOpen;
        if (five.hole(shown().start, session_to)) return Why::Incomplete;
        return today().empty() ? Why::NoTrades : Why::None;
    }

    Readings run() {
        r.as_of = now;
        load();
        if (!find_session()) {
            leave_out(Why::Unavailable);
            return r;
        }
        price();
        const auto days = daily_bars();
        trend(days);
        volatility(days);
        vwap();
        move();
        pace();
        volume();
        levels(days);
        return r;
    }

    void load() {
        if (in.m5) {
            five_why = in.m5->source == "1m" || in.m5->source == "5m" ? Why::None : Why::Unavailable;
            if (five_why == Why::None) five = Loaded(*in.m5, 0);
        }
        five_regular = history::filter_session(five.bars, in.regular);
    }

    bool find_session() {
        if (!in.regular.valid()) return false;
        // Two weeks hold a session whatever the holidays, when no 5-minute bar says how far back to go.
        const Millis from = five.first > 0 ? std::min(five.first, now - 14 * kDay) : now - 14 * kDay;
        sessions = sessions_between(in.regular, from, now + 1);
        r.phase = !sessions.isEmpty() && now < sessions.constLast().end ? Phase::Open : Phase::Closed;
        // Before today's open, from the start of its pre-market.
        if (r.phase == Phase::Closed && in.extended.valid())
            if (const auto e = in.extended.instance_at(now))
                if (const auto next = in.regular.next_start_at_or_after(now); next && next->start < e->end) {
                    sessions.push_back(*next);
                    r.phase = Phase::BeforeOpen;
                }
        if (sessions.isEmpty()) {
            r.phase = Phase::Unknown;
            return false;
        }
        r.session = sessions.constLast();
        session_to = std::clamp<Millis>(now, shown().start, shown().end);
        closed_to = shown().start + (session_to - shown().start) / kBar5 * kBar5;
        if (in.m1) {
            one_why = in.m1->source == "1m" ? Why::None : Why::Unavailable;
            if (one_why == Why::None) {
                one = Loaded(*in.m1, sessions[std::max<qsizetype>(0, sessions.size() - kMinuteSessions)].start);
                one_regular = history::filter_session(one.bars, in.regular);
            }
        }
        return true;
    }

    void leave_out(Why why) {
        for (auto& a : r.arrows) a = Reading<Cross>::no(why);
        for (auto& l : r.levels) l = Reading<double>::no(why);
        r.hourly = r.daily = Reading<Cross>::no(why);
        r.atr = Reading<double>::no(why);
        r.vwap = Reading<Vwap>::no(why);
        r.move = Reading<Move>::no(why);
        r.pace = Reading<Pace>::no(why);
        r.range = Reading<DayRange>::no(why);
        r.volume = Reading<Volume>::no(why);
    }

    void price() {
        r.price = in.price;
        if (std::isfinite(r.price)) return;
        if (!five.bars.isEmpty()) r.price = five.bars.constLast().c;
        else if (in.d1)
            for (int i = in.d1->count() - 1; i >= 0 && !std::isfinite(r.price); --i) r.price = in.d1->at(i).c;
    }

    std::int64_t day_of(const BarRec& daily) const { return in.regular.local_day(daily.t); }

    // The daily bars of the finished sessions, the one shown included once it is over.
    struct Days {
        QVector<BarRec> bars;
        Why before{Why::None};  // why the session before the one shown is left out, though it has a bar or should have
        Why all{Why::None};     // the same for that one or the one shown
    };

    // Why a finished session's daily bar can't be made from its 5-minute bars, or None.
    Why minutes_why(const SessionInstance& s) const {
        if (five_why != Why::None) return five_why == Why::Loading ? Why::Loading : Why::Incomplete;
        if (s.start < five.first || five.hole(s.start, s.end)) return Why::Incomplete;
        return between(five_regular, s.start, s.end).empty() ? Why::NoTrades : Why::None;
    }
    BarRec day_from_minutes(const SessionInstance& s) const {
        const Bars bars = between(five_regular, s.start, s.end);
        BarRec b = bars.front();
        b.h = high_of(bars);
        b.l = low_of(bars);
        b.c = bars.back().c;
        return b;
    }

    // A provisional daily bar isn't trusted: the series may have been loaded while that session was open and hold only part of
    // it, and one that a chart keeps open has the after-hours trades in it too. The 5-minute bars give the day instead, and a
    // day the series doesn't have yet. Where they can't, the last two sessions are left out with the reason. An older one is
    // used as it is: one bar that far back hardly moves an average.
    Days daily_bars() const {
        Days out;
        if (!in.d1) {
            out.before = out.all = Why::Loading;
            return out;
        }
        const auto shown_day = shown().trading_day;
        const bool over = r.phase == Phase::Closed;
        auto leave = [&](std::int64_t day, Why why) {
            out.all = why;
            if (day != shown_day) out.before = why;
        };
        const auto recent = [&](std::int64_t day) { return day == shown_day || (previous() && day == previous()->trading_day); };
        out.bars.reserve(in.d1->count() + 1);
        std::optional<std::int64_t> last;
        for (int i = 0; i < in.d1->count(); ++i) {
            const BarRec& b = in.d1->at(i);
            const auto day = day_of(b);
            if (is_placeholder(b) || day > shown_day || (day == shown_day && !over)) continue;
            last = day;
            const auto s = is_provisional(b) ? std::lower_bound(sessions.cbegin(), sessions.cend(), day,
                                                                [](const SessionInstance& x, std::int64_t d) { return x.trading_day < d; })
                                             : sessions.cend();
            if (s == sessions.cend() || s->trading_day != day) {
                out.bars.push_back(b);
                continue;
            }
            if (const Why why = minutes_why(*s); why == Why::None) out.bars.push_back(day_from_minutes(*s));
            else if (recent(day)) leave(day, why == Why::NoTrades ? Why::Incomplete : why);
            else out.bars.push_back(b);
        }
        if (!last) return out;
        for (const auto& s : sessions) {
            if (s.trading_day <= *last || (s.trading_day == shown_day && !over)) continue;
            if (const Why why = minutes_why(s); why == Why::None) out.bars.push_back(day_from_minutes(s));
            else if (why != Why::NoTrades && recent(s.trading_day)) leave(s.trading_day, why);
        }
        return out;
    }

    void trend(const Days& days) {
        auto arrow = [&](Frame f) -> Reading<Cross>& { return r.arrows[size_t(f)]; };
        arrow(Frame::M1) = one_why == Why::None ? cross(closes(one_regular, now), kFast, kSlow) : Reading<Cross>::no(one_why);
        const struct {
            Frame frame;
            int minutes;
        } built[] = {{Frame::M5, 5}, {Frame::M15, 15}, {Frame::H1, 60}, {Frame::H4, 240}};
        for (const auto& b : built) {
            if (five_why != Why::None) {
                arrow(b.frame) = Reading<Cross>::no(five_why);
                continue;
            }
            // From bars cut to the session, so an hour starts at the open.
            const auto v = closes(b.minutes == 5 ? five_regular : history::aggregate_intraday(five_regular, b.minutes, in.regular, false, nullptr), now);
            arrow(b.frame) = cross(v, kFast, kSlow);
            if (b.frame == Frame::H1) r.hourly = cross(v, 20, 50);
        }
        if (five_why != Why::None) r.hourly = Reading<Cross>::no(five_why);
        if (days.all != Why::None) {
            arrow(Frame::D1) = r.daily = Reading<Cross>::no(days.all);
            return;
        }
        QVector<double> v;
        v.reserve(days.bars.size());
        for (const auto& b : days.bars) v.push_back(b.c);
        arrow(Frame::D1) = cross(v, kFast, kSlow);
        r.daily = cross(v, 50, 200);
    }

    // The daily bar of the session before the one shown; null when there is none for that very day.
    const BarRec* day_before(const Days& days) const {
        if (!previous()) return nullptr;
        for (auto it = days.bars.crbegin(); it != days.bars.crend(); ++it) {
            const auto d = day_of(*it);
            if (d == previous()->trading_day) return &*it;
            if (d < previous()->trading_day) break;
        }
        return nullptr;
    }

    void volatility(const Days& days) {
        previous_day = day_before(days);
        if (days.before != Why::None) {
            r.atr = Reading<double>::no(days.before);
        } else {
            QVector<BarRec> before = days.bars;
            if (!before.isEmpty() && day_of(before.constLast()) == shown().trading_day) before.removeLast();
            r.atr = before.size() < kAtrDays ? Reading<double>::too_little(kAtrDays, int(before.size()))
                                             : Reading<double>::of(history::atr_of(before, kAtrDays));
        }
        const Why why = today_why();
        if (why != Why::None) r.range = Reading<DayRange>::no(why);
        else if (!r.atr.ok()) r.range = {{}, r.atr.why, r.atr.needs, r.atr.has};
        else if (!previous_day) r.range = Reading<DayRange>::no(Why::Incomplete);
        else if (!(r.atr.value > 0)) r.range = Reading<DayRange>::no(Why::NoTrades);
        else {
            const double close = previous_day->c;
            r.range = Reading<DayRange>::of({std::max(high_of(today()), close) - std::min(low_of(today()), close), r.atr.value});
        }
    }

    bool has_volume() const {
        return std::any_of(five.bars.cbegin(), five.bars.cend(), [](const BarRec& b) { return b.v > 0; });
    }

    static std::optional<Vwap> vwap_of(Bars bars) {
        history::PriceMoments m;
        for (const auto& b : bars) m.add(b);
        if (!(m.v > 0)) return std::nullopt;
        const double sd = std::sqrt(std::max(0.0, m.m2 / m.v));
        return Vwap{m.mean, sd > 1e-9 * std::fabs(m.mean) ? sd : 0, Drift::None};
    }

    void vwap() {
        if (const Why why = today_why(); why != Why::None) {
            r.vwap = Reading<Vwap>::no(why);
            return;
        }
        auto v = vwap_of(today());
        if (!v) {
            r.vwap = Reading<Vwap>::no(has_volume() ? Why::NoTrades : Why::NoVolume);
            return;
        }
        if (shown_open()) v->drift = drift(*v);
        r.vwap = Reading<Vwap>::of(*v);
    }

    // The distance now against 10 minutes ago, in standard deviations. Then: to the minute from the 1-minute bars, or to
    // the last 5-minute bar closed by that time where those aren't there.
    Drift drift(const Vwap& v) const {
        const auto& bars = one_why == Why::None ? one_regular : five_regular;
        const Millis then = now - kDriftSpan;
        Bars before = between(bars, shown().start, then);
        while (!before.empty() && before.back().t_end > then) before = before.first(before.size() - 1);
        const auto was = vwap_of(before);
        if (!was) return Drift::None;
        const double at = before.back().c;
        if ((r.price - v.vwap) * (at - was->vwap) < 0) return Drift::Crossed;
        if (!(v.sd > 0) || !(was->sd > 0)) return Drift::None;
        const double grew = std::fabs(v.sigma(r.price)) - std::fabs(was->sigma(at));
        return grew > kDriftStep ? Drift::Away : grew < -kDriftStep ? Drift::Back : Drift::None;
    }

    // What Move, Pace and Volume have in common: none before the session's first 5 minutes are over, or without a trade in it.
    Why closed_why() const {
        if (five_why != Why::None) return five_why;
        if (r.phase == Phase::BeforeOpen) return Why::BeforeOpen;
        if (closed_to == shown().start) return Why::TooEarly;
        return between(five_regular, shown().start, closed_to).empty() ? Why::NoTrades : Why::None;
    }

    void move() {
        Why why = closed_why();
        const Bars bars = why == Why::None ? between(five_regular, shown().start, closed_to) : Bars{};
        if (why == Why::None && five.hole(std::max<Millis>(shown().start, closed_to - kMoveSpan), closed_to)) why = Why::Incomplete;
        if (why != Why::None) {
            r.move = Reading<Move>::no(why);
            return;
        }
        const Millis from = closed_to - kMoveSpan;
        double base = bars.front().o;
        for (const auto& b : bars)
            if (b.t_end <= from) base = b.c;
        const double change = bars.back().c - base;
        r.move = Reading<Move>::of({change / base * 100, r.atr.ok() && r.atr.value > 0 ? change / r.atr.value : kNaN, from < shown().start});
    }

    void pace() {
        if (const Why why = closed_why(); why != Why::None) {
            r.pace = Reading<Pace>::no(why);
            return;
        }
        QVector<double> ranges;
        for (auto it = five_regular.crbegin(); it != five_regular.crend() && ranges.size() < kPaceUsual; ++it)
            if (it->t_end <= now) ranges.prepend(high_of({&*it, 1}) - low_of({&*it, 1}));
        if (ranges.size() < kPaceUsual) {
            r.pace = Reading<Pace>::too_little(kPaceUsual, int(ranges.size()));
            return;
        }
        const double usual = sma(ranges, kPaceUsual);
        r.pace = Reading<Pace>::of({usual > 0 ? sma(ranges, kPaceBars) / usual : 1});
    }

    static double volume_of(Bars bars) {
        double v = 0;
        for (const auto& b : bars)
            if (b.has_volume()) v += b.v;
        return v;
    }

    void volume() {
        Why why = closed_why();
        if (five_why == Why::None && !five.bars.isEmpty() && !has_volume()) why = Why::NoVolume;
        if (why == Why::None && five.hole(shown().start, session_to)) why = Why::Incomplete;
        if (why != Why::None) {
            r.volume = Reading<Volume>::no(why);
            return;
        }
        const Millis elapsed = closed_to - shown().start;
        int counted = 0;
        double sum = 0;
        for (qsizetype i = sessions.size() - 2; i >= 0 && counted < kVolumeSessions; --i) {
            const auto& s = sessions[i];
            if (s.start < five.first) break;                                           // not loaded, or only its end
            if (s.end - s.start < elapsed || five.hole(s.start, s.start + elapsed)) continue;
            const Bars bars = between(five_regular, s.start, s.end);
            if (bars.empty()) continue;  // no data for the day
            sum += volume_of(between(five_regular, s.start, s.start + elapsed));
            ++counted;
        }
        if (counted < kVolumeSessions) r.volume = Reading<Volume>::too_little(kVolumeSessions, counted);
        else if (!(sum > 0)) r.volume = Reading<Volume>::no(Why::NoTrades);
        else r.volume = Reading<Volume>::of({volume_of(between(five_regular, shown().start, closed_to)), sum / counted});
    }

    void levels(const Days& days) {
        auto set = [&](LevelKind k, Reading<double> v) { r.levels[size_t(k)] = v; };
        auto both = [&](LevelKind high, LevelKind low, Bars bars, Why why) {
            if (why == Why::None && bars.empty()) why = Why::NoTrades;
            set(high, why == Why::None ? Reading<double>::of(high_of(bars)) : Reading<double>::no(why));
            set(low, why == Why::None ? Reading<double>::of(low_of(bars)) : Reading<double>::no(why));
        };
        const Why why = today_why();
        both(LevelKind::DayHigh, LevelKind::DayLow, today(), why);
        set(LevelKind::DayOpen, why == Why::None ? Reading<double>::of(today().front().o) : Reading<double>::no(why));
        set(LevelKind::Vwap, r.vwap.ok() ? Reading<double>::of(r.vwap.value.vwap) : Reading<double>::no(r.vwap.why));

        // The session's bars before the open, those so far when it hasn't opened. Quiet stretches are usual there, so
        // placeholders don't count against it.
        const auto early = in.extended.valid() ? in.extended.instance_at(shown().start) : std::nullopt;
        const Millis pre = early ? early->start : shown().start;
        const Millis pre_to = std::min<Millis>(now, shown().start);
        both(LevelKind::PreMarketHigh, LevelKind::PreMarketLow, between(five.bars, pre, pre_to),
             five_why);

        const Millis range_to = shown().start + kOpeningRange;
        both(LevelKind::OpeningRangeHigh, LevelKind::OpeningRangeLow, between(five_regular, shown().start, range_to),
             five_why != Why::None                ? five_why
             : r.phase == Phase::BeforeOpen       ? Why::BeforeOpen
             : now < range_to                     ? Why::TooEarly
             : five.hole(shown().start, range_to) ? Why::Incomplete
                                                  : Why::None);

        const Why day_why = days.before != Why::None ? days.before : previous_day ? Why::None : Why::Incomplete;
        const Bars day = previous_day ? Bars(previous_day, 1) : Bars{};
        both(LevelKind::PreviousHigh, LevelKind::PreviousLow, day, day_why);
        set(LevelKind::PreviousClose, previous_day ? Reading<double>::of(previous_day->c) : Reading<double>::no(day_why));

        whip_zone();
        year(days);
    }

    // Where the averages, the close and the last hour of the day before lie together.
    void whip_zone() {
        auto& top = r.levels[size_t(LevelKind::WhipTop)];
        auto& bottom = r.levels[size_t(LevelKind::WhipBottom)];
        top = bottom = Reading<double>::no(one_why != Why::None ? one_why : Why::NoTrades);
        if (one_why != Why::None || !previous()) return;
        const auto two = history::aggregate_intraday(one_regular, 2, in.regular, false, nullptr);
        const Bars bars = between(two, 0, previous()->end);
        if (bars.size() < size_t(kWhipSlow)) {
            top = bottom = Reading<double>::too_little(kWhipSlow, int(bars.size()));
            return;
        }
        const Bars used = bars.last(kWhipSlow);
        const Bars hour = between(two, previous()->end - 60 * kMinute, previous()->end);
        // Missing bars of the sessions they come from, not of the nights between.
        if (std::any_of(sessions.cbegin(), sessions.cend() - 1, [&](const SessionInstance& s) { return one.hole(std::max<Millis>(s.start, used.front().t), s.end); })) {
            top = bottom = Reading<double>::no(Why::Incomplete);
            return;
        }
        if (hour.empty()) return;
        QVector<double> v;
        for (const auto& b : used) v.push_back(b.c);
        const double close = v.constLast(), fast = sma(v, kWhipFast), slow = sma(v, kWhipSlow);
        top = Reading<double>::of(std::max({close, fast, slow, high_of(hour)}));
        bottom = Reading<double>::of(std::min({close, fast, slow, low_of(hour)}));
    }

    // 52 weeks: the days before the session, and the session so far.
    void year(const Days& days) {
        auto& high = r.levels[size_t(LevelKind::YearHigh)];
        auto& low = r.levels[size_t(LevelKind::YearLow)];
        if (days.all != Why::None) {
            high = low = Reading<double>::no(days.all);
            return;
        }
        const auto from = shown().trading_day - 52 * 7;
        const auto first = days.bars.isEmpty() ? shown().trading_day : day_of(days.bars.constFirst());
        high = low = Reading<double>::of(kNaN);
        auto add = [&](Bars bars) {
            high.value = std::fmax(high.value, high_of(bars));
            low.value = std::fmin(low.value, low_of(bars));
        };
        for (const auto& b : days.bars)
            if (day_of(b) >= from) add({&b, 1});
        if (first > from + 7) {  // a week's grace for holidays
            high = low = Reading<double>::too_little(52, int((shown().trading_day - first) / 7));
            return;
        }
        if (five_why == Why::None) {
            add(today());
        } else if (r.phase == Phase::Open) {  // the daily series' own bar of today, as far as it goes
            for (int i = in.d1->count() - 1; i >= 0 && day_of(in.d1->at(i)) == shown().trading_day; --i) add({&in.d1->at(i), 1});
        }
        if (!std::isfinite(high.value)) high = low = Reading<double>::no(Why::NoTrades);
    }
};
}  // namespace

double sma(const QVector<double>& v, int length) {
    if (length < 1 || v.size() < length) return kNaN;
    double sum = 0;
    for (qsizetype i = v.size() - length; i < v.size(); ++i) sum += v[i];
    return sum / length;
}

double ema(const QVector<double>& v, int length) {
    if (length < 1 || v.size() < length) return kNaN;
    const double alpha = 2.0 / (length + 1.0);
    double x = sma(v.first(length), length);
    for (qsizetype i = length; i < v.size(); ++i) x = alpha * v[i] + (1.0 - alpha) * x;
    return x;
}

Readings calculate(const Inputs& in) { return Calculation(in).run(); }

QVector<LevelRow> level_rows(const Levels& levels, double price, int decimals, int nearest) {
    QVector<LevelRow> all;
    for (int k = 0; k < kLevels; ++k)
        if (levels[size_t(k)].ok()) all.push_back({{LevelKind(k)}, levels[size_t(k)].value});
    std::stable_sort(all.begin(), all.end(), [](const LevelRow& a, const LevelRow& b) { return a.price > b.price; });
    QVector<LevelRow> above, below;
    QString shown;
    for (const auto& l : std::as_const(all)) {
        const QString text = fmt::price(l.price, decimals);
        auto& side = l.price > price ? above : below;
        if (!side.isEmpty() && text == shown) side.back().kinds += l.kinds;
        else side.push_back(l);
        shown = text;
    }
    if (nearest > 0) {
        if (above.size() > nearest) above = above.last(nearest);
        if (below.size() > nearest) below = below.first(nearest);
    }
    if (std::isfinite(price)) above.push_back({{}, price});
    return above + below;
}

}  // namespace swa::analysis
