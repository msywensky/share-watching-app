// SPDX-License-Identifier: Apache-2.0
// Alpaca REST: configuration, error mapping, the pager and the response parsers. The bars parser
// grew out of the removed gap filler's Alpaca source (kept in Phase 1): the bar length now follows
// the requested resolution, daily timestamps map through MarketCalendar::daily_bar_time, and the
// in-progress bar is kept (HistoryService marks it provisional).
#include "alpaca/alpaca.hpp"
#include "market/sip.hpp"

#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimeZone>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>

#include "market/msgpack.hpp"

namespace swa::alpaca {
namespace {

double num(const QJsonValue& v) {
    if (v.isDouble()) return v.toDouble();
    if (v.isString()) {
        bool ok = false;
        const double d = v.toString().toDouble(&ok);
        return ok ? d : kNaN;
    }
    return kNaN;
}

Millis when(const QJsonValue& v) { return market::msgpack::rfc3339_millis(v.toString().toUtf8()); }

bool sane(const BarRec& b) {
    return b.t > 0 && std::isfinite(b.o) && std::isfinite(b.h) && std::isfinite(b.l) && std::isfinite(b.c) && b.h >= b.l &&
           b.o > 0 && b.c > 0;
}

QString body_message(const QByteArray& body) {
    const auto doc = QJsonDocument::fromJson(body);
    if (doc.isObject())
        for (const char* k : {"message", "msg", "error"})
            if (doc.object().value(k).isString()) return doc.object().value(k).toString();
    return QString::fromUtf8(body.left(200)).simplified();
}

int hhmm(const QString& s) {  // "09:30" or "0930"
    QString x = s;
    x.remove(':');
    if (x.size() != 4) return -1;
    bool ok1 = false, ok2 = false;
    const int h = x.left(2).toInt(&ok1), m = x.mid(2).toInt(&ok2);
    return ok1 && ok2 ? h * 60 + m : -1;
}

}  // namespace

// ================================================================ config
QStringList Config::feeds_for_plan(const QString& plan) {
    if (plan == "algo_trader_plus") return {"sip", "iex"};
    return {"iex"};
}

QString Config::effective_feed() const {
    const QStringList allowed = feeds_for_plan(plan);
    return allowed.contains(feed) ? feed : allowed.front();
}

int Config::stock_symbol_capacity() const { return plan == "algo_trader_plus" ? -1 : 30; }

bool Config::paper() const {
    if (environment == "paper") return true;
    if (environment == "live") return false;
    return key_id.startsWith("PK", Qt::CaseInsensitive);
}

QString Config::trading_host() const {
    if (!trading_host_override.isEmpty()) return trading_host_override;
    return paper() ? "https://paper-api.alpaca.markets" : "https://api.alpaca.markets";
}

market::SchedulerRules Config::scheduler_rules() const {
    market::SchedulerRules r;
    r.rate_per_minute = std::max(10, rate_per_minute);
    r.burst = std::max(5.0, r.rate_per_minute / 10.0);
    r.max_in_flight = 6;
    // A stalled or failed request is retried twice, 100 ms apart (a fixed wait, not back-off).
    r.max_retries = 2;
    r.retry_base_ms = 100;
    r.retry_exponential = false;
    r.default_pause_s = 60;
    r.interactive_reserve = 0.2;
    return r;
}

QList<QPair<QByteArray, QByteArray>> Config::auth_headers() const {
    return {{"APCA-API-KEY-ID", key_id.toUtf8()}, {"APCA-API-SECRET-KEY", secret.toUtf8()}};
}

Config config_from(const QHash<QString, QVariant>& v) {
    Config c;
    c.key_id = v.value("key_id").toString().trimmed();
    c.secret = v.value("secret").toString().trimmed();
    c.plan = v.value("plan", "basic").toString();
    c.feed = v.value("feed", "sip").toString();
    c.rate_per_minute = v.value("rate_limit", 200).toInt();
    c.environment = v.value("environment", "auto").toString();
    return c;
}

// ================================================================ errors
market::FetchError map_http(int status, const QByteArray& body, QString* message) {
    using market::FetchError;
    const QString msg = status == 0 ? QString("no connection") : body_message(body);
    if (message) *message = status ? QString("HTTP %1: %2").arg(status).arg(msg.left(160)) : msg;
    if (status >= 200 && status < 300) return FetchError::None;
    switch (status) {
    case 0: return FetchError::Disconnected;
    case 401: return FetchError::Auth;
    case 403: return FetchError::NotEntitled;
    case 429: return FetchError::Pacing;
    case 422:
        qWarning().noquote() << "Alpaca rejected the request parameters (a bug in the request):" << msg;
        return FetchError::Other;
    case 400:
    case 404:
        if (msg.contains("symbol", Qt::CaseInsensitive) || msg.contains("not found", Qt::CaseInsensitive))
            return FetchError::UnknownSymbol;
        return FetchError::Other;
    default: return FetchError::Other;
    }
}

market::FetchError map_stream_error(int code) {
    using market::FetchError;
    switch (code) {
    case 402: return FetchError::Auth;
    case 409: return FetchError::NotEntitled;
    case 405:
    case 406: return FetchError::Pacing;
    case 407: return FetchError::Disconnected;
    default: return FetchError::Other;
    }
}

// ================================================================ pager
const PageSpec& page_spec(Endpoint e) {
    static const PageSpec bars{"/v2/stocks/bars", false, "page_token", "next_page_token", "limit", 10000};
    static const PageSpec snaps{"/v2/stocks/snapshots", false, {}, {}, {}, 0};
    static const PageSpec ca{"/v1/corporate-actions", false, "page_token", "next_page_token", "limit", 1000};
    static const PageSpec assets{"/v2/assets", true, {}, {}, {}, 0};
    static const PageSpec cal{"/v2/calendar", true, {}, {}, {}, 0};
    static const PageSpec contracts{"/v2/options/contracts", true, "page_token", "next_page_token", "limit", 10000};
    static const PageSpec osnaps{"/v1beta1/options/snapshots", false, "page_token", "next_page_token", "limit", 1000};
    switch (e) {
    case Endpoint::Bars: return bars;
    case Endpoint::Snapshots: return snaps;
    case Endpoint::CorporateActions: return ca;
    case Endpoint::Assets: return assets;
    case Endpoint::Calendar: return cal;
    case Endpoint::OptionContracts: return contracts;
    case Endpoint::OptionSnapshots: return osnaps;
    }
    return bars;
}

QUrl Pager::url(Endpoint e, const QUrlQuery& q, const QString& page_token) const {
    const PageSpec& spec = page_spec(e);
    QUrl u((spec.trading_host ? cfg_.trading_host() : cfg_.data_host) + spec.path);
    QUrlQuery query = q;
    if (spec.paged()) {
        if (!spec.limit_param.isEmpty() && !query.hasQueryItem(spec.limit_param))
            query.addQueryItem(spec.limit_param, QString::number(spec.max_limit));
        if (!page_token.isEmpty()) query.addQueryItem(spec.token_param, page_token);
    }
    u.setQuery(query);
    return u;
}

void Pager::run(Endpoint e, QUrlQuery query, int priority, const QString& label, OnPage on_page, Done done) {
    page(e, std::move(query), priority, label, {}, 0, std::make_shared<OnPage>(std::move(on_page)), std::make_shared<Done>(std::move(done)));
}

void Pager::page(Endpoint e, QUrlQuery query, int priority, QString label, QString token, int n, std::shared_ptr<OnPage> on_page,
                 std::shared_ptr<Done> done) {
    market::RequestScheduler::Request r;
    const QUrl u = url(e, query, token);
    r.dedupe = u.toString();
    r.priority = priority;
    r.label = label + (n ? QString(" (page %1)").arg(n + 1) : QString());
    const Config* cfg = &cfg_;
    r.build = [u, cfg](const market::RequestScheduler::Request&) {
        market::HttpRequest h;
        h.url = u;
        h.timeout_ms = kRequestTimeoutMs;  // a stalled request fails in 20 s and is retried (scheduler_rules)
        h.headers = cfg->auth_headers();  // built at dispatch time: credentials are current
        return h;
    };
    const bool paged = page_spec(e).paged();
    scheduler_.submit(std::move(r), [this, e, query, priority, label, n, on_page, done, paged](const market::HttpResponse& resp) {
        if (resp.status != 200) {
            (*done)(resp, n);
            return;
        }
        // Parse on the thread pool; the next page is requested from there (submit is thread-safe).
        (void)QtConcurrent::run([this, e, query, priority, label, n, on_page, done, paged, resp] {
            const QString next = (*on_page)(resp.body);
            if (paged && !next.isEmpty() && n < 10000) page(e, query, priority, label, next, n + 1, on_page, done);
            else (*done)(resp, n + 1);
        });
    });
}

// ================================================================ parsers
QString timeframe(SourceInterval iv) {
    switch (iv) {
    case SourceInterval::M1: return "1Min";
    case SourceInterval::M5: return "5Min";
    case SourceInterval::H1: return "1Hour";
    case SourceInterval::D1: return "1Day";
    }
    return "1Day";
}

BarsPage parse_bars(const QByteArray& body, SourceInterval iv, const std::function<Millis(const QDate&)>& daily_time) {
    BarsPage p;
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return p;
    p.ok = true;
    const auto o = doc.object();
    const qint64 len = qint64(source_minutes(iv)) * 60000;
    // Multi-symbol shape: {"bars": {"AAPL": [...], ...}}; single-symbol shape: {"bars": [...], "symbol": "AAPL"}.
    QHash<QString, QJsonArray> per;
    const auto bars = o.value("bars");
    if (bars.isObject()) {
        const auto bo = bars.toObject();
        for (auto it = bo.begin(); it != bo.end(); ++it) per.insert(it.key(), it.value().toArray());
    } else if (bars.isArray()) {
        per.insert(o.value("symbol").toString(), bars.toArray());
    }
    for (auto it = per.begin(); it != per.end(); ++it) {
        QVector<BarRec> out;
        out.reserve(it.value().size());
        for (const auto& bv : it.value()) {
            const auto b = bv.toObject();
            BarRec r;
            r.t = when(b.value("t"));
            r.o = num(b.value("o"));
            r.h = num(b.value("h"));
            r.l = num(b.value("l"));
            r.c = num(b.value("c"));
            r.v = num(b.value("v"));
            if (iv == SourceInterval::D1) {
                // Alpaca stamps daily bars at midnight New York time, which is the same UTC date.
                const QDate d = QDateTime::fromMSecsSinceEpoch(r.t, QTimeZone::UTC).date();
                r.t = daily_time ? daily_time(d) : r.t;
                r.t_end = r.t + 86400000LL;
            } else {
                r.t_end = r.t + len;
            }
            if (sane(r)) out.push_back(r);
        }
        std::sort(out.begin(), out.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
        out.erase(std::unique(out.begin(), out.end(), [](const BarRec& a, const BarRec& b) { return a.t == b.t; }), out.end());
        p.bars[it.key()] += out;
    }
    p.next_page = o.value("next_page_token").toString();
    return p;
}

QVector<Snapshot> parse_snapshots(const QByteArray& body) {
    QVector<Snapshot> out;
    const auto doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) return out;
    auto o = doc.object();
    if (o.value("snapshots").isObject()) o = o.value("snapshots").toObject();  // tolerate a wrapped shape
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (!it.value().isObject()) continue;
        const auto s = it.value().toObject();
        Snapshot x;
        x.symbol = it.key();
        const auto t = s.value("latestTrade").toObject();
        QStringList conds;
        for (const auto& c : t.value("c").toArray()) conds << c.toString();
        const QString tape = t.value("z").toString();
        x.last_updates = market::sip_trade_flags(tape.isEmpty() ? QChar() : tape.at(0), conds);
        x.last_time = when(t.value("t"));
        if (x.last_updates & hub::TradeUpdatesLast) {
            x.last = num(t.value("p"));
            x.last_size = num(t.value("s"));
        } else {  // e.g. an odd lot: the latest minute bar's close is the last that counts
            // The time goes with the price: an official close ('M') stamped 20:00:00.004 is past the after-hours
            // session, and its time would hide the Post tag behind a price from 19:59.
            const auto m = s.value("minuteBar").toObject();
            x.last = num(m.value("c"));
            if (std::isfinite(x.last) && when(m.value("t")) > 0) x.last_time = when(m.value("t"));
            if (!std::isfinite(x.last)) x.last = num(s.value("dailyBar").toObject().value("c"));
        }
        const auto q = s.value("latestQuote").toObject();
        x.bid = num(q.value("bp"));
        x.ask = num(q.value("ap"));
        x.bid_size = num(q.value("bs"));
        x.ask_size = num(q.value("as"));
        x.quote_time = when(q.value("t"));
        if (x.bid == 0) x.bid = kNaN;  // 0 = no active bid / ask
        if (x.ask == 0) x.ask = kNaN;
        const auto d = s.value("dailyBar").toObject();
        x.open = num(d.value("o"));
        x.high = num(d.value("h"));
        x.low = num(d.value("l"));
        x.close = num(d.value("c"));
        x.volume = num(d.value("v"));
        x.day_time = when(d.value("t"));
        x.previous_close = num(s.value("prevDailyBar").toObject().value("c"));
        out.push_back(x);
    }
    return out;
}

bool OptionContractInfo::adjusted() const {
    const auto& in = contract.instrument;
    return !in.option_root.isEmpty() && in.option_root.back().isDigit();
}

bool OptionContractInfo::standard() const {
    const auto& in = contract.instrument;
    return !adjusted() && std::abs(in.multiplier - 100) < 1e-9 && (!std::isfinite(size) || std::abs(size - 100) < 1e-9);
}

// One contract record, from the list or from the single-contract endpoint, which return the same fields.
static bool option_from_json(const QJsonObject& c, OptionContractInfo& x) {
        auto& in = x.contract.instrument;
        in.code = c.value("symbol").toString().trimmed().toUpper();
        in.kind = InstrumentKind::Option;
        in.exchange = "USOPT";
        in.name = c.value("name").toString();
        in.expiry = QDate::fromString(c.value("expiration_date").toString(), Qt::ISODate);
        in.strike = num(c.value("strike_price"));
        const QString type = c.value("type").toString();
        in.right = type == "call" ? QChar('C') : type == "put" ? QChar('P') : QChar();
        in.multiplier = num(c.value("multiplier"));
        if (!std::isfinite(in.multiplier) || in.multiplier <= 0) in.multiplier = 100;
        in.option_root = c.value("root_symbol").toString().trimmed().toUpper();
        x.size = num(c.value("size"));
        x.asset_id = c.value("id").toString();
        x.underlying = c.value("underlying_symbol").toString();
        x.tradable = c.value("tradable").toBool();
        x.status = c.value("status").toString();
        x.penny = c.value("ppind").toBool();
        if (in.option_root.isEmpty())  // the root is the OCC symbol before its 15-character tail
            in.option_root = in.code.size() > 15 ? in.code.left(in.code.size() - 15) : QString();
        x.contract.open_interest = num(c.value("open_interest"));
        x.contract.oi_date = QDate::fromString(c.value("open_interest_date").toString(), Qt::ISODate);
        return !(in.code.isEmpty() || !in.expiry.isValid() || !std::isfinite(in.strike) || in.right.isNull());
}

OptionContractsPage parse_option_contracts(const QByteArray& body) {
    OptionContractsPage p;
    const auto doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) return p;
    const auto o = doc.object();
    p.ok = o.value("option_contracts").isArray();
    for (const auto& v : o.value("option_contracts").toArray()) {
        OptionContractInfo x;
        if (option_from_json(v.toObject(), x)) p.contracts.push_back(x);
    }
    p.next_page = o.value("next_page_token").toString();
    return p;
}

OptionContractInfo parse_option_contract(const QByteArray& body, bool* ok) {
    OptionContractInfo x;
    const auto doc = QJsonDocument::fromJson(body);
    const bool good = doc.isObject() && option_from_json(doc.object(), x);
    if (ok) *ok = good;
    return x;
}

QJsonObject option_contract_detail(const OptionContractInfo& c) {
    QJsonObject d{{"status", c.status},
                  {"expiry", c.contract.instrument.expiry.toString(Qt::ISODate)},
                  {"multiplier", c.contract.instrument.multiplier},
                  {"penny", c.penny},
                  {"adjusted", c.adjusted()},
                  {"exchange", "USOPT"}};
    if (std::isfinite(c.size)) d.insert("size", c.size);
    return d;
}

OptionSnapshotsPage parse_option_snapshots(const QByteArray& body) {
    OptionSnapshotsPage p;
    const auto doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) return p;
    const auto root = doc.object();
    p.ok = root.value("snapshots").isObject();
    const auto o = root.value("snapshots").toObject();
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (!it.value().isObject()) continue;
        const auto s = it.value().toObject();
        OptionSnapshot x;
        x.symbol = it.key();
        const auto q = s.value("latestQuote").toObject();
        x.bid = num(q.value("bp"));
        x.ask = num(q.value("ap"));
        x.bid_size = num(q.value("bs"));
        x.ask_size = num(q.value("as"));
        x.quote_time = when(q.value("t"));
        if (x.bid == 0) x.bid = kNaN;  // 0 = no bid
        if (x.ask == 0) x.ask = kNaN;
        const auto t = s.value("latestTrade").toObject();
        x.last = num(t.value("p"));
        x.last_size = num(t.value("s"));
        x.last_time = when(t.value("t"));
        x.volume = num(s.value("dailyBar").toObject().value("v"));
        x.previous_close = num(s.value("prevDailyBar").toObject().value("c"));
        x.iv = num(s.value("impliedVolatility"));
        const auto g = s.value("greeks").toObject();
        x.delta = num(g.value("delta"));
        x.gamma = num(g.value("gamma"));
        x.theta = num(g.value("theta"));
        x.vega = num(g.value("vega"));
        p.snapshots.push_back(x);
    }
    p.next_page = root.value("next_page_token").toString();
    return p;
}

QVector<store::CalendarDay> parse_calendar(const QByteArray& body, const QDate& from, const QDate& to) {
    QVector<store::CalendarDay> out;
    const auto doc = QJsonDocument::fromJson(body);
    if (!doc.isArray()) return out;
    QHash<QDate, store::CalendarDay> open;
    for (const auto& v : doc.array()) {
        const auto o = v.toObject();
        store::CalendarDay d;
        d.date = QDate::fromString(o.value("date").toString(), Qt::ISODate);
        d.open_min = hhmm(o.value("open").toString());
        d.close_min = hhmm(o.value("close").toString());
        d.source = kId;
        if (d.date.isValid() && d.open_min >= 0 && d.close_min > d.open_min) open.insert(d.date, d);
    }
    if (open.isEmpty()) return out;
    // A weekday the response leaves out is a day the market is closed.
    for (QDate d = from; d.isValid() && d <= to; d = d.addDays(1)) {
        if (open.contains(d)) out.push_back(open.value(d));
        else if (d.dayOfWeek() <= 5) out.push_back(store::CalendarDay{d, -1, -1, kId});
    }
    return out;
}

QVector<Asset> parse_assets(const QByteArray& body) {
    QVector<Asset> out;
    const auto doc = QJsonDocument::fromJson(body);
    if (!doc.isArray()) return out;
    out.reserve(doc.array().size());
    for (const auto& v : doc.array()) {
        const auto o = v.toObject();
        if (o.value("class").toString("us_equity") != "us_equity") continue;
        if (o.value("status").toString("active") != "active") continue;
        Asset a;
        a.id = o.value("id").toString();
        a.symbol = o.value("symbol").toString();
        a.name = o.value("name").toString();
        a.exchange = o.value("exchange").toString();
        a.tradable = o.value("tradable").toBool();
        a.asset_class = o.value("class").toString();
        a.status = o.value("status").toString();
        if (!a.symbol.isEmpty() && !a.symbol.contains('/')) out.push_back(a);
    }
    return out;
}

bool parse_asset(const QByteArray& body, Asset& out) {
    const auto doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) return false;
    const auto o = doc.object();
    out = Asset{};
    out.id = o.value("id").toString();
    out.symbol = o.value("symbol").toString();
    out.name = o.value("name").toString();
    out.exchange = o.value("exchange").toString();
    out.asset_class = o.value("class").toString();
    out.status = o.value("status").toString();
    out.tradable = o.value("tradable").toBool();
    return !out.id.isEmpty() && !out.symbol.isEmpty();
}

SplitsPage parse_splits(const QByteArray& body, const QString& symbol) {
    SplitsPage p;
    const auto doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) return p;
    p.ok = true;
    const auto ca = doc.object().value("corporate_actions").toObject();
    for (const char* kind : {"forward_splits", "reverse_splits"})
        for (const auto& v : ca.value(kind).toArray()) {
            const auto o = v.toObject();
            if (!symbol.isEmpty() && o.value("symbol").toString().compare(symbol, Qt::CaseInsensitive) != 0) continue;
            const double nr = num(o.value("new_rate")), orr = num(o.value("old_rate"));
            if (!(nr > 0) || !(orr > 0)) continue;
            p.factor *= nr / orr;
            ++p.count;
        }
    p.next_page = doc.object().value("next_page_token").toString();
    return p;
}

}  // namespace swa::alpaca
