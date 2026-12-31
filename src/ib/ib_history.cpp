// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_history.hpp"

#include <QDataStream>
#include <QDateTime>
#include <QDebug>
#include <QMetaObject>
#include <QTimeZone>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <utility>

#include "ibproto/ib_errors.hpp"
#include "store/stores.hpp"

namespace swa::ib {

using market::FetchError;
using market::FetchResult;

namespace {

constexpr qint64 kDayMs = 86400000LL;

// The body of a 200 answer to a historical request: the bars as IB sent them.
QByteArray pack_bars(const QList<ibproto::HistoricalBar>& bars) {
    QByteArray out;
    QDataStream ds(&out, QIODevice::WriteOnly);
    ds << qint32(bars.size());
    for (const auto& b : bars) ds << b.time << b.open << b.high << b.low << b.close << b.volume;
    return out;
}

QList<ibproto::HistoricalBar> unpack_bars(const QByteArray& body) {
    QList<ibproto::HistoricalBar> out;
    QDataStream ds(body);
    qint32 n = 0;
    ds >> n;
    for (qint32 i = 0; i < n && ds.status() == QDataStream::Ok; ++i) {
        ibproto::HistoricalBar b;
        ds >> b.time >> b.open >> b.high >> b.low >> b.close >> b.volume;
        if (ds.status() == QDataStream::Ok) out.push_back(b);
    }
    return out;
}

QString url_key(const QString& key) {
    return "ib:" + QString::fromLatin1(key.toUtf8().toHex());
}

}  // namespace

// ================================================================ transport
IbTransport::IbTransport(IbClient& client, QObject* context, int timeout_ms)
    : client_(client), context_(context), timeout_ms_(timeout_ms) {}

market::HttpResponse IbTransport::status(int code, const QByteArray& body) {
    market::HttpResponse r;
    r.status = code;
    r.body = body;
    if (code == 0) r.error = QString::fromUtf8(body);
    return r;
}

QUrl IbTransport::prepare(const QString& key, Sender send, Canceller cancel) {
    const QString u = url_key(key);
    std::lock_guard l(m_);
    jobs_.insert(u, Job{std::move(send), std::move(cancel)});
    return QUrl(u);
}

void IbTransport::forget(const QString& key) {
    std::lock_guard l(m_);
    jobs_.remove(url_key(key));
}

void IbTransport::get(const market::HttpRequest& request, std::function<void(market::HttpResponse)> done) {
    Job job;
    quint64 token = 0;
    {
        std::lock_guard l(m_);
        const QString u = request.url.toString();
        if (!jobs_.contains(u)) {
            QMetaObject::invokeMethod(context_.data(), [done] { done(status(400, "no IB request prepared for this key")); },
                                      Qt::QueuedConnection);
            return;
        }
        job = jobs_.value(u);
        token = ++next_token_;
        pending_.insert(token, Pending{std::move(done), job.cancel, -1});
    }
    client_.post(
        [this, token, send = job.send](ibproto::Connection& c) {
            const int id = c.next_request_id();
            {
                std::lock_guard l(m_);
                auto it = pending_.find(token);
                if (it == pending_.end()) return;  // answered already (timed out while queued)
                it->req_id = id;
                by_req_.insert(id, token);
            }
            send(c, id);
        },
        [this, token] { respond(token, status(0, "not connected to IB"), false); });
    QTimer::singleShot(timeout_ms_.load(), context_.data(), [this, token] { respond(token, status(0, "no answer from IB in time"), true); });
}

void IbTransport::respond(quint64 token, market::HttpResponse r, bool cancel_at_ib) {
    Pending p;
    {
        std::lock_guard l(m_);
        auto it = pending_.find(token);
        if (it == pending_.end()) return;
        p = std::move(*it);
        pending_.erase(it);
        if (p.req_id >= 0) by_req_.remove(p.req_id);
    }
    if (cancel_at_ib && p.req_id >= 0 && p.cancel) {
        const int id = p.req_id;
        client_.post([cancel = p.cancel, id](ibproto::Connection& c) { cancel(c, id); });
    }
    if (!context_) return;
    QMetaObject::invokeMethod(context_.data(), [done = std::move(p.done), r = std::move(r)] { done(r); }, Qt::QueuedConnection);
}

bool IbTransport::complete(int req_id, market::HttpResponse response) {
    quint64 token = 0;
    {
        std::lock_guard l(m_);
        token = by_req_.value(req_id, 0);
    }
    if (!token) return false;
    respond(token, std::move(response), false);
    return true;
}

bool IbTransport::waiting(int req_id) const {
    std::lock_guard l(m_);
    return by_req_.contains(req_id);
}

void IbTransport::fail_all(const QString& why) {
    QList<quint64> tokens;
    {
        std::lock_guard l(m_);
        tokens = pending_.keys();
    }
    for (auto t : tokens) respond(t, status(0, why.toUtf8()), false);
}

// ================================================================ history
IbHistoryProvider::IbHistoryProvider(IbClient& client, IbContracts& contracts, market::MarketCalendar& cal,
                                     store::MarketStore* market, QObject* parent)
    : QObject(parent), client_(client), contracts_(contracts), cal_(cal), market_(market) {
    auto transport = std::make_unique<IbTransport>(client_, this);
    transport_ = transport.get();
    scheduler_ = std::make_unique<market::RequestScheduler>(std::move(transport), IbPacer::scheduler_rules());
    pacer_.attach(*scheduler_);
    scheduler_->hold(true);  // until the connection is ready

    client_.on_message(ibproto::msg_in::HistoricalData, [this](ibproto::FieldReader& r) {
        ibproto::HistoricalData d;
        if (!ibproto::decode_historical_data(r, d)) return;
        if (transport_->waiting(d.req_id)) transport_->complete(d.req_id, IbTransport::status(200, pack_bars(d.bars)));
    });
    client_.on_message(ibproto::msg_in::HeadTimestamp, [this](ibproto::FieldReader& r) {
        ibproto::HeadTimestamp h;
        if (!ibproto::decode_head_timestamp(r, h)) return;
        transport_->complete(h.req_id, IbTransport::status(200, h.time.toUtf8()));
    });
    client_.on_error([this](const ibproto::ErrorMsg& e) {
        if (e.id < 0 || !transport_->waiting(e.id)) return;
        if (const auto st = error_status(e.code, e.text))
            transport_->complete(e.id, IbTransport::status(*st, QString("IB %1: %2").arg(e.code).arg(e.text).toUtf8()));
    });
    QPointer<IbHistoryProvider> self(this);
    client_.on_ready([self](ibproto::Connection&) {
        QMetaObject::invokeMethod(self.data(), [self] {
            if (self) self->on_ready();
        }, Qt::QueuedConnection);
    });
    client_.on_lost([self] {
        if (!self) return;
        self->transport_->fail_all("the connection to IB was lost");
        QMetaObject::invokeMethod(self.data(), [self] {
            if (self) self->on_lost();
        }, Qt::QueuedConnection);
    });
}

IbHistoryProvider::~IbHistoryProvider() = default;

int IbHistoryProvider::max_range_days(SourceInterval iv) const {
    {
        std::lock_guard l(m_);
        if (const auto it = learned_max_days_.constFind(int(iv)); it != learned_max_days_.constEnd()) return *it;
    }
    switch (iv) {  // the longest durations paper TWS accepted (0009 measurements, 2026-12-10); halved on "too large"
    case SourceInterval::M1: return 30;
    case SourceInterval::M5: return 180;
    case SourceInterval::H1: return 730;
    case SourceInterval::D1: return 10950;
    }
    return 30;
}

QString IbHistoryProvider::bar_size(SourceInterval iv) {
    switch (iv) {
    case SourceInterval::M1: return "1 min";
    case SourceInterval::M5: return "5 mins";
    case SourceInterval::H1: return "1 hour";
    case SourceInterval::D1: return "1 day";
    }
    return "1 day";
}

QString IbHistoryProvider::end_time(Millis t) {
    return QDateTime::fromMSecsSinceEpoch(t, QTimeZone::UTC).toString("yyyyMMdd-HH:mm:ss");
}

QString IbHistoryProvider::duration(Millis from, Millis to, SourceInterval iv) {
    const qint64 secs = std::max<qint64>(60, (std::max<Millis>(0, to - from) + 999) / 1000);
    if (iv != SourceInterval::D1 && secs <= 86400) return QString("%1 S").arg(secs);
    const qint64 days = std::max<qint64>(1, (secs + 86399) / 86400);
    if (days <= 365) return QString("%1 D").arg(days);
    return QString("%1 Y").arg((days + 364) / 365);  // IB asks for years beyond 365 days
}

std::optional<BarRec> IbHistoryProvider::to_bar(const ibproto::HistoricalBar& b, SourceInterval iv, const market::MarketCalendar& cal) {
    BarRec r;
    const QString t = b.time.trimmed();
    if (t.size() == 8) {  // "yyyyMMdd": a daily bar's trading date
        const QDate d = QDate::fromString(t, "yyyyMMdd");
        if (!d.isValid()) return std::nullopt;
        r.t = cal.daily_bar_time("US", d);
        r.t_end = r.t + kDayMs;
    } else {
        bool ok = false;
        const qint64 secs = t.left(10).toLongLong(&ok);  // formatDate 2: epoch seconds (a time zone may follow)
        if (!ok || secs <= 0) return std::nullopt;
        if (iv == SourceInterval::D1) {
            const QDate d = QDateTime::fromSecsSinceEpoch(secs, QTimeZone("America/New_York")).date();
            r.t = cal.daily_bar_time("US", d);
            r.t_end = r.t + kDayMs;
        } else {
            r.t = secs * 1000;
            r.t_end = r.t + qint64(source_minutes(iv)) * 60000;
        }
    }
    r.o = b.open;
    r.h = b.high;
    r.l = b.low;
    r.c = b.close;
    r.v = b.volume >= 0 ? b.volume : kNaN;
    if (!std::isfinite(r.c) || r.c <= 0) return std::nullopt;
    return r;
}

std::optional<int> IbHistoryProvider::error_status(int code, const QString& text) {
    if (ibproto::is_informational(code)) return std::nullopt;
    switch (code) {
    case 162: {
        if (ibproto::classify_error(code, text) == ibproto::ErrorClass::HistoricalPacing) return 429;
        const QString t = text.toLower();
        if (t.contains("no data") || t.contains("returned no")) return 204;
        if (t.contains("permission") || t.contains("not subscribed")) return 403;
        if (t.contains("exceed") || t.contains("too large") || t.contains("time length") || t.contains("too long")) return 413;
        return 400;
    }
    case 200: return 404;
    case 354:
    case 10167:
    case 10168: return 403;
    case 502:
    case 504: return 0;
    case 165:  // "Historical Market Data Service query message": a notice
    case 366:  // "No historical data query found": the answer to a cancel
        return std::nullopt;
    default:
        // Other codes below 2000 end the request; higher ones are warnings that leave it running.
        if (code < 2000 || code == 10197) return 400;
        return std::nullopt;
    }
}

FetchError IbHistoryProvider::fetch_error(int status) {
    switch (status) {
    case 200: return FetchError::None;
    case 204: return FetchError::NoData;
    case 403: return FetchError::NotEntitled;
    case 404: return FetchError::UnknownSymbol;
    case 429: return FetchError::Pacing;
    case 0: return FetchError::Disconnected;
    default: return FetchError::Other;
    }
}

void IbHistoryProvider::fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
                              std::function<void(FetchResult)> done) {
    auto f = std::make_shared<Fetch>();
    f->in = in;
    f->iv = iv;
    f->from = from;
    f->to = to;
    f->priority = priority;
    f->done = std::move(done);
    QPointer<IbHistoryProvider> self(this);
    QMetaObject::invokeMethod(this, [self, f] {
        if (self) self->start(f);
        else {
            FetchResult r;
            r.error = FetchError::Disconnected;
            f->done(r);
        }
    }, Qt::QueuedConnection);
}

void IbHistoryProvider::raise_priority(const Instrument& in, int priority) {
    // Queued, as fetch is: fetches made before this call have started by then.
    QPointer<IbHistoryProvider> self(this);
    QMetaObject::invokeMethod(this, [self, id = in.id, priority] {
        if (!self) return;
        QSet<QString> groups;
        for (const auto& w : std::as_const(self->started_)) {
            const auto f = w.lock();
            if (!f || f->finished || f->in.id != id || f->priority <= priority) continue;
            f->priority = priority;  // for the requests it still has to make
            if (!f->group.isEmpty()) groups.insert(f->group);
        }
        for (const auto& g : std::as_const(groups)) self->scheduler_->raise(g, priority);
    }, Qt::QueuedConnection);
}

void IbHistoryProvider::finish(const FetchPtr& f, FetchResult r) {
    if (f->finished.exchange(true)) return;
    f->done(std::move(r));
}

void IbHistoryProvider::start(const FetchPtr& f) {
    if (f->in.is_option()) {
        FetchResult r;
        r.error = FetchError::Unavailable;
        r.message = "option history from IB comes later";
        finish(f, r);
        return;
    }
    if (f->to <= f->from) {
        FetchResult r;
        r.error = FetchError::NoData;
        finish(f, r);
        return;
    }
    started_.removeIf([&](const std::weak_ptr<Fetch>& w) {
        const auto x = w.lock();
        return !x || x->finished || x == f;
    });
    started_.push_back(f);
    if (!client_.connected()) {
        waiting_.push_back(f);
        QPointer<IbHistoryProvider> self(this);
        QTimer::singleShot(wait_ms_, this, [self, f] {
            if (!self || !self->waiting_.removeOne(f)) return;
            FetchResult r;
            r.error = FetchError::Disconnected;
            r.message = "not connected to TWS or IB Gateway";
            self->finish(f, r);
        });
        return;
    }
    QPointer<IbHistoryProvider> self(this);
    contracts_.resolve(f->in, [self, f](std::optional<ResolvedContract> rc) {
        if (!self) return;
        if (!rc) {
            FetchResult r;
            r.error = self->client_.connected() ? FetchError::UnknownSymbol : FetchError::Disconnected;
            r.message = "IB has no contract for " + f->in.symbol();
            self->finish(f, r);
            return;
        }
        self->resolved(f, *rc);
    });
}

void IbHistoryProvider::on_ready() {
    scheduler_->hold(false);
    const auto waiting = std::exchange(waiting_, {});
    for (const auto& f : waiting) start(f);
}

void IbHistoryProvider::on_lost() {
    scheduler_->hold(true);
}

std::optional<Millis> IbHistoryProvider::known_earliest(InstrumentId id) {
    {
        std::lock_guard l(m_);
        if (const auto it = earliest_.constFind(id); it != earliest_.constEnd()) return *it;
    }
    if (market_ && id > 0) {
        if (const auto t = market_->instrument_earliest(id)) {
            std::lock_guard l(m_);
            earliest_.insert(id, *t);
            return *t;
        }
    }
    return std::nullopt;
}

void IbHistoryProvider::store_earliest(InstrumentId id, Millis t) {
    {
        std::lock_guard l(m_);
        earliest_.insert(id, t);
    }
    if (market_ && id > 0 && t > 0) market_->set_instrument_earliest(id, t);
}

void IbHistoryProvider::resolved(const FetchPtr& f, const ResolvedContract& rc) {
    f->group = QString::number(rc.contract.con_id);
    if (const auto e = known_earliest(f->in.id)) {
        with_earliest(f, rc, *e > 0 ? std::optional<Millis>(*e) : std::nullopt);
        return;
    }
    // reqHeadTimestamp once per instrument: concurrent fetches share the request (same key).
    const QString key = QString("head|%1").arg(rc.contract.con_id);
    const ibproto::Contract c = rc.contract;
    const QUrl url = transport_->prepare(
        key,
        [c](ibproto::Connection& conn, int id) { conn.send(ibproto::encode_req_head_timestamp(id, c, "TRADES", false, 2)); },
        [](ibproto::Connection& conn, int id) { conn.send(ibproto::encode_cancel_head_timestamp(id)); });
    market::RequestScheduler::Request rq;
    rq.dedupe = key;
    rq.priority = f->priority;
    rq.label = "head timestamp " + f->in.symbol();
    rq.group = f->group;
    rq.kind = kPacedHistorical;
    rq.build = [url](const market::RequestScheduler::Request&) {
        market::HttpRequest h;
        h.url = url;
        return h;
    };
    QPointer<IbHistoryProvider> self(this);
    scheduler_->submit(std::move(rq), [self, f, rc, key](const market::HttpResponse& resp) {
        if (!self) return;
        self->transport_->forget(key);
        std::optional<Millis> earliest;
        if (resp.status == 200) {
            bool ok = false;
            const qint64 secs = QString::fromUtf8(resp.body).trimmed().left(10).toLongLong(&ok);
            if (ok && secs > 0) {
                earliest = secs * 1000;
                self->store_earliest(f->in.id, *earliest);
                qInfo().noquote() << "IB:" << f->in.symbol() << "trades from"
                                  << QDateTime::fromMSecsSinceEpoch(*earliest, QTimeZone::UTC).toString(Qt::ISODate);
            }
        } else if (resp.status == 204) {
            std::lock_guard l(self->m_);
            self->earliest_.insert(f->in.id, 0);  // none: not asked again this session
        }
        self->with_earliest(f, rc, earliest);
    });
}

void IbHistoryProvider::with_earliest(const FetchPtr& f, const ResolvedContract& rc, std::optional<Millis> earliest) {
    Millis from = f->from;
    if (earliest && *earliest > from) from = *earliest;
    if (from >= f->to) {  // before the instrument's history starts: empty, without a request
        FetchResult r;
        r.error = FetchError::NoData;
        finish(f, r);
        return;
    }
    QPointer<IbHistoryProvider> self(this);
    request_range(f, rc, from, f->to, [self, f](FetchResult r) {
        if (self) self->finish(f, std::move(r));
    });
}

void IbHistoryProvider::request_range(const FetchPtr& f, const ResolvedContract& rc, Millis from, Millis to,
                                      std::function<void(FetchResult)> done) {
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis end = std::min(to, now);
    if (end <= from) {
        FetchResult r;
        r.error = FetchError::NoData;
        done(r);
        return;
    }
    // IB counts a duration in trading days back from the end, so "1 D" up to a morning may leave out the day before: a short
    // range of daily bars asks for one day more. Bars before `from` are left out of the answer.
    const Millis spare = f->iv == SourceInterval::D1 && end - from < 300LL * kDayMs ? kDayMs : 0;
    const QString bars = bar_size(f->iv), dur = duration(from - spare, end, f->iv), end_s = end_time(end);
    const ibproto::Contract c = rc.contract;
    const QString key = QString("hist|%1|%2|%3|%4|TRADES").arg(c.con_id).arg(bars, end_s, dur);
    const QUrl url = transport_->prepare(
        key,
        [c, end_s, dur, bars](ibproto::Connection& conn, int id) {
            conn.send(ibproto::encode_req_historical_data(id, c, end_s, dur, bars, "TRADES", false, 2, false));
        },
        [](ibproto::Connection& conn, int id) { conn.send(ibproto::encode_cancel_historical_data(id)); });
    market::RequestScheduler::Request rq;
    rq.dedupe = key;
    rq.priority = f->priority;
    rq.label = QString("bars %1 %2 %3 to %4").arg(f->in.symbol(), source_name(f->iv), dur, end_s);
    rq.group = f->group;
    rq.kind = kPacedHistorical;
    rq.build = [url](const market::RequestScheduler::Request&) {
        market::HttpRequest h;
        h.url = url;
        return h;
    };
    const SourceInterval iv = f->iv;
    QPointer<IbHistoryProvider> self(this);
    scheduler_->submit(std::move(rq), [self, f, rc, from, to, iv, done, key](const market::HttpResponse& resp) {
        if (!self) return;
        self->transport_->forget(key);
        if (resp.status == 413 && to - from > 2LL * source_minutes(iv) * 60000) {
            // Too large for IB: halve it, and ask for smaller ranges from now on.
            const int days = int(std::max<qint64>(1, (to - from) / kDayMs / 2));
            const int cur = self->max_range_days(iv);  // takes m_ itself
            {
                std::lock_guard l(self->m_);
                self->learned_max_days_.insert(int(iv), std::max(1, std::min(cur, days)));
            }
            qWarning().noquote() << "IB:" << f->in.symbol() << source_name(iv) << "range too large; halving it";
            const Millis mid = from + (to - from) / 2 / 60000 * 60000;
            struct Halves {
                int left{2};
                FetchResult out;
            };
            auto h = std::make_shared<Halves>();
            auto part = [h, done](FetchResult r) {
                if (!r.ok() && r.error != FetchError::NoData && h->out.error == FetchError::None) {
                    h->out.error = r.error;
                    h->out.message = r.message;
                }
                h->out.bars += r.bars;
                if (--h->left > 0) return;
                FetchResult out = std::move(h->out);
                if (out.error != FetchError::None) out.bars.clear();
                std::sort(out.bars.begin(), out.bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
                if (out.ok() && out.bars.isEmpty()) out.error = FetchError::NoData;
                done(out);
            };
            self->request_range(f, rc, from, mid, part);
            self->request_range(f, rc, mid, to, part);
            return;
        }
        FetchResult r;
        if (resp.status != 200) {
            r.error = fetch_error(resp.status);
            r.message = resp.status == 0 ? resp.error : QString::fromUtf8(resp.body);
            done(r);
            return;
        }
        for (const auto& b : unpack_bars(resp.body)) {
            const auto bar = to_bar(b, iv, self->cal_);
            if (bar && bar->t >= from && bar->t < to) r.bars.push_back(*bar);
        }
        std::sort(r.bars.begin(), r.bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
        if (r.bars.isEmpty()) r.error = FetchError::NoData;
        done(r);
    });
}

}  // namespace swa::ib
