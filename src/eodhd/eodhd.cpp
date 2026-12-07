// SPDX-License-Identifier: Apache-2.0
#include "eodhd/eodhd.hpp"

#include <QDateTime>
#include <QDebug>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QThread>
#include <QThreadPool>
#include <QUrlQuery>
#include <QWebSocket>
#include <QtConcurrent/QtConcurrentRun>

#include <cmath>

#include "base/base.hpp"
#include "market/reconnect.hpp"
#include "store/stores.hpp"

namespace swa::eodhd {

double json_number(const QJsonValue& v) {
    if (v.isDouble()) return v.toDouble();
    if (v.isString()) {
        bool ok = false;
        const double d = v.toString().toDouble(&ok);
        return ok ? d : kNaN;
    }
    return kNaN;
}

// ================================================================ planner
RequestPlanner::RequestPlanner(hub::DataHub& hub, store::MarketStore& store, std::unique_ptr<HttpTransport> transport,
                               QString base_url, QObject* parent)
    : QObject(parent), hub_(hub), store_(store), base_(std::move(base_url)) {
    market::SchedulerRules rules;
    rules.rate_per_minute = 900;
    rules.burst = 30;
    rules.max_in_flight = 6;
    rules.max_retries = 3;
    rules.retry_base_ms = 1000;
    rules.default_pause_s = 60;
    sched_ = new market::RequestScheduler(std::move(transport), rules, nullptr, this);
    sched_->set_before_send([this](const market::RequestScheduler::Request& r) {
        store_.add_calls(today(), r.cost);  // counted as charged until /user reconciles (design §5.2)
    });
    sched_->set_response_hook([this](market::RequestScheduler::Request& r, const HttpResponse& resp) { return on_response(r, resp); });
    connect(sched_, &market::RequestScheduler::queue_changed, this, &RequestPlanner::publish_budget);
}

RequestPlanner::~RequestPlanner() = default;

void RequestPlanner::set_api_key(const QString& key) {
    base::add_secret(key);  // the key's value is masked in every log line from now on
    std::lock_guard lock(m_);
    key_ = key.trimmed();
    token_in_query_ = false;
}

bool RequestPlanner::has_key() const {
    std::lock_guard lock(m_);
    return !key_.isEmpty();
}

Capabilities RequestPlanner::capabilities() const {
    std::lock_guard lock(m_);
    return caps_;
}

void RequestPlanner::set_confirm_hook(std::function<void(int, const QString&, std::function<void(bool)>)> hook) {
    confirm_ = std::move(hook);
}

void RequestPlanner::set_rate_per_minute(int r) { sched_->set_rate_per_minute(r); }
int RequestPlanner::queued() const { return sched_->queued(); }
qint64 RequestPlanner::sent_requests() const { return sched_->sent(); }
void RequestPlanner::hold(bool on) { sched_->hold(on); }

QString RequestPlanner::today() const { return QDateTime::currentDateTimeUtc().date().toString(Qt::ISODate); }

qint64 RequestPlanner::remaining() const {
    return daily_limit_ + extra_limit_ - used_at_sync_ - store_.counted_calls(today());
}

hub::ApiBudget RequestPlanner::budget() const {
    hub::ApiBudget b;
    b.daily_limit = daily_limit_;
    b.extra = extra_limit_;
    b.used = used_at_sync_ + store_.counted_calls(today());
    b.remaining = remaining();
    b.reserve = static_cast<qint64>(daily_limit_ * reserve_percent_ / 100.0);
    b.queued = queued();
    b.exhausted = exhausted_;
    return b;
}

void RequestPlanner::publish_budget() { hub_.publish(hub::BudgetTopic{}, budget()); }

QUrl RequestPlanner::make_url(const QString& path, const QList<QPair<QString, QString>>& query, bool token_in_query) const {
    QUrl url(base_ + path);
    QUrlQuery q;
    for (const auto& [k, v] : query) q.addQueryItem(k, v);
    q.addQueryItem("fmt", "json");
    if (token_in_query) q.addQueryItem("api_token", key_);
    url.setQuery(q);
    return url;
}

void RequestPlanner::submit(ApiRequest r) {
    QMetaObject::invokeMethod(this, [this, r = std::move(r)]() mutable { queue(std::move(r)); }, Qt::QueuedConnection);
}

// Runs on the planner's thread.
void RequestPlanner::queue(ApiRequest r) {
    {
        std::lock_guard lock(m_);
        if (key_.isEmpty()) {
            HttpResponse resp;
            resp.status = 401;
            resp.error = "no EODHD API key configured";
            if (r.done) r.done(resp);
            return;
        }
    }
    QString k = r.dedupe;
    if (k.isEmpty()) {
        k = r.path;
        for (const auto& [a, b] : r.query) k += "&" + a + "=" + b;
    }
    // A request already queued or in flight is shared, whatever the rules below say now.
    if (!sched_->pending(k)) {
        if (exhausted_ && r.priority > Interactive) {
            HttpResponse resp;
            resp.status = 402;
            resp.error = "daily API limit exhausted; serving from the local store";
            if (r.done) r.done(resp);
            return;
        }
        if (r.cost > 100 && !r.confirmed && confirm_) {
            const QString what = r.path;
            confirm_(r.cost, what, [this, r](bool yes) mutable {
                if (!yes) {
                    HttpResponse resp;
                    resp.status = -1;
                    resp.error = "request declined by the user";
                    if (r.done) r.done(resp);
                    return;
                }
                r.confirmed = true;
                submit(std::move(r));
            });
            return;
        }
        const qint64 reserve = static_cast<qint64>(daily_limit_ * reserve_percent_ / 100.0);
        if (r.priority >= PanelRefresh && remaining() - r.cost < reserve) {
            HttpResponse resp;
            resp.status = -2;
            resp.error = "background request held back to keep the interactive reserve";
            if (r.done) r.done(resp);
            return;
        }
    }
    market::RequestScheduler::Request sr;
    sr.dedupe = k;
    sr.priority = r.priority;
    sr.cost = r.cost;
    sr.label = r.path;
    sr.build = [this, path = r.path, query = r.query](const market::RequestScheduler::Request& req) {
        HttpRequest h;
        std::lock_guard lock(m_);
        h.url = make_url(path, query, token_in_query_);
        if (!token_in_query_) h.headers.append({"Authorization", "Bearer " + key_.toUtf8()});
        qInfo().noquote() << "EODHD GET" << base::redact(h.url.toString()) << "cost" << req.cost << "priority" << req.priority;
        return h;
    };
    sched_->submit(std::move(sr), std::move(r.done));
}

market::RequestScheduler::Outcome RequestPlanner::on_response(market::RequestScheduler::Request& r, const HttpResponse& resp) {
    using O = market::RequestScheduler::Outcome;
    log_response(r.label, resp, resp.elapsed_ms);
    const QString what = r.label.section('/', 0, 0);
    switch (resp.status) {
        case 200: {
            bool first = false;
            {
                std::lock_guard lock(m_);
                first = !confirmed_.contains(what);
                confirmed_.insert(what);
            }
            if (first) Q_EMIT capability_confirmed(what);
            return O::Finish;
        }
        case 401: {
            bool retry = false;
            {
                std::lock_guard lock(m_);
                if (!token_in_query_ && r.attempts == 0) {
                    // Some accounts reject the Authorization header; retry once with api_token.
                    token_in_query_ = true;
                    r.attempts = 1;
                    retry = true;
                }
            }
            if (retry) return O::RetryNow;
            Q_EMIT unauthorized();
            return O::Finish;
        }
        case 402:
            exhausted_ = true;
            qWarning() << "EODHD daily limit exhausted (402)";
            return O::Finish;
        case 403:
            Q_EMIT capability_denied(what, r.label);
            return O::Finish;
        case 404:
            return O::Finish;
        case 422:
            qWarning() << "EODHD 422 (request error) for" << r.label;
            Q_ASSERT_X(false, "RequestPlanner", "EODHD rejected request parameters (422)");
            return O::Finish;
        default:
            return O::Default;  // 429 pause, network errors and 5xx retried with back-off
    }
}

// One line per answer: what was asked (without the key), the HTTP status, size and time, and for
// failures the network error or the start of EODHD's message, so a log shows why data is missing.
QString RequestPlanner::clip_body(const QByteArray& body, int keep) {
    // Never the whole answer: logs stay small however much data a request returns.
    int i = 0;
    while (i < body.size() && std::isspace(static_cast<unsigned char>(body[i]))) ++i;
    if (i < body.size() && body[i] == '[') {
        // The first `keep` elements of a JSON list, found by bracket depth (strings respected).
        QStringList shown;
        int depth = 0, start = -1;
        bool in_str = false, esc = false;
        for (int k = i + 1; k < body.size() && shown.size() < keep && k < i + 64 * 1024; ++k) {
            const char c = body[k];
            if (in_str) {
                if (esc) esc = false;
                else if (c == '\\') esc = true;
                else if (c == '"') in_str = false;
                continue;
            }
            if (c == '"') in_str = true;
            else if (c == '{' || c == '[') {
                if (depth++ == 0) start = k;
            } else if ((c == '}' || c == ']') && depth > 0 && --depth == 0 && start >= 0) {
                QString e = QString::fromUtf8(body.mid(start, k - start + 1)).simplified();
                if (e.size() > 160) e = e.left(157) + "...";
                shown << e;
            }
        }
        const qint64 records = body.count("},{") + (body.contains('{') ? 1 : 0);
        QString out = "[" + shown.join(", ") + (records > shown.size() ? ", ..." : "") + "]";
        if (records > shown.size()) out += QString(" [clipped: %1 records, %2 bytes]").arg(records).arg(body.size());
        return out;
    }
    QString out = QString::fromUtf8(body.left(200)).simplified();
    if (body.size() > 200) out += QString(" ... [clipped: %1 bytes]").arg(body.size());
    return out;
}

void RequestPlanner::log_response(const QString& path, const HttpResponse& resp, qint64 ms) {
    if (resp.status == 200) {
        // The account answer (/user) holds personal fields: its size only.
        const QString sample = path == "user" ? QString() : " " + base::redact(clip_body(resp.body));
        qInfo().noquote() << "EODHD answer 200 for" << path << "-" << resp.body.size() << "bytes in" << ms << "ms:" + sample;
        return;
    }
    QString why = resp.status == 0 ? "network error: " + (resp.error.isEmpty() ? QString("no reply") : resp.error)
                                   : "body: " + clip_body(resp.body);
    qWarning().noquote() << "EODHD answer" << resp.status << "for" << path << "in" << ms << "ms -" << base::redact(why);
}

void RequestPlanner::sync_user() {
    QMetaObject::invokeMethod(
        this,
        [this] {
            QString key;
            {
                std::lock_guard lock(m_);
                key = key_;
            }
            if (key.isEmpty()) return;
            HttpRequest h;
            {
                std::lock_guard lock(m_);
                h.url = make_url("user", {}, token_in_query_);
                if (!token_in_query_) h.headers.append({"Authorization", "Bearer " + key_.toUtf8()});
            }
            QElapsedTimer took;
            took.start();
            // Free (0 calls) and not rate limited: straight to the transport, even while held.
            sched_->transport().get(h, [this, took](HttpResponse resp) {
                log_response("user", resp, took.elapsed());
                if (resp.status == 401 && !token_in_query_) {
                    token_in_query_ = true;
                    sync_user();
                    return;
                }
                if (resp.status == 401) {
                    Q_EMIT unauthorized();
                    return;
                }
                if (resp.status != 200) return;
                const QJsonObject o = QJsonDocument::fromJson(resp.body).object();
                // Personal fields (name, e-mail) are never stored or logged.
                QJsonObject keep;
                for (const char* f : {"dailyRateLimit", "apiRequests", "extraLimit", "apiRequestsDate", "subscriptionType",
                                      "subscriptionMode", "availableDataFeeds"})
                    if (o.contains(f)) keep[f] = o[f];
                {
                    std::lock_guard lock(m_);
                    daily_limit_ = static_cast<qint64>(json_number(o["dailyRateLimit"]));
                    if (daily_limit_ <= 0) daily_limit_ = 100000;
                    const double extra = json_number(o["extraLimit"]);
                    extra_limit_ = std::isfinite(extra) ? static_cast<qint64>(extra) : 0;
                    const double used = json_number(o["apiRequests"]);
                    used_at_sync_ = std::isfinite(used) ? static_cast<qint64>(used) : 0;
                    caps_.known = true;
                    caps_.subscription = o["subscriptionType"].toString();
                    const auto feeds = o["availableDataFeeds"].toVariant().toStringList().join(' ').toLower();
                    caps_.feeds_known = !feeds.isEmpty();
                    if (caps_.feeds_known) {
                        caps_.intraday = feeds.contains("intraday") || feeds.contains("all world") || feeds.contains("all-in-one") ||
                                         feeds.contains("all in one");
                        // A hint only ("live" also names the delayed quotes every plan has); the
                        // WebSocket test decides.
                        caps_.websockets = feeds.contains("websocket") || caps_.intraday;
                    }
                    exhausted_ = used_at_sync_ >= daily_limit_ + extra_limit_;
                }
                store_.set_user_sync(today(), keep);
                publish_budget();
                Q_EMIT user_synced();
            });
        },
        Qt::QueuedConnection);
}

// ================================================================ client
int EodhdClient::max_range_days(SourceInterval iv) {
    switch (iv) {
        case SourceInterval::M1: return 120;
        case SourceInterval::M5: return 600;
        case SourceInterval::H1: return 7200;
        default: return 36500;
    }
}

namespace {
template <class T, class F>
void parse_async(const HttpResponse& resp, F parser, std::function<void(T, QString)> cb) {
    if (resp.status != 200) {
        const QString err = resp.error.isEmpty() ? QString("HTTP %1").arg(resp.status) : resp.error;
        cb(T{}, err);
        return;
    }
    const QByteArray body = resp.body;
    (void)QtConcurrent::run([body, parser, cb] {
        QString err;
        T out = parser(body, err);
        cb(std::move(out), err);
    });
}

Instrument instrument_from(const QJsonObject& o, const QString& exchange_fallback = {}) {
    Instrument i;
    i.code = o["Code"].toString();
    i.exchange = o["Exchange"].toString();
    if (i.exchange.isEmpty()) i.exchange = exchange_fallback;
    i.name = o["Name"].toString();
    i.type = o["Type"].toString();
    i.country = o["Country"].toString();
    i.currency = o["Currency"].toString();
    i.isin = o.contains("ISIN") ? o["ISIN"].toString() : o["Isin"].toString();
    return i;
}
}  // namespace

QVector<BarRec> parse_eod(const QByteArray& body, const std::function<Millis(const QDate&)>& date_to_t, QString* error) {
    QVector<BarRec> out;
    QJsonParseError pe;
    const auto doc = QJsonDocument::fromJson(body, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isArray()) {
        if (error) *error = "malformed EOD response";
        return out;
    }
    int rejected = 0;
    for (const auto& v : doc.array()) {
        const auto o = v.toObject();
        const QDate d = QDate::fromString(o["date"].toString(), Qt::ISODate);
        BarRec b;
        b.o = json_number(o["open"]);
        b.h = json_number(o["high"]);
        b.l = json_number(o["low"]);
        b.c = json_number(o["close"]);
        if (!d.isValid() || !std::isfinite(b.o) || !std::isfinite(b.h) || !std::isfinite(b.l) || !std::isfinite(b.c)) {
            ++rejected;  // never repaired (NTF §5.1)
            continue;
        }
        b.h = std::max({b.h, b.o, b.c, b.l});
        b.l = std::min({b.l, b.o, b.c, b.h});
        b.v = json_number(o["volume"]);
        b.adj_c = json_number(o["adjusted_close"]);
        b.t = date_to_t(d);
        b.t_end = b.t + 86400000LL;
        out.push_back(b);
    }
    if (rejected) qWarning() << "EOD: rejected" << rejected << "bars with non-finite OHLC";
    return out;
}

QVector<BarRec> parse_intraday(const QByteArray& body, SourceInterval iv, QString* error) {
    QVector<BarRec> out;
    QJsonParseError pe;
    const auto doc = QJsonDocument::fromJson(body, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isArray()) {
        if (error) *error = "malformed intraday response";
        return out;
    }
    const qint64 dur = qint64(source_minutes(iv)) * 60000;
    int rejected = 0;
    out.reserve(doc.array().size());
    for (const auto& v : doc.array()) {
        const auto o = v.toObject();
        BarRec b;
        const double ts = json_number(o["timestamp"]);
        b.o = json_number(o["open"]);
        b.h = json_number(o["high"]);
        b.l = json_number(o["low"]);
        b.c = json_number(o["close"]);
        // A slot in which nothing traded comes with every price null (common for thinly traded
        // shares): not an error, and worth keeping. It tells a quiet market from missing data, so it
        // is passed on as a no-trade entry without prices (design §6.4).
        if (o["open"].isNull() && o["high"].isNull() && o["low"].isNull() && o["close"].isNull()) {
            if (!std::isfinite(ts)) continue;
            BarRec q;
            q.t = static_cast<Millis>(ts) * 1000;
            q.t_end = q.t + dur;
            q.o = q.h = q.l = q.c = kNaN;
            q.status = kBarNoTrade;
            out.push_back(q);
            continue;
        }
        if (!std::isfinite(ts) || !std::isfinite(b.o) || !std::isfinite(b.h) || !std::isfinite(b.l) || !std::isfinite(b.c)) {
            ++rejected;
            continue;
        }
        b.h = std::max({b.h, b.o, b.c, b.l});
        b.l = std::min({b.l, b.o, b.c, b.h});
        b.t = static_cast<Millis>(ts) * 1000;
        b.t_end = b.t + dur;
        b.v = json_number(o["volume"]);
        out.push_back(b);
    }
    if (rejected) qWarning() << "intraday: rejected" << rejected << "bars with non-finite values";
    std::sort(out.begin(), out.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
    return out;
}

QVector<RealTimeQuote> parse_real_time(const QByteArray& body) {
    QVector<RealTimeQuote> out;
    const auto doc = QJsonDocument::fromJson(body);
    QJsonArray arr = doc.isArray() ? doc.array() : QJsonArray{doc.object()};
    for (const auto& v : arr) {
        const auto o = v.toObject();
        RealTimeQuote q;
        q.code = o["code"].toString();
        const double ts = json_number(o["timestamp"]);
        q.time = std::isfinite(ts) ? static_cast<Millis>(ts) * 1000 : 0;
        q.open = json_number(o["open"]);
        q.high = json_number(o["high"]);
        q.low = json_number(o["low"]);
        q.close = json_number(o["close"]);
        q.volume = json_number(o["volume"]);
        q.previous_close = json_number(o["previousClose"]);
        if (!q.code.isEmpty()) out.push_back(q);
    }
    return out;
}

void EodhdClient::eod(const QString& symbol, const QDate& from, const QDate& to, int priority,
                      std::function<Millis(const QDate&)> date_to_t, BarsCb cb) {
    ApiRequest r;
    r.path = "eod/" + symbol;
    r.query = {{"from", from.toString(Qt::ISODate)}, {"to", to.toString(Qt::ISODate)}, {"period", "d"}};
    r.cost = 1;
    r.priority = priority;
    r.done = [cb, date_to_t](const HttpResponse& resp) {
        if (resp.status != 200) {
            cb({}, resp.error.isEmpty() ? QString("HTTP %1").arg(resp.status) : resp.error, resp.status);
            return;
        }
        const QByteArray body = resp.body;
        (void)QtConcurrent::run([body, cb, date_to_t] {
            QString err;
            auto bars = parse_eod(body, date_to_t, &err);
            cb(std::move(bars), err, 200);
        });
    };
    p_.submit(std::move(r));
}

void EodhdClient::intraday(const QString& symbol, SourceInterval iv, qint64 from_s, qint64 to_s, int priority, BarsCb cb) {
    ApiRequest r;
    r.path = "intraday/" + symbol;
    r.query = {{"interval", source_name(iv)}, {"from", QString::number(from_s)}, {"to", QString::number(to_s)}};
    r.cost = 5;
    r.priority = priority;
    r.done = [cb, iv](const HttpResponse& resp) {
        if (resp.status != 200) {
            cb({}, resp.error.isEmpty() ? QString("HTTP %1").arg(resp.status) : resp.error, resp.status);
            return;
        }
        const QByteArray body = resp.body;
        (void)QtConcurrent::run([body, cb, iv] {
            QString err;
            auto bars = parse_intraday(body, iv, &err);
            cb(std::move(bars), err, 200);
        });
    };
    p_.submit(std::move(r));
}

void EodhdClient::real_time(const QStringList& symbols, int priority, std::function<void(QVector<RealTimeQuote>, QString)> cb) {
    if (symbols.isEmpty()) return;
    ApiRequest r;
    r.path = "real-time/" + symbols.front();
    if (symbols.size() > 1) r.query = {{"s", symbols.mid(1).join(',')}};
    r.cost = static_cast<int>(symbols.size());
    r.priority = priority;
    r.done = [cb](const HttpResponse& resp) {
        if (resp.status != 200) {
            cb({}, resp.error.isEmpty() ? QString("HTTP %1").arg(resp.status) : resp.error);
            return;
        }
        cb(parse_real_time(resp.body), {});
    };
    p_.submit(std::move(r));
}

void EodhdClient::real_time_us_bulk(int priority, std::function<void(QVector<RealTimeQuote>, QString)> cb) {
    ApiRequest r;
    r.path = "real-time/AAPL.US";  // the path symbol is a placeholder with ex=US
    r.query = {{"ex", "US"}};
    r.cost = kUsBulkCost;
    r.priority = priority;
    r.done = [cb](const HttpResponse& resp) {
        if (resp.status != 200) {
            cb({}, resp.error.isEmpty() ? QString("HTTP %1").arg(resp.status) : resp.error);
            return;
        }
        cb(parse_real_time(resp.body), {});
    };
    p_.submit(std::move(r));
}

void EodhdClient::search(const QString& query, int limit, std::function<void(QVector<Instrument>, QString)> cb) {
    ApiRequest r;
    r.path = "search/" + QString::fromUtf8(QUrl::toPercentEncoding(query));
    r.query = {{"limit", QString::number(limit)}};
    r.priority = Interactive;
    r.done = [cb](const HttpResponse& resp) {
        parse_async<QVector<Instrument>>(
            resp,
            [](const QByteArray& body, QString& err) {
                QVector<Instrument> out;
                const auto doc = QJsonDocument::fromJson(body);
                if (!doc.isArray()) err = "malformed search response";
                for (const auto& v : doc.array()) out.push_back(instrument_from(v.toObject()));
                return out;
            },
            cb);
    };
    p_.submit(std::move(r));
}

void EodhdClient::exchanges(std::function<void(QVector<ExchangeInfo>, QString)> cb) {
    ApiRequest r;
    r.path = "exchanges-list/";
    r.priority = Background;
    r.done = [cb](const HttpResponse& resp) {
        parse_async<QVector<ExchangeInfo>>(
            resp,
            [](const QByteArray& body, QString&) {
                QVector<ExchangeInfo> out;
                for (const auto& v : QJsonDocument::fromJson(body).array()) {
                    const auto o = v.toObject();
                    out.push_back({o["Code"].toString(), o["Name"].toString(), o["OperatingMIC"].toString(),
                                   o["Country"].toString(), o["Currency"].toString(), {}});
                }
                return out;
            },
            cb);
    };
    p_.submit(std::move(r));
}

void EodhdClient::exchange_symbols(const QString& exchange, std::function<void(QVector<Instrument>, QString)> cb) {
    ApiRequest r;
    r.path = "exchange-symbol-list/" + exchange;
    r.priority = Interactive;
    r.done = [cb, exchange](const HttpResponse& resp) {
        parse_async<QVector<Instrument>>(
            resp,
            [exchange](const QByteArray& body, QString& err) {
                QVector<Instrument> out;
                const auto doc = QJsonDocument::fromJson(body);
                if (!doc.isArray()) err = "malformed symbol list";
                for (const auto& v : doc.array()) {
                    auto i = instrument_from(v.toObject(), exchange);
                    // Listing exchanges inside a virtual exchange (e.g. US -> NASDAQ) keep the EODHD code.
                    i.exchange = exchange;
                    out.push_back(i);
                }
                return out;
            },
            cb);
    };
    p_.submit(std::move(r));
}

void EodhdClient::exchange_details(const QString& exchange, std::function<void(ExchangeHours, QJsonObject, QString)> cb) {
    ApiRequest r;
    r.path = "exchange-details/" + exchange;
    r.priority = Interactive;
    r.done = [cb](const HttpResponse& resp) {
        if (resp.status != 200) {
            cb({}, {}, QString("HTTP %1").arg(resp.status));
            return;
        }
        const QJsonObject o = QJsonDocument::fromJson(resp.body).object();
        ExchangeHours h;
        h.timezone = o["Timezone"].toString();
        const auto th = o["TradingHours"].toObject();
        h.open = th["Open"].toString();
        h.close = th["Close"].toString();
        h.pre_open = th["PreMarketOpen"].toString();
        h.post_close = th["PostMarketClose"].toString();
        h.working_days = th["WorkingDays"].toString().split(',', Qt::SkipEmptyParts);
        const auto hol = o["ExchangeHolidays"].toObject();
        for (const auto& v : hol) h.holidays << v.toObject()["Date"].toString();
        cb(h, o, {});
    };
    p_.submit(std::move(r));
}

QJsonObject EodhdClient::merge_exchange_calendar(const QJsonObject& v2, const QJsonObject& v1) {
    QJsonObject out;
    const bool have_v2 = v2.contains("TradingHours");
    out["source"] = have_v2 ? "v2" : "v1";
    out["Timezone"] = have_v2 && !v2["Timezone"].toString().isEmpty() ? v2["Timezone"] : v1["Timezone"];
    const QJsonObject th = (have_v2 ? v2 : v1)["TradingHours"].toObject();
    for (const char* k : {"Open", "Close", "WorkingDays", "PreMarketOpen", "PreMarketClose", "AfterHoursOpen", "AfterHoursClose",
                          "LunchBreakStart", "LunchBreakEnd"})
        if (th.contains(k)) out[k] = th[k];
    QSet<QString> holidays;
    QJsonObject early;
    // v2: keyed by date, Type Official | Bank | EarlyClose (with an EarlyClose time).
    const auto h2 = v2["ExchangeHolidays"].toObject();
    for (auto it = h2.begin(); it != h2.end(); ++it) {
        const auto o = it.value().toObject();
        if (o["Type"].toString().compare("EarlyClose", Qt::CaseInsensitive) == 0) {
            if (!o["EarlyClose"].toString().isEmpty()) early[it.key()] = o["EarlyClose"];
        } else {
            holidays.insert(it.key());
        }
    }
    // v1: indexed objects with a Date; early closes in ExchangeEarlyCloseDays.
    for (const auto& v : v1["ExchangeHolidays"].toObject()) holidays.insert(v.toObject()["Date"].toString());
    for (const auto& v : v1["ExchangeEarlyCloseDays"].toObject()) {
        const auto o = v.toObject();
        if (!o["Date"].toString().isEmpty() && !early.contains(o["Date"].toString())) early[o["Date"].toString()] = o["EarlyClose"];
    }
    holidays.remove(QString());
    QStringList hl(holidays.begin(), holidays.end());
    hl.sort();
    out["Holidays"] = QJsonArray::fromStringList(hl);
    out["EarlyCloses"] = early;
    return out;
}

void EodhdClient::exchange_calendar(const QString& exchange, const QDate& from, const QDate& to, std::function<void(QJsonObject, QString)> cb) {
    ApiRequest r2;
    r2.path = "v2/exchange-details/" + exchange;
    r2.priority = Background;
    r2.done = [this, exchange, from, to, cb](const HttpResponse& resp2) {
        // v2 exists only for some exchanges (404 otherwise); v1 is always asked for its holiday history.
        const QJsonObject v2 = resp2.status == 200 ? QJsonDocument::fromJson(resp2.body).object()["data"].toObject() : QJsonObject();
        ApiRequest r1;
        r1.path = "exchange-details/" + exchange;
        r1.query = {{"from", from.toString(Qt::ISODate)}, {"to", to.toString(Qt::ISODate)}};
        r1.priority = Background;
        r1.done = [v2, cb](const HttpResponse& resp1) {
            const QJsonObject v1 = resp1.status == 200 ? QJsonDocument::fromJson(resp1.body).object() : QJsonObject();
            if (v1.isEmpty() && v2.isEmpty()) {
                cb({}, QString("HTTP %1").arg(resp1.status));
                return;
            }
            cb(merge_exchange_calendar(v2, v1), {});
        };
        p_.submit(std::move(r1));
    };
    p_.submit(std::move(r2));
}

void EodhdClient::splits(const QString& symbol, std::function<void(QVector<SplitDto>, QString)> cb) {
    ApiRequest r;
    r.path = "splits/" + symbol;
    r.priority = Background;
    r.done = [cb](const HttpResponse& resp) {
        if (resp.status != 200) {
            cb({}, QString("HTTP %1").arg(resp.status));
            return;
        }
        QVector<SplitDto> out;
        for (const auto& v : QJsonDocument::fromJson(resp.body).array()) {
            const auto o = v.toObject();
            const auto parts = o["split"].toString().split('/');
            if (parts.size() != 2) continue;
            out.push_back({o["date"].toString(), parts[0].toDouble(), parts[1].toDouble()});
        }
        cb(out, {});
    };
    p_.submit(std::move(r));
}

void EodhdClient::dividends(const QString& symbol, std::function<void(QVector<DividendDto>, QString)> cb) {
    ApiRequest r;
    r.path = "div/" + symbol;
    r.priority = Background;
    r.done = [cb](const HttpResponse& resp) {
        if (resp.status != 200) {
            cb({}, QString("HTTP %1").arg(resp.status));
            return;
        }
        QVector<DividendDto> out;
        for (const auto& v : QJsonDocument::fromJson(resp.body).array()) {
            const auto o = v.toObject();
            DividendDto d;
            d.date = o["date"].toString();
            d.payment_date = o["paymentDate"].toString();
            d.currency = o["currency"].toString();
            d.value = json_number(o["value"]);
            d.unadjusted = json_number(o["unadjustedValue"]);
            out.push_back(d);
        }
        cb(out, {});
    };
    p_.submit(std::move(r));
}

void EodhdClient::id_mapping_isin(const QString& isin, std::function<void(QVector<Instrument>, QString)> cb) {
    ApiRequest r;
    r.path = "id-mapping";
    r.query = {{"filter[isin]", isin}};
    r.priority = Interactive;
    r.done = [cb, isin](const HttpResponse& resp) {
        if (resp.status != 200) {
            cb({}, QString("HTTP %1").arg(resp.status));
            return;
        }
        QVector<Instrument> out;
        const auto doc = QJsonDocument::fromJson(resp.body);
        const QJsonArray arr = doc.isArray() ? doc.array() : doc.object()["data"].toArray();
        for (const auto& v : arr) {
            const auto o = v.toObject();
            const QString sym = o["symbol"].toString();
            const int dot = sym.lastIndexOf('.');
            if (dot <= 0) continue;
            Instrument i;
            i.code = sym.left(dot);
            i.exchange = sym.mid(dot + 1);
            i.isin = o["isin"].toString(isin);
            i.figi = o["figi"].toString();
            i.cusip = o["cusip"].toString();
            out.push_back(i);
        }
        cb(out, {});
    };
    p_.submit(std::move(r));
}

// ================================================================ WebSockets
QString stream_name(Stream s) {
    switch (s) {
        case Stream::US: return "us";
        case Stream::USQuote: return "us-quote";
        case Stream::Forex: return "forex";
        case Stream::Crypto: return "crypto";
        case Stream::EU: return "eu";
    }
    return "us";
}

int ws_status_code(const QJsonObject& o) {
    if (o.contains("status_code")) return o["status_code"].toInt();
    if (o.contains("status") && o["status"].isDouble()) return o["status"].toInt();
    return -1;  // not a status message (price data)
}

struct WsManager::Conn {
    Stream stream;
    QThread* thread{nullptr};
    QObject* ctx{nullptr};  // lives in `thread`
    QWebSocket* ws{nullptr};
    QSet<QString> wanted;
    QSet<QString> subscribed;
    QHash<QString, WsSymbol> map;
    market::ReconnectPolicy policy;  // back-off and refusal (the stream refused the key: no reconnecting until clear_refusals())
    bool connected{false};
    bool closing{false};
    bool authorised{false};  // the stream accepted the key on this connection
    std::mutex seen_m;
    QHash<QString, qint64> seen;  // symbol -> last data time (ms)
};

QHash<QString, qint64> WsManager::last_seen() const {
    std::vector<std::shared_ptr<Conn>> all;
    {
        std::lock_guard lock(m_);
        for (const auto& [s, c] : conns_) all.push_back(c);
    }
    QHash<QString, qint64> out;
    for (const auto& c : all) {
        std::lock_guard lock(c->seen_m);
        for (auto it = c->seen.begin(); it != c->seen.end(); ++it) out[stream_name(c->stream) + ":" + it.key()] = it.value();
    }
    return out;
}

void WsManager::clear_refusals() {
    std::vector<std::shared_ptr<Conn>> all;
    {
        std::lock_guard lock(m_);
        for (auto& [s, c] : conns_) all.push_back(c);
    }
    for (auto& c : all) {
        if (!c->ctx) continue;
        QMetaObject::invokeMethod(
            c->ctx,
            [this, c] {
                c->policy.clear_refusal();
                if (!c->ws || c->closing || c->wanted.isEmpty() || c->ws->state() != QAbstractSocket::UnconnectedState) return;
                QString k;
                {
                    std::lock_guard lock(m_);
                    k = key_;
                }
                c->ws->open(QUrl(base_ + stream_name(c->stream) + "?api_token=" + k));
            },
            Qt::QueuedConnection);
    }
}

WsManager::WsManager(hub::DataHub& hub, QString base, QObject* parent) : QObject(parent), hub_(hub), base_(std::move(base)) {}

WsManager::~WsManager() { shutdown(); }

void WsManager::set_api_key(const QString& key) {
    base::add_secret(key);
    std::lock_guard lock(m_);
    key_ = key.trimmed();
}

void WsManager::shutdown() {
    std::map<Stream, std::shared_ptr<Conn>> all;
    {
        std::lock_guard lock(m_);
        all.swap(conns_);
    }
    for (auto& [s, c] : all) {
        c->closing = true;
        if (c->ctx) {
            QMetaObject::invokeMethod(
                c->ctx,
                [c] {
                    if (c->ws) c->ws->close();
                    delete c->ctx;
                    c->ctx = nullptr;
                    c->ws = nullptr;
                },
                Qt::BlockingQueuedConnection);
        }
        if (c->thread) {
            c->thread->quit();
            c->thread->wait(3000);
            delete c->thread;
        }
    }
}

void WsManager::set_subscriptions(const QVector<WsSymbol>& symbols) {
    std::map<Stream, QHash<QString, WsSymbol>> by;
    for (const auto& s : symbols) by[s.stream][s.ws_symbol] = s;
    std::lock_guard lock(m_);
    for (Stream st : {Stream::US, Stream::USQuote, Stream::Forex, Stream::Crypto, Stream::EU}) {
        auto& want = by[st];
        auto it = conns_.find(st);
        if (want.isEmpty() && it == conns_.end()) continue;
        if (it == conns_.end()) {
            auto c = std::make_shared<Conn>();
            c->stream = st;
            c->thread = new QThread();
            c->thread->setObjectName("ws-" + stream_name(st));
            c->ctx = new QObject();
            c->ctx->moveToThread(c->thread);
            c->thread->start();
            it = conns_.emplace(st, c).first;
        }
        auto c = it->second;
        QMetaObject::invokeMethod(
            c->ctx, [this, c, want] {
                c->map = want;
                c->wanted = QSet<QString>(want.keyBegin(), want.keyEnd());
                apply(c->stream);
            },
            Qt::QueuedConnection);
    }
}

// Runs on the connection's thread.
void WsManager::apply(Stream st) {
    std::shared_ptr<Conn> c;
    QString key;
    {
        std::lock_guard lock(m_);
        auto it = conns_.find(st);
        if (it == conns_.end()) return;
        c = it->second;
        key = key_;
    }
    if (c->wanted.isEmpty()) {
        if (c->ws && c->connected && !c->subscribed.isEmpty()) {
            c->ws->sendTextMessage(QString(R"({"action":"unsubscribe","symbols":"%1"})").arg(QStringList(c->subscribed.values()).join(',')));
            c->subscribed.clear();
        }
        return;
    }
    if (key.isEmpty() || c->policy.refused()) return;
    if (!c->ws) {
        c->ws = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, c->ctx);
        QObject::connect(c->ws, &QWebSocket::connected, c->ctx, [this, c] {
            c->connected = true;
            c->policy.on_connected();
            c->subscribed.clear();  // re-subscribe after every reconnect
            Q_EMIT status_changed(stream_name(c->stream), "live");
            apply(c->stream);
        });
        QObject::connect(c->ws, &QWebSocket::disconnected, c->ctx, [this, c] {
            c->connected = false;
            c->subscribed.clear();
            if (c->closing || c->policy.refused()) return;
            const int delay = c->policy.next_delay_ms();
            if (delay < 0) return;
            Q_EMIT status_changed(stream_name(c->stream), "connecting");
            QTimer::singleShot(delay, c->ctx, [this, c] {
                if (c->closing || c->policy.refused() || c->wanted.isEmpty()) return;
                QString k;
                {
                    std::lock_guard lock(m_);
                    k = key_;
                }
                c->ws->open(QUrl(base_ + stream_name(c->stream) + "?api_token=" + k));
            });
        });
        QObject::connect(c->ws, &QWebSocket::textMessageReceived, c->ctx, [this, c](const QString& msg) {
            const QJsonObject o = QJsonDocument::fromJson(msg.toUtf8()).object();
            if (const int code = ws_status_code(o); code >= 0) {
                qInfo() << "EODHD WS" << stream_name(c->stream) << code << o["message"].toString();
                if (code == 200) {
                    c->authorised = true;
                } else if (code >= 400) {
                    // The plan (or key) has no real-time streaming: stop, never retry.
                    c->policy.on_refused();
                    Q_EMIT status_changed(stream_name(c->stream), "unauthorized");
                    Q_EMIT refused(stream_name(c->stream), QString("%1 %2").arg(code).arg(o["message"].toString()).trimmed());
                    c->ws->close();
                }
                return;
            }
            const QString s = o["s"].toString();
            const auto it = c->map.find(s);
            if (it == c->map.end()) return;
            {
                std::lock_guard lock(c->seen_m);
                c->seen[s] = QDateTime::currentMSecsSinceEpoch();
            }
            const Millis t = static_cast<Millis>(json_number(o["t"]));
            switch (c->stream) {
                case Stream::US:
                case Stream::EU:
                case Stream::Crypto: {
                    hub::TradeEvent e;
                    e.instrument = it->instrument;
                    e.price = json_number(o["p"]);
                    e.size = c->stream == Stream::Crypto ? json_number(o["q"]) : json_number(o["v"]);
                    e.market_status = o["ms"].toString(c->stream == Stream::Crypto ? "open" : QString());
                    e.time = t > 0 ? t : QDateTime::currentMSecsSinceEpoch();
                    if (std::isfinite(e.price)) hub_.publish(hub::TradeTopic{e.instrument}, e);
                    break;
                }
                case Stream::USQuote: {
                    hub::QuoteEvent q;
                    q.instrument = it->instrument;
                    q.ask = json_number(o["ap"]);
                    q.ask_size = json_number(o["as"]);
                    q.bid = json_number(o["bp"]);
                    q.bid_size = json_number(o["bs"]);
                    q.time = t;
                    hub_.publish(hub::QuoteTopic{q.instrument}, q);
                    break;
                }
                case Stream::Forex: {
                    hub::FxRate r;
                    r.pair = it->fx_pair.isEmpty() ? s : it->fx_pair;
                    r.ask = json_number(o["a"]);
                    r.bid = json_number(o["b"]);
                    r.mid = (r.ask + r.bid) / 2.0;
                    r.time = t > 0 ? t : QDateTime::currentMSecsSinceEpoch();
                    r.source = "ws";
                    if (std::isfinite(r.mid)) hub_.publish(hub::FxTopic{r.pair}, r);
                    if (it->instrument) {
                        hub::TradeEvent e;
                        e.instrument = it->instrument;
                        e.price = r.mid;
                        e.time = r.time;
                        e.market_status = "open";
                        if (std::isfinite(e.price)) hub_.publish(hub::TradeTopic{e.instrument}, e);
                    }
                    break;
                }
            }
        });
        Q_EMIT status_changed(stream_name(c->stream), "connecting");
        qInfo().noquote() << "EODHD WS connect" << base::redact(base_ + stream_name(st) + "?api_token=" + key);
        c->ws->open(QUrl(base_ + stream_name(st) + "?api_token=" + key));
        return;
    }
    if (!c->connected) return;
    QStringList add, drop;
    for (const auto& s : c->wanted)
        if (!c->subscribed.contains(s)) add << s;
    for (const auto& s : c->subscribed)
        if (!c->wanted.contains(s)) drop << s;
    if (!drop.isEmpty()) c->ws->sendTextMessage(QString(R"({"action":"unsubscribe","symbols":"%1"})").arg(drop.join(',')));
    if (!add.isEmpty()) c->ws->sendTextMessage(QString(R"({"action":"subscribe","symbols":"%1"})").arg(add.join(',')));
    c->subscribed = c->wanted;
}

// ================================================================ WebSocket test
void probe_websocket(const QString& base, const QString& key, QObject* context, int timeout_ms,
                     std::function<void(WsProbeResult, QString)> done) {
    auto* ws = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, context);
    auto* timer = new QTimer(ws);
    timer->setSingleShot(true);
    auto decided = std::make_shared<bool>(false);
    auto connected = std::make_shared<bool>(false);
    auto finish = [ws, decided, done](WsProbeResult r, const QString& why) {
        if (*decided) return;
        *decided = true;
        QObject::disconnect(ws, nullptr, nullptr, nullptr);
        ws->abort();
        ws->deleteLater();
        done(r, why);
    };
    QObject::connect(ws, &QWebSocket::connected, ws, [connected] { *connected = true; });
    QObject::connect(ws, &QWebSocket::textMessageReceived, ws, [finish](const QString& msg) {
        qInfo().noquote() << "EODHD WS test answer:" << base::redact(msg.left(200));
        const QJsonObject o = QJsonDocument::fromJson(msg.toUtf8()).object();
        // Accepted: {"status_code":200,"message":"Authorized"}. Refused keys get e.g.
        // {"status":403,"message":"Server error"} (note the other field name).
        const int code = ws_status_code(o);
        if (code == 200 || (code < 0 && o.contains("s"))) finish(WsProbeResult::Available, {});  // or data arriving
        else if (code >= 400)
            finish(WsProbeResult::Refused, QString("the real-time stream refused the key (%1 %2)").arg(code).arg(o["message"].toString()).trimmed());
    });
    QObject::connect(ws, &QWebSocket::disconnected, ws, [finish, connected] {
        if (*connected) finish(WsProbeResult::Refused, "the real-time stream closed the connection without accepting the key");
    });
    QObject::connect(ws, &QWebSocket::errorOccurred, ws, [finish, connected, ws](QAbstractSocket::SocketError) {
        const QString e = base::redact(ws->errorString());
        if (e.contains("401") || e.contains("403") || e.contains("nauthori", Qt::CaseInsensitive) || e.contains("orbidden", Qt::CaseInsensitive))
            finish(WsProbeResult::Refused, "the real-time stream refused the key (" + e + ")");
        else if (!*connected)
            finish(WsProbeResult::Unknown, "the real-time stream could not be reached (" + e + ")");
    });
    QObject::connect(timer, &QTimer::timeout, ws, [finish, connected] {
        finish(WsProbeResult::Unknown, *connected ? "the real-time stream did not answer" : "the real-time stream could not be reached in time");
    });
    timer->start(timeout_ms);
    ws->open(QUrl(base + "us?api_token=" + key));
}

// ================================================================ allocator
SubscriptionAllocator::SubscriptionAllocator(hub::DataHub& hub, QObject* parent) : QObject(parent), hub_(hub) {}

void SubscriptionAllocator::set_websockets_enabled(bool on) { ws_enabled_ = on; }

bool SubscriptionAllocator::ws_mapping(const Demand& d, WsSymbol& out, bool eu_streams) {
    out.instrument = d.instrument;
    if (d.kind == "fx") {
        out.stream = Stream::Forex;
        out.ws_symbol = d.symbol;
        out.fx_pair = d.symbol;
        out.instrument = 0;
        return true;
    }
    const int dot = d.symbol.lastIndexOf('.');
    if (dot <= 0) return false;
    const QString code = d.symbol.left(dot), exch = d.symbol.mid(dot + 1).toUpper();
    if (exch == "US") {
        out.stream = Stream::US;
        out.ws_symbol = code;
        return true;
    }
    if (exch == "CC") {
        out.stream = Stream::Crypto;
        out.ws_symbol = code;
        return true;
    }
    if (exch == "FOREX") {
        out.stream = Stream::Forex;
        out.ws_symbol = code;
        out.fx_pair = code;
        return true;
    }
    static const QSet<QString> eu = {"LSE", "XETRA", "F", "PA", "AS", "BR", "MC", "MI", "SW", "VI", "LS", "IR", "CO", "ST", "HE", "OL"};
    if (eu_streams && eu.contains(exch)) {
        out.stream = Stream::EU;
        out.ws_symbol = d.symbol;
        return true;
    }
    return false;
}

void SubscriptionAllocator::update(const QVector<Demand>& demands) {
    QVector<Demand> sorted = demands;
    std::stable_sort(sorted.begin(), sorted.end(), [](const Demand& a, const Demand& b) { return a.priority < b.priority; });
    QVector<WsSymbol> live;
    QVector<Demand> delayed;
    QSet<QString> used;
    for (const auto& d : sorted) {
        WsSymbol w;
        bool silent = false;
        if (ws_enabled_ && ws_mapping(d, w, false)) {
            const QString slot = stream_name(w.stream) + ":" + w.ws_symbol;
            silent = excluded_.contains(slot);
        }
        if (ws_enabled_ && !silent && ws_mapping(d, w, false)) {
            const QString slot = stream_name(w.stream) + ":" + w.ws_symbol;
            if (used.contains(slot)) {
                for (auto& x : live)
                    if (x.stream == w.stream && x.ws_symbol == w.ws_symbol && !x.instrument) x.instrument = w.instrument;
                continue;
            }
            if (used.size() < slots_) {
                used.insert(slot);
                live.push_back(w);
                if (d.instrument) hub_.publish(hub::FeedStatusTopic{d.instrument}, hub::FeedStatus{d.instrument, "live", {}, 0});
                continue;
            }
        }
        delayed.push_back(d);
        if (d.instrument)
            hub_.publish(hub::FeedStatusTopic{d.instrument},
                         hub::FeedStatus{d.instrument, "delayed",
                                         silent        ? "the real-time stream delivers nothing for this symbol"
                                         : ws_enabled_ ? "no live slot or stream"
                                                       : "live streams unavailable",
                                         15});
    }
    live_ = live;
    delayed_ = delayed;
    Q_EMIT allocation_changed();
}

}  // namespace swa::eodhd
