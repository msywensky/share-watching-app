// SPDX-License-Identifier: Apache-2.0
#include "history/history.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <QTimeZone>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <iterator>
#include <cmath>

#include "store/stores.hpp"

namespace swa::history {

using market::FetchError;
using market::fetch_error_name;
using market::fetch_error_text;

namespace {
constexpr qint64 kDay = 86400000LL;
// Bars ending less than this long ago are provisional (the provider may still correct them).
constexpr qint64 kFinaliseMs = 30LL * 60000;

BarRec merge(BarRec a, const BarRec& b) {
    a.h = std::max(a.h, b.h);
    a.l = std::min(a.l, b.l);
    a.c = b.c;
    if (std::isfinite(b.v)) a.v = (std::isfinite(a.v) ? a.v : 0) + b.v;
    a.status |= b.status;
    return a;
}

// The volume-weighted mean and variance of the prices of some bars (each counts with its own, or as its HLC3).
struct PriceMoments {
    double v{0}, mean{0}, m2{0};
    void add(double volume, double price, double variance) {
        if (!std::isfinite(volume) || !(volume > 0) || !std::isfinite(price)) return;
        const double total = v + volume, d = price - mean;
        m2 += volume * variance + d * d * v * volume / total;
        mean += d * volume / total;
        v = total;
    }
    void add(const BarRec& b) {
        if (std::isfinite(b.vw)) add(b.v, b.vw, b.vvar);
        else add(b.v, typical_price(b), 0);
    }
};

// What an intraday bar carries for VWAP (BarRec::vw, reg_v, ...), collected from its source bars.
struct BucketPrices {
    PriceMoments all, reg;
    std::optional<Range> part;  // the regular session's part of the bucket, when that is only some of it

    BucketPrices() = default;
    BucketPrices(Millis start, Millis end, const trading::time::SessionCalendar* regular) {
        if (!regular || !regular->valid()) return;
        auto inst = regular->instance_at(start);
        if (!inst) inst = regular->next_start_at_or_after(start);
        if (!inst) return;
        const Range r{std::max<Millis>(start, inst->start), std::min<Millis>(end, inst->end)};
        if (r.from < r.to && (r.from > start || r.to < end)) part = r;
    }
    void add(const BarRec& b) {
        all.add(b);
        if (part && b.t >= part->from && b.t < part->to) reg.add(b);
    }
    // The start of the bucket as history built it, before live minutes are added.
    void add_base(const BarRec& b) {
        all.add(b);
        if (!part) return;
        if (std::isfinite(b.reg_v)) reg.add(b.reg_v, b.reg_vw, b.reg_vvar);
        else part.reset();  // built from bars too coarse to split
    }
    void store(BarRec& b) const {
        const bool any = all.v > 0;
        b.vw = any ? all.mean : kNaN;
        b.vvar = any ? all.m2 / all.v : 0;
        const bool some = part && reg.v > 0;
        b.reg_v = part ? reg.v : kNaN;
        b.reg_vw = some ? reg.mean : kNaN;
        b.reg_vvar = some ? reg.m2 / reg.v : 0;
    }
};

std::int64_t civil_day(const QDate& d) { return trading::time::days_from_civil(d.year(), unsigned(d.month()), unsigned(d.day())); }

QDate date_of_day(std::int64_t day) {
    int y;
    unsigned m, d;
    trading::time::civil_from_days(day, y, m, d);
    return QDate(y, int(m), int(d));
}

// The same sessions on every working day: no holidays or early closes.
trading::time::SessionCalendar without_holidays(const trading::time::SessionCalendar& c) {
    if (!c.valid()) return c;
    auto spec = c.spec();
    spec.closed_days.clear();
    spec.early_closes.clear();
    return c.with_spec(std::move(spec));
}
}  // namespace

// ================================================================ pure helpers
QVector<Range> subtract(Range want, QVector<Range> covered) {
    QVector<Range> out;
    if (want.to <= want.from) return out;
    std::sort(covered.begin(), covered.end(), [](const Range& a, const Range& b) { return a.from < b.from; });
    Millis cur = want.from;
    for (const auto& c : covered) {
        if (c.to <= cur) continue;
        if (c.from >= want.to) break;
        if (c.from > cur) out.push_back({cur, std::min(c.from, want.to)});
        cur = std::max(cur, c.to);
        if (cur >= want.to) break;
    }
    if (cur < want.to) out.push_back({cur, want.to});
    return out;
}

QVector<Range> split_range(Range r, qint64 max_len) {
    QVector<Range> out;
    for (Millis a = r.from; a < r.to; a += max_len) out.push_back({a, std::min(r.to, a + max_len)});
    return out;
}

QVector<BarRec> filter_session(const QVector<BarRec>& src, const trading::time::SessionCalendar& cal) {
    QVector<BarRec> out;
    out.reserve(src.size());
    std::optional<trading::time::SessionInstance> inst;
    for (const auto& b : src) {
        if (!inst || b.t < inst->start || b.t >= inst->end) inst = cal.instance_at(b.t);
        if (inst) out.push_back(b);
    }
    return out;
}

QVector<BarRec> aggregate_intraday(const QVector<BarRec>& src, int minutes, const trading::time::SessionCalendar& cal,
                                   bool clock_aligned, const trading::time::TimeZone* zone,
                                   const trading::time::SessionCalendar* regular) {
    QVector<BarRec> out;
    BucketPrices prices;
    const qint64 len = qint64(minutes) * 60000;
    std::optional<trading::time::SessionInstance> inst;
    for (const auto& b : src) {
        Millis start, end;
        if (clock_aligned) {
            const std::int64_t local = zone ? zone->utc_to_local(b.t) : b.t;
            const std::int64_t off = local - b.t;
            start = trading::time::floor_div(local, len) * len - off;
            end = start + len;
        } else {
            if (!inst || b.t < inst->start || b.t >= inst->end) inst = cal.instance_at(b.t);
            if (!inst) continue;
            start = inst->start + ((b.t - inst->start) / len) * len;
            end = std::min<Millis>(start + len, inst->end);
        }
        if (!out.isEmpty() && out.back().t == start) {
            out.back() = merge(out.back(), b);
        } else {
            BarRec n = b;
            n.t = start;
            n.t_end = end;
            out.push_back(n);
            prices = BucketPrices(start, end, regular);
        }
        prices.add(b);
        prices.store(out.back());
    }
    return out;
}

double typical_price(const BarRec& b) {
    // As the indicators see the bar (HistoryService::to_ntf): the high and low include the open and close.
    return (std::max({b.h, b.o, b.c}) + std::min({b.l, b.o, b.c}) + b.c) / 3.0;
}

QVector<BarRec> aggregate_calendar(const QVector<BarRec>& daily, bool weekly, const trading::time::TimeZone* zone) {
    QVector<BarRec> out;
    std::int64_t cur_key = std::numeric_limits<std::int64_t>::min();
    for (const auto& b : daily) {
        const std::int64_t day = trading::time::floor_div(zone ? zone->utc_to_local(b.t) : b.t, kDay);
        std::int64_t key;
        if (weekly) {
            key = day - trading::time::weekday_from_days(day);  // Monday
        } else {
            int y;
            unsigned m, d;
            trading::time::civil_from_days(day, y, m, d);
            key = y * 12 + static_cast<int>(m);
        }
        if (!out.isEmpty() && key == cur_key) {
            out.back() = merge(out.back(), b);
            out.back().t_end = b.t_end;
        } else {
            cur_key = key;
            out.push_back(b);
        }
    }
    return out;
}

namespace {
QString resolution_words(SourceInterval s) {
    switch (s) {
        case SourceInterval::M1: return "1-minute";
        case SourceInterval::M5: return "5-minute";
        case SourceInterval::H1: return "hourly";
        default: return "daily";
    }
}
SourceInterval coarser(SourceInterval s) {
    switch (s) {
        case SourceInterval::M1: return SourceInterval::M5;
        case SourceInterval::M5: return SourceInterval::H1;
        default: return SourceInterval::D1;
    }
}
}  // namespace

SourceInterval choose_source(Interval iv, qint64 range_days, bool& clock_aligned, QString& notice, int unavailable) {
    clock_aligned = false;
    if (!interval_intraday(iv)) return SourceInterval::D1;
    SourceInterval s = SourceInterval::M1;
    switch (iv) {
        case Interval::M1:
        case Interval::M2:
        case Interval::M3:
        case Interval::M5:
        case Interval::M10:
        case Interval::M15:
        case Interval::M30:
        case Interval::M45:
            s = SourceInterval::M1;
            break;
        default:
            s = range_days <= 400 ? SourceInterval::M1 : SourceInterval::H1;
    }
    // Fall back to the next coarser resolution the provider has for this symbol, up to daily.
    while (s != SourceInterval::D1 && (unavailable & source_bit(s))) s = coarser(s);
    if (s == SourceInterval::H1) clock_aligned = true;
    if (s == SourceInterval::D1 || source_minutes(s) > interval_minutes(iv))
        notice = "The data provider has no prices at this resolution for this symbol; showing " + resolution_words(s) + " bars";
    return s;
}

// ---------------------------------------------------------------- trading-hours classification (design §6.4)
QVector<BarRec> classify_session(const QVector<BarRec>& src, const trading::time::SessionCalendar& chosen,
                                 const trading::time::SessionCalendar& regular, const trading::time::SessionCalendar& full,
                                 int* outside) {
    QVector<BarRec> out;
    out.reserve(src.size());
    // Bars on a listed holiday, or after a listed early close, at normal hours are kept: real data
    // outweighs the calendar.
    const auto chosen_any_day = without_holidays(chosen);
    const auto regular_any_day = without_holidays(regular);
    for (BarRec b : src) {
        if (chosen_any_day.instance_at(b.t)) {
            if (regular_any_day.valid() && !regular_any_day.instance_at(b.t)) b.status |= kBarExtended;
            out.push_back(b);
            continue;
        }
        // Not in the chosen session: pre-market in a regular-hours chart is left out quietly; data
        // outside every trading session (a print on a Saturday) is counted for the notice.
        if (outside && (!full.valid() || !full.instance_at(b.t))) ++*outside;
    }
    return out;
}

QVector<Range> expected_slots(const trading::time::SessionCalendar& grid, const trading::time::SessionCalendar& open, qint64 len,
                              bool clock_aligned, Millis from, Millis to) {
    QVector<Range> out;
    if (!grid.valid() || !open.valid() || to <= from || len <= 0) return out;
    const auto* zone = grid.zone();
    auto inst = grid.instance_at(from);
    if (!inst) inst = grid.next_start_at_or_after(from);
    Millis last_end = std::numeric_limits<Millis>::min();
    for (int guard = 0; inst && inst->start < to && guard < 200000; ++guard) {
        Millis s0 = inst->start;
        if (clock_aligned) {
            const std::int64_t local = zone ? zone->utc_to_local(inst->start) : inst->start;
            s0 = trading::time::floor_div(local, len) * len - (local - inst->start);
        }
        for (Millis s = s0; s < inst->end && s < to; s += len) {
            const Millis e = clock_aligned ? s + len : std::min<Millis>(s + len, inst->end);
            if (e <= from || s < last_end) continue;
            if (trading_time_between(open, s, e) <= 0) continue;
            out.push_back({s, e});
            last_end = e;
        }
        inst = grid.next_start_at_or_after(inst->end);
    }
    return out;
}

Millis trading_time_between(const trading::time::SessionCalendar& cal, Millis from, Millis to) {
    if (!cal.valid() || to <= from) return 0;
    Millis total = 0, t = from;
    for (int guard = 0; t < to && guard < 2000; ++guard) {  // at most ~2000 session segments
        if (const auto inst = cal.instance_at(t)) {
            total += std::min<Millis>(inst->end, to) - t;
            t = inst->end;
        } else if (const auto next = cal.next_start_at_or_after(t); next && next->start < to) {
            t = next->start;
        } else {
            break;
        }
    }
    return total;
}

qint64 default_lookback_days(Interval iv) {
    switch (iv) {
        case Interval::M1:
        case Interval::M2:
        case Interval::M3: return 30;
        case Interval::M5:
        case Interval::M10:
        case Interval::M15: return 60;
        case Interval::M30:
        case Interval::M45: return 120;
        case Interval::H1:
        case Interval::H2:
        case Interval::H3:
        case Interval::H4: return 365;
        case Interval::D1: return 3650;
        default: return 9125;
    }
}

// ================================================================ HistoryService
HistoryService::HistoryService(store::MarketStore& store, market::MarketCalendar& cal, market::InstrumentMaster& master,
                               hub::DataHub& hub, QObject* parent)
    : QObject(parent), store_(store), cal_(cal), master_(master), hub_(hub) {
    qRegisterMetaType<swa::SeriesKey>("swa::SeriesKey");
    refresh_.setInterval(60000);
    connect(&refresh_, &QTimer::timeout, this, &HistoryService::refresh_tick);
    refresh_.start();
    generation_sub_ = hub_.subscribe(hub::LiveGenerationTopic{}, this, [this](const quint64& g) { live_generation_ = g; });
}

template <class F>
void HistoryService::run_async(F f) {
    ++active_;
    (void)QtConcurrent::run([this, f = std::move(f)]() mutable {
        f();
        --active_;
    });
}

HistoryService::~HistoryService() {
    // Loads and rebuilds on worker threads use this service (and the provider it was given).
    for (int i = 0; active_.load() > 0 && i < 3000; ++i) QThread::msleep(5);
}

void HistoryService::set_provider(market::IHistoryProvider* p) {
    provider_ = p;
    provider_connected_ = false;
    provider_sub_ = {};
    if (p)
        provider_sub_ = hub_.subscribe(hub::BrokerStatusTopic{p->id()}, this, [this](const hub::BrokerStatus& st) { on_provider_status(st); },
                                       hub::Throttle::ordered());
}

void HistoryService::on_provider_status(const hub::BrokerStatus& st) {
    // A chart opened before the provider connected (IB at start: TWS or IB Gateway still starting) failed
    // with "not connected". Load those series again once it connects, instead of leaving them empty until
    // the chart is reopened.
    const bool connected = st.state == "connected";
    const bool came_up = connected && !provider_connected_;
    provider_connected_ = connected;
    if (!came_up) return;
    QVector<SeriesKey> keys;
    {
        std::lock_guard lock(m_);
        for (auto& e : entries_)
            if (e.waiting_for_provider) {
                e.waiting_for_provider = false;
                if (e.refs > 0) keys.push_back(e.key);
            }
    }
    if (!keys.isEmpty()) qInfo().noquote() << "History provider" << st.broker << "connected: loading" << keys.size() << "series again";
    for (const auto& k : keys) schedule_load(k, 1);  // interactive: a chart is waiting
}

store::SeriesSpec HistoryService::series_spec(const Instrument& in, SourceInterval src) const {
    store::SeriesSpec sp;
    sp.instrument = in.id;
    sp.interval = src;
    if (provider_) {
        sp.feed = provider_->feed(in);
        sp.price_basis = provider_->price_basis(in);
        sp.session_scope = provider_->session_scope(in);
    } else {
        sp.feed = in.synthetic ? "demo" : "none";
        sp.price_basis = in.is_option() ? "midpoint" : "trades";
        sp.session_scope = in.is_option() ? "regular" : "extended";
    }
    return sp;
}

qint64 HistoryService::series_id(const Instrument& in, SourceInterval src, bool create) {
    return store_.series(series_spec(in, src), create);
}

qint64 HistoryService::live_series(InstrumentId id) {
    Instrument in;
    {
        std::lock_guard lock(m_);
        auto it = instruments_.find(id);
        if (it != instruments_.end()) in = *it;
    }
    if (!in.id) {
        auto x = master_.by_id(id);
        if (!x) return 0;
        in = *x;
    }
    return series_id(in, SourceInterval::M1);
}

trading::data::Bar HistoryService::to_ntf(const BarRec& b, bool confirmed) {
    if (is_placeholder(b)) {
        // A slot of trading time without data goes to indicators as a missing bar (design §6.4).
        auto m = trading::data::Bar::missing_slot(b.t, b.t_end > b.t ? b.t_end : b.t + 60000);
        m.confirmed = confirmed;
        return m;
    }
    trading::data::Bar n;
    n.time_open = b.t;
    n.time_close = b.t_end > b.t ? b.t_end : b.t + 60000;
    n.open = b.o;
    n.high = std::max({b.h, b.o, b.c});
    n.low = std::min({b.l, b.o, b.c});
    n.close = b.c;
    const auto value = [](double x) { return trading::Value<double>::of(x); };
    if (std::isfinite(b.v)) n.volume = value(b.v);
    if (std::isfinite(b.vw)) {
        n.vwap = value(b.vw);
        n.vwap_variance = value(b.vvar);
    }
    if (std::isfinite(b.reg_v)) {
        n.regular_volume = value(b.reg_v);
        if (std::isfinite(b.reg_vw)) {
            n.regular_vwap = value(b.reg_vw);
            n.regular_variance = value(b.reg_vvar);
        }
    }
    n.confirmed = confirmed;
    return n;
}

BarSeriesPtr HistoryService::snapshot(const SeriesKey& key) const {
    std::lock_guard lock(m_);
    auto it = entries_.find(key.str());
    return it == entries_.end() ? nullptr : it->snap;
}

QSet<InstrumentId> HistoryService::open_instruments() const {
    std::lock_guard lock(m_);
    QSet<InstrumentId> s;
    for (const auto& e : entries_)
        if (e.refs > 0) s.insert(e.key.instrument);
    return s;
}

BarSeriesPtr HistoryService::open(const SeriesKey& key, int priority) {
    bool start = false, refresh = false, raise = false;
    BarSeriesPtr snap;
    {
        std::lock_guard lock(m_);
        auto& e = entries_[key.str()];
        if (e.refs == 0 && !e.snap) {
            e.key = key;
            e.from = now_ms() - default_lookback_days(key.interval) * kDay;
            start = true;
        } else if (e.refs == 0) {
            // A cached snapshot stopped at the moment its last window closed; the minutes since are
            // in the store. It is shown at once and rebuilt (from the store, plus the usual top-up).
            refresh = true;
        }
        e.open_priority = e.refs == 0 ? priority : std::min(e.open_priority, priority);
        ++e.refs;
        snap = e.snap;
        if (!start && !refresh && e.loading && priority < e.load_priority) {
            e.load_priority = priority;
            raise = true;
        }
    }
    if (auto in = master_.by_id(key.instrument)) {
        std::lock_guard lock(m_);
        instruments_[key.instrument] = *in;
    }
    ensure_live_sub(key.instrument);
    if (start || refresh) schedule_load(key, priority);
    if (raise) raise_load(key.instrument, priority);
    if (start) {
        QPointer<HistoryService> self(this);
        const InstrumentId id = key.instrument;
        QTimer::singleShot(2000, this, [self, id] {  // after the chart's own load
            if (self) self->check_splits(id);
        });
    }
    return snap;
}

void HistoryService::check_splits(InstrumentId id, std::function<void(bool)> done) {
    auto finish = [done](bool v) {
        if (done) done(v);
    };
    auto inopt = master_.by_id(id);
    if (!inopt || inopt->synthetic || inopt->is_option() || !provider_ || !provider_->available()) return finish(false);
    const Instrument in = *inopt;
    const QDate today = QDateTime::currentDateTimeUtc().date();
    {
        std::lock_guard lock(m_);
        if (split_checked_.value(id) == today) return finish(false);  // at most once per instrument per day
        split_checked_[id] = today;
    }
    const qint64 sid = series_id(in, SourceInterval::D1, false);
    if (!sid) return finish(false);
    QVector<BarRec> finals;
    // read_bars(newest_first) picks the newest rows but returns them in ascending order.
    const auto recent = store_.read_bars(sid, 0, now_ms(), 10, true);
    for (auto it = recent.rbegin(); it != recent.rend() && finals.size() < 2; ++it)
        if (it->status == 0) finals.push_back(*it);  // newest first
    if (finals.isEmpty()) return finish(false);
    ++split_probes_;
    const BarRec newest = finals.front();
    const std::optional<BarRec> second = finals.size() > 1 ? std::optional<BarRec>(finals[1]) : std::nullopt;
    const Millis from = second ? second->t : newest.t;
    const Millis to = newest.t + kDay;
    QPointer<HistoryService> self(this);
    provider_->fetch(in, SourceInterval::D1, from, to, 5, [self, in, id, sid, newest, second, finish](market::FetchResult r) {
        if (!self) return;
        auto close_at = [&](Millis t) -> double {
            for (const auto& b : r.bars)
                if (std::llabs(b.t - t) < 12 * 3600000LL) return b.c;
            return kNaN;
        };
        const double fresh = close_at(newest.t);
        if (!r.ok() || !std::isfinite(fresh) || fresh <= 0) return finish(false);
        const double ratio = newest.c / fresh;
        if (std::fabs(ratio - 1.0) <= 0.01) return finish(false);
        auto invalidate = [self, in, id](const QString& why, double ratio) {
            if (!self) return;
            qWarning().noquote() << "Split detected for" << in.symbol() << QString("(price factor %1, %2)").arg(ratio, 0, 'f', 4).arg(why)
                                 << "- clearing its stored bars and loading them again";
            self->store_.purge_instrument(id);
            QMetaObject::invokeMethod(self.data(), [self, id] {
                if (self) self->reload_instrument(id);
            }, Qt::QueuedConnection);
        };
        // Evidence 1: two stored bars show the same ratio.
        if (second) {
            const double fresh2 = close_at(second->t);
            if (std::isfinite(fresh2) && fresh2 > 0 && std::fabs(second->c / fresh2 - ratio) / ratio <= 0.01) {
                invalidate("two stored bars agree", ratio);
                return finish(true);
            }
        }
        // Evidence 2: the provider's corporate actions.
        const QDate since = QDateTime::fromMSecsSinceEpoch(newest.t, QTimeZone::UTC).date();
        self->provider_->split_factor(in, since, QDateTime::currentDateTimeUtc().date(),
                                      [self, ratio, invalidate, finish, in](std::optional<double> factor) {
            if (factor && std::fabs(*factor - ratio) / ratio <= 0.02) {
                invalidate("confirmed by corporate actions", ratio);
                return finish(true);
            }
            qInfo().noquote() << "Split check for" << in.symbol() << QString("- closes differ by a factor of %1").arg(ratio, 0, 'f', 4)
                              << "without corporate-action evidence: stored bars kept";
            finish(false);
        });
    });
}

void HistoryService::close(const SeriesKey& key) {
    std::lock_guard lock(m_);
    auto it = entries_.find(key.str());
    if (it == entries_.end()) return;
    if (--it->refs <= 0) {
        it->refs = 0;
        // Keep the snapshot cached (shared between windows, P12) but drop all live state, the
        // snapshot's live tail included: live updates stop while nobody has it open, and stale
        // merge state would make the next live minute replace the wrong bar on reopening.
        it->reset_live();
        if (it->snap && (!it->snap->tail.isEmpty() || it->snap->replace_last)) {
            auto s = std::make_shared<BarSeries>(*it->snap);
            s->tail.clear();
            s->replace_last = false;
            it->snap = s;
        }
        it->closed_seq = ++close_seq_;
        drop_closed();
    }
}

void HistoryService::drop_closed() {
    QVector<QPair<quint64, QString>> closed;
    for (auto it = entries_.cbegin(); it != entries_.cend(); ++it)
        if (it->refs <= 0 && !it->loading) closed.push_back({it->closed_seq, it.key()});  // a load still writes to its entry
    if (closed.size() <= kClosedKept) return;
    std::sort(closed.begin(), closed.end());
    for (qsizetype i = 0; i < closed.size() - kClosedKept; ++i) entries_.remove(closed[i].second);
}

int HistoryService::cached_series() const {
    std::lock_guard lock(m_);
    return int(entries_.size());
}

int HistoryService::load_priority(const SeriesKey& key) const {
    std::lock_guard lock(m_);
    const auto it = entries_.constFind(key.str());
    return it == entries_.cend() ? int(market::Interactive) : it->load_priority;
}

void HistoryService::raise_load(InstrumentId id, int priority) {
    if (!provider_) return;
    if (const auto in = master_.by_id(id)) provider_->raise_priority(*in, priority);
}

void HistoryService::extend_back(const SeriesKey& key) {
    {
        std::lock_guard lock(m_);
        auto it = entries_.find(key.str());
        if (it == entries_.end() || it->loading) return;
        if (it->snap && it->snap->start_of_history) return;
        const qint64 chunk = std::max<qint64>(interval_nominal_ms(key.interval) * 2000, interval_intraday(key.interval) ? 20 * kDay : 365 * kDay);
        it->from -= chunk;
    }
    schedule_load(key, 2);
}

void HistoryService::reload(const SeriesKey& key) { schedule_load(key, 1); }

void HistoryService::reload_all() {
    QVector<SeriesKey> keys;
    {
        std::lock_guard lock(m_);
        for (const auto& e : entries_)
            if (e.refs > 0) keys.push_back(e.key);
    }
    for (const auto& k : keys) schedule_load(k, 1);
}

void HistoryService::rebuild_instrument(InstrumentId id) {
    QVector<SeriesKey> keys;
    {
        std::lock_guard lock(m_);
        for (const auto& e : entries_)
            if (e.refs > 0 && e.key.instrument == id) keys.push_back(e.key);
    }
    for (const auto& key : keys)
        run_async([this, key] {
            auto in = master_.by_id(key.instrument);
            if (!in) return;
            Millis from;
            {
                std::lock_guard lock(m_);
                auto it = entries_.find(key.str());
                if (it == entries_.end() || it->refs <= 0 || it->loading) return;  // a load in progress publishes anyway
                from = it->from;
            }
            publish_snapshot(key, build(key, from, *in, nullptr), true);
        });
}

void HistoryService::reload_instrument(InstrumentId id) {
    QVector<SeriesKey> keys;
    {
        std::lock_guard lock(m_);
        for (const auto& e : entries_)
            if (e.refs > 0 && e.key.instrument == id) keys.push_back(e.key);
    }
    for (const auto& k : keys) schedule_load(k, 1);
}

void HistoryService::reconcile(InstrumentId id, Millis from, Millis to) {
    if (to <= from) return;
    QVector<SeriesKey> keys;
    {
        std::lock_guard lock(m_);
        for (auto& e : entries_)
            if (e.refs > 0 && e.key.instrument == id) {
                e.reconcile_from = e.reconcile_from ? std::min(e.reconcile_from, from) : from;
                e.reconcile_to = std::max(e.reconcile_to, to);
                keys.push_back(e.key);
            }
    }
    for (const auto& k : keys) schedule_load(k, 3);
}

void HistoryService::schedule_load(const SeriesKey& key, int priority) {
    bool raise = false;
    {
        std::lock_guard lock(m_);
        const auto it = entries_.find(key.str());
        if (it == entries_.end()) return;  // closed and let go meanwhile
        priority = std::max(priority, it->open_priority);  // a reload of a background series stays in the background
        if (it->loading) {
            it->reload_pending = true;
            raise = priority < it->load_priority;
            if (!raise) return;
        }
        it->load_priority = priority;
        it->loading = true;
    }
    if (raise) raise_load(key.instrument, priority);
    else run_async([this, key] { load(key); });
}

void HistoryService::finish_load(const SeriesKey& key, Millis at, bool again) {
    {
        std::lock_guard lock(m_);
        const auto it = entries_.find(key.str());
        if (it == entries_.end()) return;
        it->last_refresh = at;
        again = again || it->reload_pending;
        it->reload_pending = false;
        it->loading = again;  // still loading when it goes on, so a chart that opens it now raises the next load
        if (!again) drop_closed();
    }
    if (again) run_async([this, key] { load(key); });
}

void HistoryService::ensure_live_sub(InstrumentId id) {
    std::lock_guard lock(m_);
    if (live_subs_.count(id)) return;
    // Ordered, queued delivery on this (the GUI) thread: providers publish from their feed threads.
    auto bars = hub_.subscribe(hub::LiveBarTopic{id}, this, [this](const hub::LiveBar& lb) { on_live_bar(lb); },
                               hub::Throttle::ordered());
    auto session = hub_.subscribe(hub::SessionTopic{id}, this, [this](const hub::SessionStats& st) {
        if (!std::isfinite(st.last)) return;
        hub::LiveBar lb;
        lb.instrument = st.instrument;
        lb.session = true;
        // The figures cover every minute up to as_of (the minutes before it are part of the session bar).
        const Millis at = st.as_of ? st.as_of : st.time;
        lb.bar.t = at;
        lb.bar.t_end = at + 60000;
        lb.bar.o = std::isfinite(st.open) ? st.open : st.last;
        lb.bar.h = std::isfinite(st.high) ? std::max(st.high, st.last) : st.last;
        lb.bar.l = std::isfinite(st.low) ? std::min(st.low, st.last) : st.last;
        lb.bar.c = st.last;
        lb.bar.v = st.volume;
        lb.bar.status = kBarProvisional;
        lb.provider = st.provider;
        lb.generation = st.generation;
        on_live_bar(lb);
    }, hub::Throttle::ordered());
    auto feed = hub_.subscribe(hub::FeedStatusTopic{id}, this, [this](const hub::FeedStatus& f) { on_feed_status(f); },
                               hub::Throttle::ordered());
    live_subs_.emplace(id, LiveSubs{std::move(bars), std::move(session), std::move(feed)});
}

void HistoryService::on_feed_status(const hub::FeedStatus& f) {
    // A stream that stopped (disconnect, refusal, switched off) and streams again leaves a gap the
    // stream can't fill: the instrument's open series fetch that range again, once. An unbroken
    // stream costs no fetch.
    const bool streaming = f.state == "live" || f.state == "demo";
    auto& st = stream_[f.instrument];
    const Millis now = now_ms();
    if (st.streaming && !streaming) st.lost_at = now;
    if (!st.streaming && streaming) {
        if (st.lost_at) {
            qInfo().noquote() << "Stream gap for instrument" << f.instrument << "-" << (now - st.lost_at) / 1000 << "s: fetching it again";
            reconcile(f.instrument, st.lost_at - 60000, now);
            st.lost_at = 0;
        } else if (!st.initial_reconciled) {
            // The first live status during a regular session: the session so far is fetched again once,
            // replacing minutes stored from trades alone (thin where the feed samples its trades) and any
            // the stream never crossed. Outside a session the session-end reconciliation covers the day.
            std::optional<QString> exchange;
            {
                std::lock_guard lock(m_);
                const auto it = instruments_.constFind(f.instrument);
                if (it != instruments_.constEnd() && !it->synthetic) exchange = it->exchange;
            }
            if (exchange) {
                const auto regular = cal_.open_calendar(*exchange, SessionMode::Regular);
                if (regular.valid())
                    if (const auto inst = regular.instance_at(now)) {
                        st.initial_reconciled = true;
                        reconcile(f.instrument, inst->start, now);
                    }
            }
        }
    }
    st.streaming = streaming;
}

void HistoryService::publish_snapshot(const SeriesKey& key, BarSeriesPtr s, bool revised) {
    {
        std::lock_guard lock(m_);
        auto it = entries_.find(key.str());
        if (it == entries_.end()) return;
        it->snap = s;
        // Live state restarts after a rebuild; minutes after the new cutoff re-merge on the next update.
        it->reset_live();
        // The cutoff is where the source data ends, not where the last bar's bucket ends: on a 5m
        // chart the newest bar is the bucket still forming, and the minutes after the source data
        // must be merged into it, not skipped until the next bucket opens.
        const BarRec* lr = s ? last_real(s->bars) : nullptr;
        it->history_cutoff = lr ? (s->source_end > 0 ? std::min(lr->t_end, s->source_end) : lr->t_end) : 0;
    }
    QPointer<HistoryService> self(this);
    QMetaObject::invokeMethod(this, [self, key, revised] {
        if (self) Q_EMIT self->series_updated(key, revised);
    }, Qt::QueuedConnection);
}

void HistoryService::fail(const SeriesKey& key, const QString& message) {
    QPointer<HistoryService> self(this);
    QMetaObject::invokeMethod(this, [self, key, message] {
        if (self) Q_EMIT self->fetch_failed(key, message);
    }, Qt::QueuedConnection);
}

BarSeriesPtr HistoryService::build_now(const SeriesKey& key, Millis from) {
    auto in = master_.by_id(key.instrument);
    if (!in) return nullptr;
    QString notice;
    return build(key, from, *in, &notice);
}

int HistoryService::unavailable_sources(const Instrument& in) {
    int mask = 0;
    for (const SourceInterval s : {SourceInterval::M1, SourceInterval::M5, SourceInterval::H1}) {
        const auto sid = series_id(in, s, false);
        if (sid && store_.negative_has(QString("unavailable:%1").arg(sid))) mask |= source_bit(s);
    }
    return mask;
}

BarSeriesPtr HistoryService::build(const SeriesKey& key, Millis from, const Instrument& in, QString* notice_out) {
    auto s = std::make_shared<BarSeries>();
    s->instrument = key.instrument;
    s->interval = key.interval;
    s->session = key.session;
    s->synthetic = in.synthetic;
    s->revision = revision_++;
    const Millis now = now_ms();
    const qint64 range_days = std::max<qint64>(1, (now - from) / kDay);
    bool clock = false;
    QString notice;
    auto add_notice = [&](const QString& n) { notice = notice.isEmpty() ? n : notice + "; " + n; };
    const bool intraday = interval_intraday(key.interval);
    const SourceInterval src = choose_source(key.interval, range_days, clock, notice, intraday ? unavailable_sources(in) : 0);
    s->source = source_name(src);
    s->clock_aligned = clock;
    const qint64 sid = series_id(in, src, false);
    // Read a little earlier than `from` so the first aggregated bucket is complete.
    QVector<BarRec> bars = sid ? store_.read_bars(sid, from - kDay, std::numeric_limits<Millis>::max()) : QVector<BarRec>{};
    for (const auto& b : bars) s->source_end = std::max(s->source_end, b.t_end);
    s->source_end = std::min(s->source_end, now);
    const auto sess = cal_.sessions(in.exchange);
    const auto zone = cal_.zone(sess.timezone);
    // Trading hours (design §6.4): `grid` places the chart's buckets; `open` is when the market
    // actually trades, invalid where the hours are not known.
    const auto grid = cal_.calendar(in.exchange, key.session);
    const auto open = in.synthetic ? trading::time::SessionCalendar() : cal_.open_calendar(in.exchange, key.session);
    const auto regular = in.synthetic ? trading::time::SessionCalendar() : cal_.open_calendar(in.exchange, SessionMode::Regular);
    const auto full = in.synthetic ? trading::time::SessionCalendar() : cal_.open_calendar(in.exchange, SessionMode::Extended);
    if (intraday) {
        const int minutes = interval_minutes(key.interval);
        if (src != SourceInterval::D1)
            bars = open.valid() ? classify_session(bars, open, regular, full, &s->outside_hours) : filter_session(bars, grid);
        if (src == SourceInterval::D1) {
            // Fallback: no intraday prices for this symbol, so the chart shows daily bars as they are.
        } else if (source_minutes(src) > minutes) {
            // Fallback: coarser bars than the chart's interval, shown as they are (never split up).
        } else if (src == SourceInterval::H1) {
            bars = minutes == 60 ? bars : aggregate_intraday(bars, minutes, grid, true, zone.get());
        } else if (minutes != source_minutes(src)) {
            // With pre-market shown a bar can start before the regular open and end after it.
            const auto reg = cal_.calendar(in.exchange, SessionMode::Regular);
            bars = aggregate_intraday(bars, minutes, grid, false, zone.get(), key.session == SessionMode::Extended ? &reg : nullptr);
        } else {
            for (auto& b : bars)
                if (auto inst = grid.instance_at(b.t)) b.t_end = std::min<Millis>(b.t_end, inst->end);
        }
    } else if (key.interval == Interval::W1 || key.interval == Interval::MN1) {
        bars = aggregate_calendar(bars, key.interval == Interval::W1, zone.get());
    } else if (open.valid()) {
        // Daily bars on a day the market does not trade are not shown.
        const auto weekly = open.spec().day_mask;
        QVector<BarRec> kept;
        kept.reserve(bars.size());
        for (const auto& b : bars) {
            const QDate d = cal_.trading_date(in.exchange, b.t);
            if (weekly & (1u << (d.dayOfWeek() - 1))) kept.push_back(b);
            else ++s->outside_hours;
        }
        bars = std::move(kept);
    }
    // s->outside_hours is reported by the chart only when Settings -> Display asks for it.
    // Trim to the requested range (keep the bucket containing `from`).
    auto first = std::lower_bound(bars.begin(), bars.end(), from, [](const BarRec& b, Millis t) { return b.t_end <= t; });
    if (first != bars.begin()) bars.erase(bars.begin(), first);
    // Every slot of trading time the provider answered for gets its place (design §6.4): a slot with
    // no bar inside final or unavailable coverage is a placeholder with no prices, marked missing.
    // Empty coverage (nothing traded) is compressed, like a closure; ranges not fetched yet are not
    // marked.
    if (open.valid() && sid && !bars.isEmpty() && key.interval != Interval::W1 && key.interval != Interval::MN1) {
        QVector<Range> answered, empty;
        for (const auto& c : store_.coverage(sid)) {
            if (c.status == store::CoverageStatus::Final || c.status == store::CoverageStatus::Unavailable) answered.push_back({c.from, c.to});
            else if (c.status == store::CoverageStatus::Empty) empty.push_back({c.from, c.to});
        }
        auto inside = [](const QVector<Range>& v, const Range& r) {
            for (const auto& x : v)
                if (r.from >= x.from && r.to <= x.to) return true;
            return false;
        };
        auto touches = [](const QVector<Range>& v, const Range& r) {
            for (const auto& x : v)
                if (r.from < x.to && r.to > x.from) return true;
            return false;
        };
        QVector<Range> slots;
        const bool daily_slots = !intraday || src == SourceInterval::D1;
        if (daily_slots) {
            // One slot per trading day, timed like daily bars.
            Millis t = bars.front().t;
            auto inst = open.instance_at(t);
            if (!inst) inst = open.next_start_at_or_after(t);
            std::int64_t last_day = std::numeric_limits<std::int64_t>::min();
            for (int guard = 0; inst && guard < 20000; ++guard) {
                const auto next = open.next_start_at_or_after(inst->end);
                const bool day_done = !next || next->trading_day != inst->trading_day;
                if (day_done && inst->trading_day != last_day) {
                    if (inst->end > now) break;  // today is not over
                    last_day = inst->trading_day;
                    const Millis bt = cal_.daily_bar_time(in.exchange, date_of_day(inst->trading_day));
                    if (bt >= bars.front().t) slots.push_back({bt, bt + kDay});
                }
                inst = next;
            }
        } else {
            const int minutes = interval_minutes(key.interval);
            const qint64 slot_len = qint64(std::max(minutes, source_minutes(src))) * 60000;
            const bool clocked = src == SourceInterval::H1;
            // Leave the newest two slots (at least 5 minutes) to the live feed.
            const Millis limit = now - std::max<qint64>(2 * slot_len, 5 * 60000);
            slots = expected_slots(grid, open, slot_len, clocked, bars.front().t, limit);
        }
        // Empty slots, in runs.
        QVector<BarRec> holes;
        int bi = 0;
        QVector<Range> run;
        auto flush = [&] {
            if (run.isEmpty()) return;
            qint64 run_ms = 0;
            for (const auto& r : run) run_ms += r.to - r.from;
            // 1-minute data has no rows for minutes without trades: a short run is a quiet market.
            const bool quiet = intraday && src == SourceInterval::M1 && run_ms < 15LL * 60000;
            if (!quiet)
                for (const auto& r : run) {
                    BarRec h;
                    h.t = r.from;
                    h.t_end = r.to;
                    h.o = h.h = h.l = h.c = kNaN;
                    h.status = kBarMissing;
                    holes.push_back(h);
                }
            run.clear();
        };
        for (const auto& r : slots) {
            while (bi < bars.size() && bars[bi].t < r.from) ++bi;
            const bool filled = bi < bars.size() && bars[bi].t < r.to;
            if (filled || touches(empty, r) || !inside(answered, {r.from, std::min(r.to, now)})) {
                flush();
                continue;
            }
            run.push_back(r);
        }
        flush();
        if (!holes.isEmpty()) {
            s->missing_slots += int(holes.size());
            QVector<BarRec> merged;
            merged.reserve(bars.size() + holes.size());
            std::merge(bars.begin(), bars.end(), holes.begin(), holes.end(), std::back_inserter(merged),
                       [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
            bars = std::move(merged);
        }
    }
    s->bars = std::move(bars);
    s->notice = notice;
    if (notice_out) *notice_out = notice;
    return s;
}

Millis HistoryService::daily_bar_start(const QString& exchange, Millis t) const {
    const QDate date = cal_.trading_date(exchange, t);
    const Millis bar = cal_.daily_bar_time(exchange, date);
    return bar <= t ? bar : cal_.daily_bar_time(exchange, date.addDays(-1));
}

void HistoryService::load(const SeriesKey& key) {
    Millis from, rec_from = 0, rec_to = 0;
    {
        std::lock_guard lock(m_);
        auto& e = entries_[key.str()];
        from = e.from;
        rec_from = e.reconcile_from;
        rec_to = e.reconcile_to;
        e.reconcile_from = e.reconcile_to = 0;
    }
    auto inopt = master_.by_id(key.instrument);
    if (!inopt) {
        std::lock_guard lock(m_);
        entries_[key.str()].loading = false;
        drop_closed();
        return;
    }
    const Instrument in = *inopt;
    // Publish what the store already has immediately; a request never blocks the UI.
    auto initial = build(key, from, in, nullptr);
    const Millis now = now_ms();
    QVector<Range> missing;
    SourceInterval src = SourceInterval::D1;
    qint64 sid = 0;
    const bool can_fetch = provider_ && provider_->available();
    if (can_fetch) {
        bool clock = false;
        QString notice;
        src = choose_source(key.interval, std::max<qint64>(1, (now - from) / kDay), clock, notice,
                            interval_intraday(key.interval) ? unavailable_sources(in) : 0);
        if (!provider_->supports(src)) src = SourceInterval::D1;
        sid = series_id(in, src);
        QVector<Range> covered;
        for (const auto& c : store_.coverage(sid)) {
            // Provisional coverage is fetched again once it is old enough to have become final.
            const bool stale_provisional = c.status == store::CoverageStatus::Provisional && now - c.fetched_at > kFinaliseMs;
            if (!stale_provisional) covered.push_back({c.from, c.to});
        }
        missing = subtract({from, now}, covered);
        // Skip a tiny tail gap: re-opening is served from the store (design §20.3); the live feed
        // fills the newest minutes.
        const bool daily = src == SourceInterval::D1;
        const qint64 min_tail = daily ? 6LL * 3600000 : 5LL * 60000;
        const auto regular = daily ? cal_.calendar(in.exchange, SessionMode::Regular) : trading::time::SessionCalendar();
        // A session that ended in the gap: its daily bar was last asked for before that, and may hold only a part of it.
        auto session_ended = [&](const Range& r) {
            auto inst = regular.instance_at(r.from);
            if (!inst) inst = regular.next_start_at_or_after(r.from);
            return inst && inst->end <= r.to;
        };
        missing.erase(std::remove_if(missing.begin(), missing.end(),
                                     [&](const Range& r) {
                                         return r.to >= now - 1000 && r.to - r.from < min_tail && r.from > from && !(daily && session_ended(r));
                                     }),
                      missing.end());
        if (daily) {
            // Parts of a session kept as its daily bar by a build that never asked for them again: from the oldest on, in one request.
            bool repaired;
            {
                std::lock_guard lock(m_);
                repaired = daily_repaired_.contains(sid);
            }
            if (!repaired)
                for (const auto& b : store_.read_bars(sid, from - kDay, now))
                    if (is_provisional(b) && b.t_end <= now - kFinaliseMs) {
                        missing.push_back({b.t, now});
                        break;
                    }
            // Providers give the bars that start inside the range, and a daily bar starts at the open: a range that begins
            // later in the day would leave out the very bar it is for.
            for (auto& r : missing) r.from = daily_bar_start(in.exchange, r.from);
        }
        // A reconciliation range is fetched again whatever its coverage says (even a short tail).
        if (rec_to > rec_from) {
            const Millis start = std::max(rec_from, from);
            missing.push_back({daily ? daily_bar_start(in.exchange, start) : start, std::min(rec_to, now)});
        }
        if (missing.size() > 1) {
            std::sort(missing.begin(), missing.end(), [](const Range& a, const Range& b) { return a.from < b.from; });
            QVector<Range> merged;
            for (const auto& r : missing) {
                if (r.to <= r.from) continue;
                if (!merged.isEmpty() && r.from <= merged.back().to) merged.back().to = std::max(merged.back().to, r.to);
                else merged.push_back(r);
            }
            missing = merged;
        }
    }
    QVector<Range> segments;
    const qint64 max_len = qint64(provider_ ? std::max(1, provider_->max_range_days(src)) : 120) * kDay;
    for (const auto& m : missing)
        for (const auto& seg : split_range(m, max_len)) segments.push_back(seg);
    {
        auto s = std::const_pointer_cast<BarSeries>(initial);
        for (const auto& seg : segments) s->pending.push_back({seg.from, seg.to});
    }
    publish_snapshot(key, initial, false);
    {
        // Diagnostics (design §18): one line per load that fetches, has nothing or cannot fetch.
        const int stored = initial ? int(initial->bars.size()) : 0;
        if (!can_fetch && stored == 0)
            qInfo().noquote() << "Chart" << in.symbol() << key.str() << "- no bars in the store and no data provider connected";
        else if (!segments.isEmpty() || stored == 0)
            qInfo().noquote() << "Chart" << in.symbol() << key.str() << "-" << stored << "bars in the store," << segments.size()
                              << "range(s) to fetch";
    }
    if (segments.isEmpty()) {
        finish_load(key, now, false);
        return;
    }
    auto pending = std::make_shared<std::atomic<int>>(int(segments.size()));
    auto fallback = std::make_shared<std::atomic<bool>>(false);  // the provider has no data at this resolution
    auto any_bars = std::make_shared<std::atomic<bool>>(false);
    auto last_error = std::make_shared<std::atomic<int>>(int(FetchError::None));
    auto unsaved = std::make_shared<std::atomic<bool>>(false);  // bars came, and the store couldn't take them
    const BarRec* initial_last = initial ? last_real(initial->bars) : nullptr;
    const BarRec shown = initial_last ? *initial_last : BarRec{};  // a copy: the last bar on show before the fetch
    const Millis shown_last = initial_last ? shown.t : 0;
    auto revised = std::make_shared<std::atomic<bool>>(false);  // a segment brought bars older than that one
    const int priority = load_priority(key);  // a chart may have opened the series since the load started
    for (const auto& seg : segments) {
        provider_->fetch(in, src, seg.from, seg.to, priority,
                         [this, key, in, src, sid, seg, pending, shown, shown_last, revised, fallback, any_bars, last_error, unsaved](market::FetchResult r) {
            const Millis t_now = now_ms();
            const Millis end = std::min(seg.to, t_now);
            if (r.ok() || r.error == FetchError::NoData) {
                if (!r.bars.isEmpty()) {
                    for (auto& b : r.bars) b.status = b.t_end > t_now - kFinaliseMs ? kBarProvisional : 0;
                }
                if (!r.bars.isEmpty() && !store_.write_bars(sid, r.bars)) {
                    // Like an error, never written as coverage: the range is asked for again on the next load.
                    unsaved->store(true);
                    qWarning().noquote() << "Chart" << in.symbol() << key.str() << "- the bars received could not be saved";
                } else if (!r.bars.isEmpty()) {
                    any_bars->store(true);
                    if (shown_last > 0 && r.bars.front().t < shown_last) revised->store(true);
                    const Millis final_end = std::min(end, t_now - kFinaliseMs);
                    if (final_end > seg.from) store_.add_coverage(sid, seg.from, final_end, store::CoverageStatus::Final);
                    if (end > std::max(seg.from, final_end))
                        store_.add_coverage(sid, std::max(seg.from, final_end), end, store::CoverageStatus::Provisional);
                } else if (end > seg.from) {
                    // Nothing traded in the range (or before the series begins): compressed, never re-asked.
                    // The last half hour may still fill in, so it stays provisional.
                    const Millis final_end = std::min(end, t_now - kFinaliseMs);
                    if (final_end > seg.from) store_.add_coverage(sid, seg.from, final_end, store::CoverageStatus::Empty);
                    if (end > std::max(seg.from, final_end))
                        store_.add_coverage(sid, std::max(seg.from, final_end), end, store::CoverageStatus::Provisional);
                }
                qInfo().noquote() << "Chart" << in.symbol() << key.str() << "-" << r.bars.size() << "bars received";
            } else if (r.error == FetchError::Unavailable) {
                // The provider can't serve this resolution or range: remembered, and the chart falls back
                // to the next coarser resolution.
                if (end > seg.from) store_.add_coverage(sid, seg.from, end, store::CoverageStatus::Unavailable);
                if (src != SourceInterval::D1) {
                    store_.negative_put(QString("unavailable:%1").arg(sid), t_now + 30 * kDay);
                    fallback->store(true);
                    qWarning().noquote() << "Chart" << in.symbol() << key.str() << "- the provider has no" << resolution_words(src)
                                         << "prices for this symbol; trying" << resolution_words(coarser(src)) << "prices";
                }
            } else {
                // An error is never written as coverage: the range is asked for again on the next load.
                last_error->store(int(r.error));
                if (r.error == FetchError::UnknownSymbol) store_.negative_put("bars:" + in.symbol(), t_now + kDay);
                qWarning().noquote() << "Chart" << in.symbol() << key.str() << "- fetch failed:" << fetch_error_name(r.error)
                                     << (r.message.isEmpty() ? QString() : "(" + r.message + ")");
            }
            if (--*pending == 0) {
                Millis f;
                {
                    std::lock_guard lock(m_);
                    f = entries_[key.str()].from;
                }
                auto snap = build(key, f, in, nullptr);
                {
                    auto s = std::const_pointer_cast<BarSeries>(snap);
                    auto first = store_.first_bar(sid);
                    s->start_of_history = first && first->t > f + 7 * kDay;
                }
                if (src == SourceInterval::D1 && shown_last > 0) {
                    // The last day, week or month on show can change with no bar older than it and none added: the indicators
                    // have calculated it from the old values.
                    const auto it = std::lower_bound(snap->bars.cbegin(), snap->bars.cend(), shown_last,
                                                     [](const BarRec& b, Millis t) { return b.t < t; });
                    if (it != snap->bars.cend() && it->t == shown_last &&
                        (it->o != shown.o || it->h != shown.h || it->l != shown.l || it->c != shown.c || it->v != shown.v))
                        revised->store(true);
                }
                publish_snapshot(key, snap, revised->load());
                if (src == SourceInterval::D1 && last_error->load() == int(FetchError::None) && !unsaved->load()) {
                    std::lock_guard lock(m_);
                    daily_repaired_.insert(sid);
                }
                if (last_error->load() != int(FetchError::None)) fail(key, fetch_error_text(FetchError(last_error->load())));
                else if (unsaved->load())
                    fail(key, tr("Prices were received but could not be saved, because another program is using the price cache. They "
                                 "are asked for again when the chart is loaded again."));
                {
                    std::lock_guard lock(m_);
                    entries_[key.str()].waiting_for_provider = last_error->load() == int(FetchError::Disconnected);
                }
                finish_load(key, t_now, fallback->load());  // unavailable: again, from the next coarser resolution
            }
        });
    }
    // Raised between reading the priority and the last fetch above: those fetches missed it.
    if (const int raised = load_priority(key); raised < priority) provider_->raise_priority(in, raised);
}

void HistoryService::refresh_tick() {
    // No polling of open series: the stream keeps them current. Once per trading day, after the
    // regular session ends, the day of each open intraday series is fetched again (reconciliation).
    QVector<QPair<InstrumentId, QPair<Millis, Millis>>> todo;
    {
        std::lock_guard lock(m_);
        const Millis now = now_ms();
        for (auto& e : entries_) {
            if (e.refs <= 0 || e.loading || !interval_intraday(e.key.interval)) continue;
            auto it = instruments_.find(e.key.instrument);
            if (it == instruments_.end() || it->synthetic) continue;
            const auto cal = cal_.open_calendar(it->exchange, SessionMode::Regular);
            if (!cal.valid()) continue;
            const QDate today = cal_.trading_date(it->exchange, now);
            QDate& reconciled = reconciled_day_[e.key.str()];
            if (reconciled == today) continue;
            // The last regular session that has ended, if it ended today.
            auto inst = cal.instance_at(now - 1);
            if (inst) continue;  // still open
            const auto last = cal.next_start_at_or_after(now - kDay);
            if (!last || last->start > now || last->end > now) continue;
            if (cal_.trading_date(it->exchange, last->start) != today) continue;
            if (now - last->end < 15 * 60000) continue;  // give the provider time to finalise
            reconciled = today;
            todo.push_back({e.key.instrument, {last->start, last->end}});
        }
    }
    for (const auto& [id, r] : todo) reconcile(id, r.first, r.second);
}

int HistoryService::subscribe_live(const SeriesKey& key, LiveSink sink) {
    std::lock_guard lock(m_);
    const int id = next_sink_++;
    live_sinks_[id] = {key, std::move(sink)};
    return id;
}

void HistoryService::unsubscribe_live(int id) {
    std::lock_guard lock(m_);
    live_sinks_.erase(id);
}

BarRec HistoryService::LiveMinute::shown() const {
    if (!has_provider) return trades;
    BarRec b = provider;
    if (final || !has_trades) return b;
    // A trade newer than the provider's last update moves only the close (and the high or low it passes).
    // The trades' own high and low don't count: a feed's trades may include prints the provider's bars leave
    // out, which would draw tails its bars never have. The open and the volume stay the provider's too
    // (trades may have started mid-minute, or be sampled).
    if (close_from_trades && std::isfinite(trades.c)) {
        b.c = trades.c;
        b.h = std::isfinite(b.h) ? std::max(b.h, b.c) : b.c;
        b.l = std::isfinite(b.l) ? std::min(b.l, b.c) : b.c;
    }
    return b;
}

void HistoryService::on_live_bar(const hub::LiveBar& lb) {
    Instrument in;
    {
        std::lock_guard lock(m_);
        auto it = instruments_.find(lb.instrument);
        if (it == instruments_.end()) return;
        in = *it;
    }
    if (hub::stale_generation(lb.generation, live_generation_)) return;  // late, from a previous generation
    if (lb.refetch) {
        // A trade in this minute was corrected or cancelled: the stored minute is fetched again.
        const Millis end = lb.bar.t_end > lb.bar.t ? lb.bar.t_end : lb.bar.t + 60000;
        if (const auto sid = series_id(in, SourceInterval::M1, false)) store_.clear_coverage(sid, lb.bar.t, end);
        reconcile(lb.instrument, lb.bar.t, end);
        return;
    }
    // A finished minute from the stream is stored when it belongs to this provider's series (same
    // provider and feed); otherwise it is a live overlay, shown but never stored.
    if (lb.final && !lb.session && provider_ && lb.provider == provider_->id() &&
        (lb.feed.isEmpty() || lb.feed == provider_->feed(in))) {
        BarRec b = lb.bar;
        b.status = 0;
        if (const auto sid = series_id(in, SourceInterval::M1)) store_.post_bars(sid, {b});
    }
    std::vector<std::pair<SeriesKey, std::vector<trading::data::DataEvent>>> events;
    QVector<SeriesKey> changed;
    std::lock_guard lock(m_);
    for (auto& e : entries_) {
        if (e.key.instrument != lb.instrument || e.refs <= 0 || !e.snap) continue;
        const BarRec& m = lb.bar;
        const bool intraday = interval_intraday(e.key.interval);
        if (lb.session && intraday) continue;  // a session summary only sets daily-and-above bars
        Millis start, end;
        if (intraday) {
            const Millis m_end = m.t_end > m.t ? m.t_end : m.t + 60000;
            if (m_end <= e.history_cutoff) continue;  // already part of history
            const qint64 len = qint64(interval_minutes(e.key.interval)) * 60000;
            if (e.snap->clock_aligned) {
                const auto z = cal_.zone(cal_.sessions(in.exchange).timezone);
                const std::int64_t local = z->utc_to_local(m.t);
                start = trading::time::floor_div(local, len) * len - (local - m.t);
                end = start + len;
            } else {
                const auto cal = cal_.calendar(in.exchange, e.key.session);
                const auto inst = cal.instance_at(m.t);
                if (!inst) continue;  // outside the selected session
                start = inst->start + ((m.t - inst->start) / len) * len;
                end = std::min<Millis>(start + len, inst->end);
            }
        } else {
            const QDate td = cal_.trading_date(in.exchange, m.t);
            start = cal_.daily_bar_time(in.exchange, td);
            end = start + kDay;
            if (e.key.interval != Interval::D1 && last_real(e.snap->bars)) {
                const auto& lastb = *last_real(e.snap->bars);
                const qint64 span = e.key.interval == Interval::W1 ? 7 * kDay : 31 * kDay;
                if (m.t >= lastb.t && m.t < lastb.t + span) start = lastb.t;
            }
        }
        BarRec mm = m;
        mm.status = kBarProvisional;
        const BarRec* hist_last = last_real(e.snap->bars);
        std::vector<trading::data::DataEvent> evs;
        auto& lbs = e.live_bars;
        // The bucket this minute belongs to. Usually the newest, but a provider's final bar for a
        // minute (Alpaca "b", or a corrected "u") arrives seconds after the next minute's trades
        // have opened a new bucket: it corrects its own bucket in place, never appends a second one.
        auto pos = std::lower_bound(lbs.begin(), lbs.end(), start, [](const BarRec& b, Millis t) { return b.t < t; });
        int idx = -1;
        bool is_new = false;
        if (pos != lbs.end() && pos->t == start) {
            idx = int(pos - lbs.begin());
        } else if (pos == lbs.end()) {  // a new newest bucket
            if (!lbs.isEmpty()) {
                lbs.back().status = kBarProvisional;
                evs.push_back({trading::data::DataEventType::BarClose, to_ntf(lbs.back(), true)});
            }
            BarRec nb;
            nb.t = start;
            nb.t_end = end;
            nb.status = kBarProvisional;
            if (lbs.isEmpty() && hist_last && hist_last->t == start) {
                e.live_merge_last = true;
                e.bucket_base = *hist_last;
                e.bucket_base.t = start;
                e.bucket_base_valid = true;
            }
            lbs.push_back(nb);
            idx = int(lbs.size()) - 1;
            is_new = true;
        } else if (pos == lbs.begin()) {
            continue;  // a late minute for a bucket before the live bars: that bucket is history
        } else {       // a bucket between live bars that had no trades until now
            BarRec nb;
            nb.t = start;
            nb.t_end = end;
            nb.status = kBarProvisional;
            idx = int(pos - lbs.begin());
            lbs.insert(idx, nb);
        }
        if (lb.session) {
            // The session so far, exactly: today's daily bar (minutes that follow only extend it).
            BarRec day = mm;
            day.t = start;
            day.t_end = end;
            e.bucket_base = day;
            e.bucket_base_valid = true;
            for (auto it = e.bucket_minutes.lowerBound(start); it != e.bucket_minutes.end() && it.key() < m.t;)
                it = e.bucket_minutes.erase(it);
            e.live_merge_last = hist_last && hist_last->t == start;
        } else {
            // The latest version of each minute from each source (see LiveMinute: a final bar corrects it).
            auto& lm = e.bucket_minutes[mm.t];
            if (lb.from_trades) {
                lm.trades = mm;
                lm.has_trades = true;
                lm.close_from_trades = true;
            } else if (lb.final || !lm.final) {  // a forming bar never undoes the minute's final one
                lm.provider = mm;
                lm.has_provider = true;
                lm.final = lm.final || lb.final;
                lm.close_from_trades = false;
            }
        }
        BarRec& cur = lbs[idx];
        const bool has_base = e.bucket_base_valid && e.bucket_base.t == start;
        bool first = true;
        // VWAP's prices, from the same minutes as the volume. A 1-minute bar is its own.
        const bool finer = intraday && interval_minutes(e.key.interval) > 1;
        BucketPrices prices;
        if (finer && e.key.session == SessionMode::Extended && !e.snap->clock_aligned) {
            const auto reg = cal_.calendar(in.exchange, SessionMode::Regular);
            prices = BucketPrices(start, end, &reg);
        }
        if (has_base) prices.add_base(e.bucket_base);
        if (has_base) {
            cur.o = e.bucket_base.o;
            cur.h = e.bucket_base.h;
            cur.l = e.bucket_base.l;
            cur.c = e.bucket_base.c;
            cur.v = e.bucket_base.v;
            first = false;
        }
        const bool add_volume = intraday || !has_base;  // daily history volume already covers today so far
        for (auto it = e.bucket_minutes.lowerBound(start); it != e.bucket_minutes.end() && it.key() < end; ++it) {
            const BarRec x = it.value().shown();
            if (first) {
                cur.o = x.o;
                cur.h = x.h;
                cur.l = x.l;
                cur.v = x.v;
                first = false;
                prices.add(x);
            } else {
                cur.h = std::max(cur.h, x.h);
                cur.l = std::min(cur.l, x.l);
                // The minute the history ends in is partly in the base bar already: its prices
                // count, its volume doesn't (it would be counted twice).
                const bool in_history = intraday && x.t < e.history_cutoff;
                if (add_volume && !in_history && std::isfinite(x.v)) {
                    cur.v = (std::isfinite(cur.v) ? cur.v : 0) + x.v;
                    prices.add(x);
                }
            }
            cur.c = x.c;
        }
        if (finer) prices.store(cur);
        // Indicators follow the newest bar; a correction of an older live bar shows on the chart and
        // reaches them with the next rebuild.
        if (is_new) evs.push_back({trading::data::DataEventType::BarOpen, to_ntf(cur, false)});
        else if (idx == int(lbs.size()) - 1) evs.push_back({trading::data::DataEventType::BarUpdate, to_ntf(cur, false)});
        auto s = std::make_shared<BarSeries>(*e.snap);
        // Placeholders the live feed has overtaken give way to the live bars. Read with constLast(): `bars` is shared with
        // the snapshot before it, and back() would copy the whole history on every trade.
        while (!s->bars.isEmpty() && is_placeholder(s->bars.constLast()) && !lbs.isEmpty() &&
               s->bars.constLast().t >= lbs.constFirst().t) {
            --s->missing_slots;
            s->bars.removeLast();
        }
        s->tail = lbs;
        s->replace_last = e.live_merge_last;
        s->revision = revision_++;
        e.snap = s;
        changed.push_back(e.key);
        events.push_back({e.key, std::move(evs)});
    }
    for (auto& [k, evs] : events)
        for (auto& [id, ks] : live_sinks_)
            if (ks.first == k)
                for (const auto& ev : evs) ks.second(ev);
    if (!changed.isEmpty()) {
        QPointer<HistoryService> self(this);
        QMetaObject::invokeMethod(this, [self, changed] {
            if (!self) return;
            for (const auto& k : changed) Q_EMIT self->series_live(k);
        }, Qt::QueuedConnection);
    }
}

// ================================================================ LiveBarBuilder
LiveBarBuilder::LiveBarBuilder(hub::DataHub& hub, store::MarketStore& store, QObject* parent)
    : QObject(parent), hub_(hub), store_(store) {
    generation_sub_ = hub_.subscribe(hub::LiveGenerationTopic{}, this, [this](const quint64& g) { generation_ = g; });
}

void LiveBarBuilder::track(InstrumentId id) {
    if (subs_.count(id)) return;
    // Ordered, queued delivery on this (the GUI) thread: a trade is never dropped or reordered.
    subs_.emplace(id, hub_.subscribe(hub::TradeTopic{id}, this, [this](const hub::TradeEvent& e) { on_trade(e); },
                                     hub::Throttle::ordered()));
}

void LiveBarBuilder::untrack(InstrumentId id) {
    subs_.erase(id);
    current_.remove(id);
}

void LiveBarBuilder::on_trade(const hub::TradeEvent& e) {
    if (!std::isfinite(e.price) || e.price <= 0 || !subs_.count(e.instrument)) return;
    if (e.origin == hub::FieldOrigin::Snapshot) return;  // a snapshot's last price isn't a trade
    if (hub::stale_generation(e.generation, generation_)) return;  // late, from a previous generation
    // The SIP rules (market::sip_trade_flags), as Alpaca builds its bars: an odd lot adds volume but
    // doesn't move the prices; an official close moves nothing.
    const bool oc = e.updates & hub::TradeUpdatesLast, hl = e.updates & hub::TradeUpdatesHighLow,
               vol = (e.updates & hub::TradeUpdatesVolume) && std::isfinite(e.size);
    if (!oc && !hl && !vol) return;
    auto priced = [](const BarRec& b) { return std::isfinite(b.o) && std::isfinite(b.h) && std::isfinite(b.l) && std::isfinite(b.c); };
    const Millis minute = (e.time / 60000) * 60000;
    hub::LiveBar closed;
    bool have_closed = false;
    auto& b = current_[e.instrument];
    if (b.t != minute) {
        if (b.t != 0 && minute > b.t) {
            if (priced(b)) {  // a minute with only volume-only trades makes no bar
                closed.instrument = e.instrument;
                closed.bar = b;
                closed.closed = true;
                closed.from_trades = true;
                closed.provider = e.provider;
                closed.generation = e.generation;
                have_closed = true;
            }
        } else if (b.t != 0 && minute < b.t) {
            return;  // out of order trade for a closed minute
        }
        b = BarRec{};
        b.t = minute;
        b.t_end = minute + 60000;
        b.o = b.h = b.l = b.c = b.v = kNaN;
        b.status = kBarProvisional;
    }
    if (oc && !std::isfinite(b.o)) b.o = e.price;
    if (hl) {
        b.h = std::isfinite(b.h) ? std::max(b.h, e.price) : e.price;
        b.l = std::isfinite(b.l) ? std::min(b.l, e.price) : e.price;
    }
    if (oc) b.c = e.price;
    if (vol) b.v = (std::isfinite(b.v) ? b.v : 0) + e.size;
    if (have_closed) {
        if (series_)
            if (const auto sid = series_(e.instrument)) store_.post_bars(sid, {closed.bar});
        hub_.publish(hub::LiveBarTopic{e.instrument}, closed);
    }
    if (!priced(b)) return;  // not shown until a trade sets its prices
    hub::LiveBar cur;
    cur.instrument = e.instrument;
    cur.bar = b;
    cur.from_trades = true;
    cur.provider = e.provider;
    cur.generation = e.generation;
    hub_.publish(hub::LiveBarTopic{e.instrument}, cur);
}

// ================================================================ QuoteService
QuoteService::QuoteService(hub::DataHub& hub, market::MarketCalendar& cal, QObject* parent)
    : QObject(parent), hub_(hub), cal_(cal) {
    generation_sub_ = hub_.subscribe(hub::LiveGenerationTopic{}, this, [this](const quint64& g) { generation_ = g; });
}

namespace {

// An option's quote origin: Stream only when both sides stream; otherwise the origin of the side that does not.
hub::FieldOrigin option_quote_origin(const hub::OptionTick& t) {
    const bool bid = t.bid.valid(), ask = t.ask.valid();
    if (!bid && !ask) return hub::FieldOrigin::None;
    if (bid && ask) {
        if (t.bid.origin == hub::FieldOrigin::Stream && t.ask.origin == hub::FieldOrigin::Stream) return hub::FieldOrigin::Stream;
        return t.bid.origin != hub::FieldOrigin::Stream ? t.bid.origin : t.ask.origin;
    }
    return bid ? t.bid.origin : t.ask.origin;
}

}  // namespace

void QuoteService::watch(const Instrument& in) {
    auto& w = w_[in.id];
    if (w.refs++ > 0) return;
    w.in = in;
    w.snap.instrument = in.id;
    const InstrumentId id = in.id;
    if (in.is_option()) {
        // Greeks and model fields are not part of the price snapshot: they stay on OptionTickTopic. Not throttled: the
        // order checks read this snapshot, and only held options (a few) are subscribed.
        w.option = hub_.subscribe(hub::OptionTickTopic{id}, this, [this, id](const hub::OptionTick& t) { on_option_tick(id, t); });
        return;
    }
    w.trade = hub_.subscribe(hub::TradeTopic{id}, this, [this, id](const hub::TradeEvent& e) {
        auto it = w_.find(id);
        if (it == w_.end() || !std::isfinite(e.price) || hub::stale_generation(e.generation, generation_)) return;
        auto& s = it->second.snap;
        // A snapshot older than the stream value never overwrites it.
        if (e.origin == hub::FieldOrigin::Snapshot && s.last_origin == hub::FieldOrigin::Stream && e.time <= s.time) return;
        // Only trades that count under the SIP rules move the last price and the session range
        // (an odd lot or an average-price print doesn't). `last` carries the qualifying price.
        const double last = std::isfinite(e.last) ? e.last : (e.updates & hub::TradeUpdatesLast) ? e.price : kNaN;
        if (!std::isfinite(last)) return;
        // The time is the qualifying trade's: a print that doesn't count (an official close at 20:00:00.004) leaves
        // the last price and its time alone, else the chart reads the session phase from the wrong trade.
        if ((e.updates & hub::TradeUpdatesLast) || !std::isfinite(s.last)) {
            s.last = last;
            s.time = e.time;
            s.last_origin = e.origin;
        }
        if (e.updates & hub::TradeUpdatesSessionHighLow) {
            if (std::isfinite(s.high) && e.price > s.high) s.high = e.price;
            if (std::isfinite(s.low) && e.price < s.low) s.low = e.price;
        }
        s.live = e.origin == hub::FieldOrigin::Stream;
        s.stale = false;
        s.source = e.synthetic ? "demo" : e.origin == hub::FieldOrigin::Stream ? "stream" : "snapshot";
        s.provider = e.provider;
        s.generation = e.generation;
        publish(id);
    }, hub::Throttle::latest(100));
    w.quote = hub_.subscribe(hub::QuoteTopic{id}, this, [this, id](const hub::QuoteEvent& q) {
        auto it = w_.find(id);
        if (it == w_.end() || hub::stale_generation(q.generation, generation_)) return;
        auto& s = it->second.snap;
        if (q.origin == hub::FieldOrigin::Snapshot && s.quote_origin == hub::FieldOrigin::Stream && q.time <= s.quote_time) return;
        s.bid = q.bid;
        s.ask = q.ask;
        s.bid_size = q.bid_size;
        s.ask_size = q.ask_size;
        s.quote_time = q.time;
        s.quote_origin = q.origin;
        s.quote_delayed = q.delayed;
        s.quote_provider = q.provider;
        publish(id);
    }, hub::Throttle::latest(100));
    w.session = hub_.subscribe(hub::SessionTopic{id}, this, [this, id](const hub::SessionStats& st) {
        auto it = w_.find(id);
        if (it == w_.end() || hub::stale_generation(st.generation, generation_)) return;
        auto& s = it->second.snap;
        if (std::isfinite(st.open)) s.open = st.open;
        if (std::isfinite(st.high)) s.high = std::isfinite(s.last) && s.last_origin == hub::FieldOrigin::Stream ? std::max(st.high, s.last) : st.high;
        if (std::isfinite(st.low)) s.low = std::isfinite(s.last) && s.last_origin == hub::FieldOrigin::Stream ? std::min(st.low, s.last) : st.low;
        if (std::isfinite(st.volume)) s.volume = st.volume;
        if (std::isfinite(st.previous_close)) s.previous_close = st.previous_close;
        if (st.session_open_time) s.session_open_time = st.session_open_time;
        s.session_origin = st.origin;
        // The session's last price fills in until a newer one arrives.
        if (std::isfinite(st.last) && (!std::isfinite(s.last) || st.time > s.time)) {
            s.last = st.last;
            s.time = st.time;
            s.last_origin = st.origin;
            if (s.source.isEmpty()) s.source = it->second.in.synthetic ? "demo" : st.origin == hub::FieldOrigin::Stream ? "stream" : "snapshot";
        }
        s.provider = st.provider;
        s.generation = st.generation;
        publish(id);
    }, hub::Throttle::ordered());
}

void QuoteService::on_option_tick(InstrumentId id, const hub::OptionTick& t) {
    auto it = w_.find(id);
    if (it == w_.end() || hub::stale_generation(t.generation, generation_)) return;
    auto& s = it->second.snap;
    if (t.bid.valid() || t.ask.valid()) {
        const Millis when = std::max(t.bid.valid() ? t.bid.time : Millis{0}, t.ask.valid() ? t.ask.time : Millis{0});
        const hub::FieldOrigin origin = option_quote_origin(t);
        // A snapshot quote older than a stream quote never overwrites it.
        if (!(origin == hub::FieldOrigin::Snapshot && s.quote_origin == hub::FieldOrigin::Stream && when <= s.quote_time)) {
            s.bid = t.bid.valid() ? t.bid.value : kNaN;
            s.ask = t.ask.valid() ? t.ask.value : kNaN;
            s.quote_time = when;
            s.quote_origin = origin;
            s.quote_delayed = t.delayed;
        }
    }
    if (t.last.valid() && !(t.last.origin == hub::FieldOrigin::Snapshot && s.last_origin == hub::FieldOrigin::Stream && t.last.time <= s.time)) {
        s.last = t.last.value;
        s.time = t.last.time;
        s.last_origin = t.last.origin;
    }
    if (t.volume.valid()) s.volume = t.volume.value;
    if (t.previous_close.valid()) s.previous_close = t.previous_close.value;
    s.live = s.quote_origin == hub::FieldOrigin::Stream;
    s.stale = false;
    s.source = s.quote_origin == hub::FieldOrigin::Stream ? "stream" : "snapshot";
    s.provider = t.provider;
    s.generation = t.generation;
    publish(id);
}

void QuoteService::unwatch(InstrumentId id) {
    auto it = w_.find(id);
    if (it == w_.end()) return;
    if (--it->second.refs > 0) return;
    w_.erase(it);
}

QuoteWatch QuoteService::hold(const Instrument& in) {
    watch(in);
    return QuoteWatch(this, in.id);
}

std::optional<hub::QuoteSnapshot> QuoteService::snapshot(InstrumentId id) const {
    auto it = w_.find(id);
    if (it == w_.end()) return std::nullopt;
    return it->second.snap;
}

std::uint8_t QuoteService::missing_channels(InstrumentId id, std::uint8_t wanted) const {
    auto it = w_.find(id);
    if (it == w_.end()) return wanted;
    const auto& s = it->second.snap;
    std::uint8_t m = wanted;
    if (std::isfinite(s.last)) m &= std::uint8_t(~hub::TradesChannel);
    if (std::isfinite(s.bid) || std::isfinite(s.ask)) m &= std::uint8_t(~hub::QuotesChannel);
    if (std::isfinite(s.previous_close) && std::isfinite(s.open)) m &= std::uint8_t(~hub::SessionBarChannel);
    m &= std::uint8_t(~hub::FinalBarsChannel);  // never primed
    return m;
}

void QuoteService::publish(InstrumentId id) {
    auto it = w_.find(id);
    if (it == w_.end()) return;
    hub_.publish(hub::SnapshotTopic{id}, it->second.snap);
}

// ================================================================ LocalApi
std::optional<Instrument> LocalApi::find(const QString& symbol) const { return master_.resolve(symbol); }

qint64 LocalApi::series_for(const Instrument& in, SourceInterval iv) const {
    // The series with the most bars at this resolution (any feed: the cache holds one provider).
    qint64 best = 0, most = -1;
    for (const auto& [sid, spec] : store_.series_of(in.id)) {
        if (spec.interval != iv) continue;
        const qint64 n = store_.bar_count(sid);
        if (n > most) {
            most = n;
            best = sid;
        }
    }
    return best;
}

QJsonArray LocalApi::eod(const QString& symbol, const QDate& from, const QDate& to, QChar period) const {
    QJsonArray out;
    auto in = find(symbol);
    if (!in) return out;
    const Millis a = cal_.daily_bar_time(in->exchange, from);
    const Millis b = cal_.daily_bar_time(in->exchange, to.addDays(1));
    auto bars = store_.read_bars(series_for(*in, SourceInterval::D1), a, b);
    if (period == 'w' || period == 'm') {
        const auto z = cal_.zone(cal_.sessions(in->exchange).timezone);
        bars = aggregate_calendar(bars, period == 'w', z.get());
    }
    for (const auto& x : bars) {
        QJsonObject o;
        o["date"] = cal_.trading_date(in->exchange, x.t).toString(Qt::ISODate);
        o["open"] = x.o;
        o["high"] = x.h;
        o["low"] = x.l;
        o["close"] = x.c;
        o["volume"] = std::isfinite(x.v) ? QJsonValue(x.v) : QJsonValue();
        out.append(o);
    }
    return out;
}

QJsonArray LocalApi::intraday(const QString& symbol, const QString& interval, qint64 from_s, qint64 to_s) const {
    QJsonArray out;
    auto in = find(symbol);
    if (!in) return out;
    const SourceInterval iv = interval == "5m" ? SourceInterval::M5 : interval == "1h" ? SourceInterval::H1 : SourceInterval::M1;
    for (const auto& x : store_.read_bars(series_for(*in, iv), from_s * 1000, to_s * 1000)) {
        QJsonObject o;
        o["timestamp"] = static_cast<qint64>(x.t / 1000);
        o["datetime"] = QDateTime::fromMSecsSinceEpoch(x.t, QTimeZone::UTC).toString("yyyy-MM-dd HH:mm:ss");
        o["open"] = x.o;
        o["high"] = x.h;
        o["low"] = x.l;
        o["close"] = x.c;
        o["volume"] = std::isfinite(x.v) ? QJsonValue(x.v) : QJsonValue();
        o["provisional"] = is_provisional(x);
        out.append(o);
    }
    return out;
}

QJsonArray LocalApi::search(const QString& query, int limit) const {
    QJsonArray out;
    for (const auto& i : store_.search(query, limit))
        out.append(QJsonObject{{"Code", i.code}, {"Name", i.name}, {"Type", kind_name(i.kind)}, {"Exchange", i.primary_exchange},
                               {"Currency", i.currency}});
    return out;
}

QJsonObject LocalApi::coverage(const QString& symbol) const {
    QJsonObject o;
    auto in = find(symbol);
    if (!in) return o;
    o["code"] = in->symbol();
    static const char* names[] = {"final", "provisional", "empty", "unavailable"};
    QJsonArray series;
    for (const auto& [sid, spec] : store_.series_of(in->id)) {
        QJsonArray arr;
        for (const auto& c : store_.coverage(sid)) {
            arr.append(QJsonObject{{"from", QDateTime::fromMSecsSinceEpoch(c.from, QTimeZone::UTC).toString(Qt::ISODate)},
                                   {"to", QDateTime::fromMSecsSinceEpoch(c.to, QTimeZone::UTC).toString(Qt::ISODate)},
                                   {"status", QString(names[std::clamp(int(c.status), 0, 3)])}});
        }
        series.append(QJsonObject{{"interval", source_name(spec.interval)}, {"feed", spec.feed}, {"price_basis", spec.price_basis},
                                  {"session_scope", spec.session_scope}, {"adjustment", spec.adjustment}, {"ranges", arr},
                                  {"bars", static_cast<qint64>(store_.bar_count(sid))}});
    }
    o["series"] = series;
    return o;
}

}  // namespace swa::history
