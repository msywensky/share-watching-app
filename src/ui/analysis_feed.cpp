// SPDX-License-Identifier: Apache-2.0
#include "ui/analysis_feed.hpp"

#include <QDateTime>
#include <QtConcurrent>

#include <algorithm>

#include "history/history.hpp"
#include "market/market.hpp"
#include "market/net.hpp"
#include "ui/app_context.hpp"

namespace swa::ui {

namespace {
constexpr int kCheckMs = 50;
constexpr int kBelowLoads = -1;  // thread pool priority: loads and parsing run at 0
constexpr Millis kTailMs = 5 * 60000;  // HistoryService leaves a shorter gap before now to the live feed
}  // namespace

AnalysisFeed::AnalysisFeed(AppContext& ctx, QObject* parent)
    : QObject(parent), clock([] { return Millis(QDateTime::currentMSecsSinceEpoch()); }), ctx_(ctx) {
    check_.setSingleShot(true);
    check_.setInterval(kCheckMs);
    connect(&check_, &QTimer::timeout, this, &AnalysisFeed::check_loaded);
    minute_.setSingleShot(true);
    minute_.setTimerType(Qt::PreciseTimer);
    connect(&minute_, &QTimer::timeout, this, &AnalysisFeed::minute_ended);
    connect(&run_, &QFutureWatcherBase::finished, this, &AnalysisFeed::on_finished);
    if (ctx_.history) {
        connect(ctx_.history, &history::HistoryService::series_updated, this, &AnalysisFeed::look_again);
        connect(ctx_.history, &history::HistoryService::fetch_failed, this, &AnalysisFeed::look_again);
        connect(ctx_.history, &history::HistoryService::instrument_reloaded, this, &AnalysisFeed::on_reloaded);
    }
}

AnalysisFeed::~AnalysisFeed() { stop(); }

QString AnalysisFeed::error() const {
    for (const auto* s : {&five_, &one_, &day_})
        if (!s->error.isEmpty()) return s->error;
    return {};
}

bool AnalysisFeed::waiting() const {
    if (!active_) return true;
    for (const auto* s : {&five_, &one_, &day_})
        if (s->open && !s->settled) return true;
    return five_.error.isEmpty() && !one_.open;  // about to open
}

void AnalysisFeed::start(const Instrument& in) {
    if (active_ && in.id == in_.id) return;
    if (in.id != in_.id) clear();
    if (!in.valid() || !ctx_.history || !ctx_.calendar) return;
    in_ = in;
    active_ = true;
    open(five_, Interval::M5, SessionMode::Extended);
    open(day_, Interval::D1, SessionMode::Regular);
    schedule_minute();
}

void AnalysisFeed::stop() {
    ++request_;
    again_ = false;
    active_ = false;
    check_.stop();
    minute_.stop();
    close(five_);
    close(one_);
    close(day_);
    for (auto* s : {&five_, &one_, &day_}) s->error.clear();
}

void AnalysisFeed::clear() {
    stop();
    in_ = {};
    days_.reset();
    price_ = kNaN;
    readings_.reset();
}

void AnalysisFeed::open(Series& s, Interval iv, SessionMode session) {
    s = {};
    s.key = SeriesKey{in_.id, iv, session};
    s.open = true;
    ctx_.history->open(s.key, market::PanelRefresh);  // behind the charts' requests (E13)
    check_.start();  // a series a chart holds open already sends no signal
}

void AnalysisFeed::close(Series& s) {
    if (s.open && ctx_.history) ctx_.history->close(s.key);
    s.open = s.settled = s.usable = false;  // how its last load ended stays
}

// Loaded, loaded again or failed: which, and whether it is over, the service knows.
void AnalysisFeed::look_again(const SeriesKey& k) {
    for (auto* s : {&five_, &one_, &day_}) {
        if (!s->open || !(s->key == k)) continue;
        s->settled = false;
        if (!check_.isActive()) check_.start();
    }
}

void AnalysisFeed::on_reloaded(InstrumentId id) {
    if (!in_.valid() || id != in_.id) return;
    // Everything here has the prices from before the split, the daily bars kept as well. Hidden too: they would be shown again.
    ++request_;
    days_.reset();
    readings_.reset();
    if (active_) {
        for (auto* s : {&five_, &one_}) s->settled = s->usable = false;
        if (day_.open) day_.settled = false;
        else open(day_, Interval::D1, SessionMode::Regular);
        check_.start();
    }
    Q_EMIT changed();
}

void AnalysisFeed::check_loaded() {
    bool wait = false, news = false;
    for (auto* s : {&five_, &one_, &day_}) {
        if (!s->open || s->settled) continue;
        // A series opened again answers at first with its old bars, which have nothing pending: only the end of its load
        // tells. While requests are under way, the next snapshot says when to look again.
        const auto snap = ctx_.history->snapshot(s->key);
        if (snap && !snap->pending.isEmpty()) continue;
        if (!snap || ctx_.history->loading(s->key)) {
            wait = true;
            continue;
        }
        news = true;
        settle(*s);
    }
    if (wait) check_.start();
    if (news) calculate();
}

void AnalysisFeed::settle(Series& s) {
    s.settled = s.usable = true;
    s.error = ctx_.history->load_error(s.key);
    if (!s.error.isEmpty()) tried_at_ = clock();
    const auto snap = ctx_.history->snapshot(s.key);
    if (&s == &day_) {
        // Closed again, a failed one too: left open, every trade would add up the day's minutes for a bar the readings don't use.
        if (s.error.isEmpty() || !snap->empty()) days_ = snap;
        days_of_ = ctx_.calendar->trading_date(in_.exchange, clock());
        close(s);
        return;
    }
    if (&s != &five_) return;
    const Millis now = clock(), end = snap->source_end;
    const auto* provider = ctx_.history->provider();
    const bool whole = s.error.isEmpty() && provider && provider->available();
    // A failed load, or one without a provider, has what was stored: up to its last bar. A good one has everything up to
    // now, but for a short tail that is left to a live feed.
    bars_to_ = end > 0 && (!whole || (!streaming_ && now - end < kTailMs)) ? std::min(end, now) : now;
    // The 1-minute bars come from the same stored minutes: asked for together, both would fetch them.
    if (s.error.isEmpty() && !one_.open) open(one_, Interval::M1, SessionMode::Extended);
    // The provider is back: the daily bars it couldn't give, too.
    if (s.error.isEmpty() && !day_.open && !day_.error.isEmpty()) open(day_, Interval::D1, SessionMode::Regular);
}

// Failed requests again. The charts do so only when the provider connects or the chart is opened again.
void AnalysisFeed::retry() {
    if (!failed() || waiting() || clock() - tried_at_ < kRetryMs) return;
    tried_at_ = clock();
    bool ask = !five_.error.isEmpty() || !one_.error.isEmpty();
    if (!day_.error.isEmpty() && !day_.open) {
        open(day_, Interval::D1, SessionMode::Regular);
        ask = ask || !ctx_.history->loading(day_.key);  // a chart has it open: that loads nothing
    }
    if (!ask) return;
    for (auto* s : {&five_, &one_}) s->settled = s->settled && !s->open;
    ctx_.history->reconcile(in_.id, clock() - 60000, clock());  // and with the last minute, all that is missing
    check_.start();
}

void AnalysisFeed::minute_ended() {
    if (!active_) return;
    schedule_minute();
    retry();
    if (!streaming_ || !five_.settled || !five_.error.isEmpty() || ctx_.history->loading(five_.key)) return;  // no new bars
    bars_to_ = clock();
    if (!day_.open && days_ && days_of_ != ctx_.calendar->trading_date(in_.exchange, clock()))
        open(day_, Interval::D1, SessionMode::Regular);  // a new day; the bars kept serve until then
    calculate();
}

void AnalysisFeed::schedule_minute() {
    minute_.start(int(std::max<Millis>(1000, 60000 - (clock() - kMinuteLagMs) % 60000)));
}

void AnalysisFeed::calculate() {
    if (!active_) return;
    if (run_.isRunning()) {
        again_ = true;
        return;
    }
    analysis::Inputs in;
    if (five_.usable) in.m5 = ctx_.history->snapshot(five_.key);
    if (one_.usable) in.m1 = ctx_.history->snapshot(one_.key);
    in.d1 = days_;
    // A failed request with nothing stored: no bars isn't the same as no trades.
    if (in.m5 && in.m5->empty() && !five_.error.isEmpty()) in.m5.reset();
    if (in.m1 && in.m1->empty() && !one_.error.isEmpty()) in.m1.reset();
    in.regular = ctx_.calendar->calendar(in_.exchange, SessionMode::Regular);
    in.extended = ctx_.calendar->calendar(in_.exchange, SessionMode::Extended);
    in.now = in.m5 ? bars_to_ : clock();
    in.price = price_;
    again_ = false;
    run_request_ = request_;
    ++calculations_;
    run_.setFuture(QtConcurrent::task([in] { return analysis::calculate(in); }).withPriority(kBelowLoads).spawn());
}

void AnalysisFeed::on_finished() {
    if (run_request_ == request_ && active_) {
        readings_ = run_.result();
        Q_EMIT changed();
    }
    if (again_) calculate();
}

}  // namespace swa::ui
