// SPDX-License-Identifier: Apache-2.0
#include "market/market.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QHash>
#include <QDebug>
#include <QMetaObject>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <map>
#include <set>

#include "market/symbology.hpp"
#include "store/stores.hpp"

namespace swa::market {

namespace {

constexpr const char* kNewYork = "America/New_York";
constexpr int kFirstYear = 2000;

trading::time::SessionSpec spec(const QString& zone, int open, int close, std::uint8_t days = 0x1F) {
    trading::time::SessionSpec s;
    s.zone = zone.toStdString();
    s.segments.push_back({open, close});
    s.day_mask = days;
    return s;
}

std::int64_t civil(const QDate& d) { return trading::time::days_from_civil(d.year(), unsigned(d.month()), unsigned(d.day())); }

QDate nth_weekday(int year, int month, int weekday, int n) {  // weekday: 1 = Monday; n = 1..4
    QDate d(year, month, 1);
    while (d.dayOfWeek() != weekday) d = d.addDays(1);
    return d.addDays(7 * (n - 1));
}

QDate last_weekday(int year, int month, int weekday) {
    QDate d(year, month, QDate(year, month, 1).daysInMonth());
    while (d.dayOfWeek() != weekday) d = d.addDays(-1);
    return d;
}

// Saturday -> Friday, Sunday -> Monday.
QDate observed(const QDate& d) {
    if (d.dayOfWeek() == 6) return d.addDays(-1);
    if (d.dayOfWeek() == 7) return d.addDays(1);
    return d;
}

// Unscheduled closures (public record of NYSE closings).
const QVector<QPair<QDate, QString>>& special_closures() {
    static const QVector<QPair<QDate, QString>> v = {
        {QDate(2001, 9, 11), "September 11"}, {QDate(2001, 9, 12), "September 11"}, {QDate(2001, 9, 13), "September 11"},
        {QDate(2001, 9, 14), "September 11"}, {QDate(2004, 6, 11), "National Day of Mourning (Reagan)"},
        {QDate(2007, 1, 2), "National Day of Mourning (Ford)"}, {QDate(2012, 10, 29), "Hurricane Sandy"},
        {QDate(2012, 10, 30), "Hurricane Sandy"}, {QDate(2018, 12, 5), "National Day of Mourning (G. H. W. Bush)"},
        {QDate(2025, 1, 9), "National Day of Mourning (Carter)"},
    };
    return v;
}

}  // namespace

// ================================================================ UsCalendar
QDate UsCalendar::easter(int y) {
    const int a = y % 19, b = y / 100, c = y % 100, d = b / 4, e = b % 4, f = (b + 8) / 25, g = (b - f + 1) / 3;
    const int h = (19 * a + b - d - g + 15) % 30, i = c / 4, k = c % 4, l = (32 + 2 * e + 2 * i - h - k) % 7;
    const int m = (a + 11 * h + 22 * l) / 451;
    const int month = (h + l - 7 * m + 114) / 31, day = (h + l - 7 * m + 114) % 31 + 1;
    return QDate(y, month, day);
}

std::optional<QString> UsCalendar::holiday(const QDate& d) {
    if (!d.isValid()) return std::nullopt;
    for (const auto& [day, name] : special_closures())
        if (day == d) return name;
    const int y = d.year();
    // New Year's Day: on a Sunday it moves to Monday; on a Saturday it isn't observed (the Friday
    // before is in the previous trading year).
    const QDate ny(y, 1, 1);
    if (ny.dayOfWeek() != 6 && observed(ny) == d) return QString("New Year's Day");
    if (d == nth_weekday(y, 1, 1, 3)) return QString("Martin Luther King Jr. Day");
    if (d == nth_weekday(y, 2, 1, 3)) return QString("Washington's Birthday");
    if (d == easter(y).addDays(-2)) return QString("Good Friday");
    if (d == last_weekday(y, 5, 1)) return QString("Memorial Day");
    if (y >= 2022 && d == observed(QDate(y, 6, 19))) return QString("Juneteenth");
    if (d == observed(QDate(y, 7, 4))) return QString("Independence Day");
    if (d == nth_weekday(y, 9, 1, 1)) return QString("Labor Day");
    if (d == nth_weekday(y, 11, 4, 4)) return QString("Thanksgiving Day");
    if (d == observed(QDate(y, 12, 25))) return QString("Christmas Day");
    return std::nullopt;
}

std::optional<int> UsCalendar::early_close(const QDate& d) {
    if (!d.isValid() || holiday(d)) return std::nullopt;
    const int wd = d.dayOfWeek();
    // 3 July and 24 December when they fall Monday to Thursday (on a Friday they're the observed holiday).
    if (d.month() == 7 && d.day() == 3 && wd <= 4) return kEarlyClose;
    if (d.month() == 12 && d.day() == 24 && wd <= 4) return kEarlyClose;
    if (d == nth_weekday(d.year(), 11, 4, 4).addDays(1)) return kEarlyClose;  // the day after Thanksgiving
    return std::nullopt;
}

QVector<QDate> UsCalendar::holidays(int year) {
    QVector<QDate> out;
    for (QDate d(year, 1, 1); d.year() == year; d = d.addDays(1))
        if (d.dayOfWeek() <= 5 && holiday(d)) out.push_back(d);
    return out;
}

QVector<QDate> UsCalendar::early_closes(int year) {
    QVector<QDate> out;
    for (QDate d(year, 1, 1); d.year() == year; d = d.addDays(1))
        if (d.dayOfWeek() <= 5 && early_close(d)) out.push_back(d);
    return out;
}

// ================================================================ sessions
ExchangeSessions builtin_sessions(const QString& exch) {
    ExchangeSessions s;
    const QString e = exch.toUpper();
    if (e != "US" && e != "USOPT") {
        s.timezone = "UTC";
        s.regular = spec("UTC", 0, 1440);
        s.extended = s.regular;
        s.hours_known = false;
        return s;
    }
    s.timezone = kNewYork;
    s.regular = spec(kNewYork, UsCalendar::kOpen, UsCalendar::kClose);
    s.extended = e == "US" ? spec(kNewYork, UsCalendar::kPreOpen, UsCalendar::kPostClose) : s.regular;
    std::vector<std::int64_t> closed;
    std::vector<std::pair<std::int64_t, int>> early, early_ext;
    const int last = QDate::currentDate().year() + 2;
    for (int y = kFirstYear; y <= last; ++y) {
        for (const QDate& d : UsCalendar::holidays(y)) closed.push_back(civil(d));
        for (const QDate& d : UsCalendar::early_closes(y)) {
            early.push_back({civil(d), UsCalendar::kEarlyClose});
            // After-hours keep their usual length after an early close (13:00 -> 17:00).
            early_ext.push_back({civil(d), UsCalendar::kEarlyClose + (UsCalendar::kPostClose - UsCalendar::kClose)});
        }
    }
    s.regular.closed_days = closed;
    s.regular.early_closes = early;
    s.extended.closed_days = closed;
    s.extended.early_closes = e == "US" ? early_ext : early;
    return s;
}

MarketCalendar::MarketCalendar(store::MarketStore& store, QString tzdata_dir) : store_(store), tzdb_(tzdata_dir.toStdString()) {}

ExchangeSessions MarketCalendar::build(const QString& exchange) const {
    ExchangeSessions s = builtin_sessions(exchange);
    if (!s.hours_known) return s;
    // calendar_day rows (observed hours) override the rules: a closed day, or a different close.
    const auto days = store_.calendar_days();
    if (days.isEmpty()) return s;
    auto apply = [&](trading::time::SessionSpec& sp, bool extended) {
        std::map<std::int64_t, int> early(sp.early_closes.begin(), sp.early_closes.end());
        std::set<std::int64_t> closed(sp.closed_days.begin(), sp.closed_days.end());
        for (const auto& d : days) {
            const auto k = civil(d.date);
            early.erase(k);
            closed.erase(k);
            if (d.closed()) {
                closed.insert(k);
            } else if (d.close_min != UsCalendar::kClose) {
                early[k] = extended ? std::min(1440, d.close_min + (UsCalendar::kPostClose - UsCalendar::kClose)) : d.close_min;
            }
        }
        sp.closed_days.assign(closed.begin(), closed.end());
        sp.early_closes.assign(early.begin(), early.end());
    };
    const bool has_ext = !(s.extended.segments == s.regular.segments);
    apply(s.regular, false);
    apply(s.extended, has_ext);
    return s;
}

ExchangeSessions MarketCalendar::sessions(const QString& exchange) const {
    const QString key = exchange.isEmpty() ? QString("US") : exchange.toUpper();
    {
        std::lock_guard lock(m_);
        if (auto r = replaced_.find(key); r != replaced_.end()) return *r;
        auto it = cache_.find(key);
        if (it != cache_.end()) return *it;
    }
    ExchangeSessions s = build(key);
    std::lock_guard lock(m_);
    cache_[key] = s;
    return s;
}

void MarketCalendar::override_sessions(const QString& exchange, const ExchangeSessions& s) {
    std::lock_guard lock(m_);
    replaced_[exchange.toUpper()] = s;
}

void MarketCalendar::invalidate() {
    std::lock_guard lock(m_);
    cache_.clear();
}

int MarketCalendar::apply_overrides(const QString& source, const QVector<store::CalendarDay>& days) {
    QVector<store::CalendarDay> write;
    for (auto d : days) {
        if (!d.date.isValid()) continue;
        const bool rule_closed = d.date.dayOfWeek() > 5 || UsCalendar::holiday(d.date).has_value();
        const int rule_close = UsCalendar::early_close(d.date).value_or(UsCalendar::kClose);
        const bool agrees = d.closed() ? rule_closed : (!rule_closed && d.open_min == UsCalendar::kOpen && d.close_min == rule_close);
        if (agrees) continue;
        d.source = source;
        write.push_back(d);
        qInfo().noquote() << "Calendar:" << source << "says" << d.date.toString(Qt::ISODate)
                          << (d.closed() ? QString("is closed")
                                         : QString("trades %1:%2-%3:%4").arg(d.open_min / 60, 2, 10, QChar('0')).arg(d.open_min % 60, 2, 10, QChar('0'))
                                               .arg(d.close_min / 60, 2, 10, QChar('0')).arg(d.close_min % 60, 2, 10, QChar('0')))
                          << "- the rules say" << (rule_closed ? QString("closed") : QString("closes at %1").arg(rule_close / 60.0)) << "; using" << source;
    }
    if (!write.isEmpty()) {
        store_.write_calendar_days(write);
        invalidate();
    }
    return int(write.size());
}

std::shared_ptr<const trading::time::TimeZone> MarketCalendar::zone(const QString& name) const {
    auto z = tzdb_.get(name.toStdString());
    return z ? z.value() : trading::time::TimeZone::utc();
}

trading::time::SessionCalendar MarketCalendar::calendar(const QString& exchange, SessionMode mode) const {
    const auto s = sessions(exchange);
    return trading::time::SessionCalendar(zone(s.timezone), mode == SessionMode::Extended ? s.extended : s.regular);
}

trading::time::SessionCalendar MarketCalendar::open_calendar(const QString& exchange, SessionMode mode) const {
    if (!sessions(exchange).hours_known) return {};
    return calendar(exchange, mode);
}

std::optional<bool> MarketCalendar::is_open(const QString& exchange, Millis t, SessionMode mode) const {
    const auto cal = open_calendar(exchange, mode);
    if (!cal.valid()) return std::nullopt;
    return cal.instance_at(t).has_value();
}

std::optional<SessionPhase> MarketCalendar::session_phase(const QString& exchange, Millis t) const {
    const auto regular = open_calendar(exchange, SessionMode::Regular);
    if (!regular.valid()) return std::nullopt;
    if (regular.instance_at(t)) return SessionPhase::Regular;
    const auto extended = open_calendar(exchange, SessionMode::Extended);
    if (!extended.valid() || !extended.instance_at(t)) return SessionPhase::Closed;
    return t < daily_bar_time(exchange, trading_date(exchange, t)) ? SessionPhase::PreMarket : SessionPhase::AfterHours;
}

double MarketCalendar::years_to_expiry(const QDate& expiry, Millis now) const {
    const auto z = zone(sessions("USOPT").timezone);
    if (!z || !expiry.isValid()) return kNaN;
    const Millis close = z->local_to_utc(civil(expiry) * 86400000LL + 16LL * 3600000LL);
    return double(close - now) / (365.0 * 86400000.0);
}

Millis MarketCalendar::daily_bar_time(const QString& exchange, const QDate& date) const {
    const auto s = sessions(exchange);
    const auto z = zone(s.timezone);
    const int open_min = s.regular.segments.empty() ? 0 : s.regular.segments.front().start_minute;
    return z->local_to_utc(civil(date) * 86400000LL + std::int64_t(open_min) * 60000);
}

QDate MarketCalendar::trading_date(const QString& exchange, Millis t) const {
    const auto s = sessions(exchange);
    const auto z = zone(s.timezone);
    const std::int64_t day = trading::time::floor_div(z->utc_to_local(t), 86400000);
    int y;
    unsigned m, d;
    trading::time::civil_from_days(day, y, m, d);
    return QDate(y, static_cast<int>(m), static_cast<int>(d));
}

trading::data::SymbolInfo MarketCalendar::symbol_info(const Instrument& in) const {
    trading::data::SymbolInfo si;
    si.provider_id = "swa.store";
    si.canonical_symbol = in.symbol().toStdString();
    si.ticker = in.code.toStdString();
    si.exchange = in.exchange.toStdString();
    si.description = in.name.toStdString();
    si.type = kind_name(in.kind).toStdString();
    si.currency = in.currency.toStdString();
    const auto s = sessions(in.exchange);
    si.timezone = s.timezone.toStdString();
    si.session_regular = s.regular;
    si.session_extended = s.extended;
    si.min_tick = 0.0001;
    si.price_precision = 2;
    return si;
}

// ================================================================ InstrumentMaster
InstrumentMaster::InstrumentMaster(store::MarketStore& store, QObject* parent) : QObject(parent), store_(store) {}

std::optional<Instrument> InstrumentMaster::resolve(const QString& raw) {
    const QString s = raw.trimmed();
    if (s.isEmpty()) return std::nullopt;
    if (auto occ = symbology::parse_occ(s)) {
        const QString compact = symbology::occ_compact(*occ);
        if (auto i = store_.find(compact)) return i;
        Instrument o;
        o.code = compact;
        o.kind = InstrumentKind::Option;
        o.exchange = "USOPT";
        o.expiry = occ->expiry;
        o.strike = occ->strike;
        o.right = occ->right;
        o.multiplier = 100;
        o.option_root = occ->root;
        o.id = ensure(o);
        return o.id ? store_.instrument(o.id) : std::nullopt;
    }
    if (auto i = store_.find(s)) return i;
    if (auto i = store_.find(s.toUpper())) return i;
    return std::nullopt;
}

std::optional<Instrument> InstrumentMaster::by_id(InstrumentId id) { return store_.instrument(id); }

QString InstrumentMaster::underlying_of_root(const QString& root) {
    return symbology::root_underlying(root, [this](const QString& code) {
        const auto i = store_.find(code);
        return i && (i->kind == InstrumentKind::Stock || i->kind == InstrumentKind::Etf);
    });
}

int InstrumentMaster::repair_option_underlyings() {
    QVector<QPair<InstrumentId, InstrumentId>> changes;
    QHash<QString, InstrumentId> stocks;  // the stock each root names, looked up once per root
    // Only rows no chain wrote, held under the stock the old rule named (the store's query checks both).
    for (const auto& o : store_.options_for_root_repair(symbology::cash_settled_roots())) {
        QString root = o.option_root;
        if (root.isEmpty())
            if (auto occ = symbology::parse_occ(o.code)) root = occ->root;
        root = root.toUpper();
        auto it = stocks.constFind(root);
        if (it == stocks.constEnd()) {
            QString old = root;  // what ensure gave before C2
            while (!old.isEmpty() && old.back().isDigit()) old.chop(1);
            const QString code = underlying_of_root(root);
            InstrumentId id = 0;
            if (!code.isEmpty() && code.compare(old, Qt::CaseInsensitive) != 0)
                if (const auto u = store_.find(code); u && !u->is_option()) id = u->id;
            it = stocks.insert(root, id);
        }
        if (*it && *it != o.underlying) changes.push_back({o.id, *it});
    }
    store_.set_option_underlyings(changes);
    return int(changes.size());
}

InstrumentId InstrumentMaster::ensure(const Instrument& in) {
    Instrument x = in;
    if (x.is_option()) {
        x.exchange = "USOPT";
        if (x.underlying == 0) {
            // The underlying stock first (also for positions arriving before the stock is known).
            QString root = x.option_root;
            if (root.isEmpty())
                if (auto occ = symbology::parse_occ(x.code)) root = occ->root;
            // The shared root rule: a cash-settled root's index, a stock whose ticker ends in a digit (DEMO1), else an
            // adjusted class's stock (AAPL1 -> AAPL).
            QString und = underlying_of_root(root);
            std::optional<Instrument> u = und.isEmpty() ? std::nullopt : store_.find(und);
            // Never create a stock whose ticker ends in a digit: the rule would take it for a stock from then on (QRS12's
            // QRS1 would hold QRS's adjusted class). Such a root goes under the stock without its digits, as before C2,
            // until its own stock is stored and repair_option_underlyings moves it.
            if (!u && !und.isEmpty() && und.back().isDigit()) {
                while (!und.isEmpty() && und.back().isDigit()) und.chop(1);
                if (!und.isEmpty()) u = store_.find(und);
            }
            if (u) {
                x.underlying = u->id;
            } else if (!und.isEmpty()) {
                Instrument st;
                st.code = und;
                st.synthetic = x.synthetic;
                x.underlying = store_.upsert_instrument(st);
            }
        }
    }
    return store_.upsert_instrument(x);
}

QVector<Instrument> InstrumentMaster::upsert_chain(const Instrument& underlying, const QDate& expiry, const QString& provider,
                                                   const QString& feed, const QString& root, const QVector<ChainContract>& contracts,
                                                   Millis fetched_at) {
    Instrument und = underlying;
    und.id = und.id ? und.id : ensure(und);
    if (!und.id) return {};
    QVector<store::ChainContractRow> rows;
    rows.reserve(contracts.size());
    for (const auto& c : contracts) {
        store::ChainContractRow r;
        r.instrument = c.instrument;
        r.instrument.id = 0;
        r.instrument.synthetic = r.instrument.synthetic || und.synthetic;
        if (r.instrument.option_root.isEmpty()) r.instrument.option_root = root;
        r.open_interest = c.open_interest;
        r.oi_date = c.oi_date;
        rows.push_back(r);
    }
    return store_.upsert_chain(store::ChainKey{provider, feed, und.id, expiry, root}, rows, fetched_at);
}

void InstrumentMaster::search(const QString& query, int limit, const QString& kind_filter,
                              std::function<void(QVector<Instrument>, bool)> done) {
    QPointer<InstrumentMaster> self(this);
    store::SearchFilter f{kind_filter};
    auto* store = &store_;
    auto* provider = provider_;
    (void)QtConcurrent::run([self, query, limit, f, store, provider, done] {
        auto local = store->search(query, limit, f);
        const bool want_remote = provider && provider->available() && local.size() < 5 && query.trimmed().size() >= 2 &&
                                 !query.contains('*') && !query.contains('?');
        QMetaObject::invokeMethod(qApp, [self, local, done, want_remote] {
            if (self) done(local, !want_remote);
        });
        if (!want_remote) return;
        provider->search(query.trimmed(), limit, [self, local, done, store, f, limit](QVector<Instrument> remote) {
            QVector<Instrument> merged = local;
            for (auto r : remote) {
                if (!f.kind.isEmpty() && kind_name(r.kind) != f.kind.toLower()) continue;
                r.id = store->upsert_instrument(r);
                if (std::none_of(merged.begin(), merged.end(), [&](const Instrument& x) { return x.id == r.id; })) merged.push_back(r);
                if (merged.size() >= limit) break;
            }
            QMetaObject::invokeMethod(qApp, [self, merged, done] {
                if (self) done(merged, true);
            });
        });
    });
}

void InstrumentMaster::refresh_master() {
    if (!provider_ || !provider_->available() || fetching_ || store_.negative_has("master_fresh")) return;
    fetching_ = true;
    QPointer<InstrumentMaster> self(this);
    auto* store = &store_;
    provider_->refresh_master([self, store](QVector<Instrument> list) {
        if (!list.isEmpty()) {
            store->upsert_instruments(list);  // one transaction
            store->negative_put("master_fresh", QDateTime::currentMSecsSinceEpoch() + 20LL * 3600000);  // daily
        }
        QMetaObject::invokeMethod(qApp, [self] {
            if (!self) return;
            self->fetching_ = false;
            Q_EMIT self->master_updated();
        });
    });
}

}  // namespace swa::market
