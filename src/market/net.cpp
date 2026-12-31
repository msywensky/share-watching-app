// SPDX-License-Identifier: Apache-2.0
#include "market/net.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QDebug>

#include <algorithm>

namespace swa::market {

QByteArray HttpRequest::header(const QByteArray& name) const {
    for (const auto& [k, v] : headers)
        if (k.compare(name, Qt::CaseInsensitive) == 0) return v;
    return {};
}

QByteArray HttpResponse::header(const QByteArray& name) const {
    for (const auto& [k, v] : headers)
        if (k.compare(name, Qt::CaseInsensitive) == 0) return v;
    return {};
}

// ================================================================ transport
QtHttpTransport::QtHttpTransport(QObject* owner, QByteArray user_agent)
    : nam_(new QNetworkAccessManager(owner)), user_agent_(std::move(user_agent)) {}

void QtHttpTransport::get(const HttpRequest& request, std::function<void(HttpResponse)> done) {
    QNetworkRequest req(request.url);
    req.setRawHeader("Accept", "application/json");
    req.setHeader(QNetworkRequest::UserAgentHeader, user_agent_);
    for (const auto& [k, v] : request.headers) req.setRawHeader(k, v);
    req.setTransferTimeout(request.timeout_ms);
    QNetworkReply* reply = nam_->get(req);
    const QString host = request.url.host();
    QObject::connect(reply, &QNetworkReply::sslErrors, reply, [host](const QList<QSslError>& errors) {
        for (const QSslError& e : errors) qWarning().noquote() << "TLS problem talking to" << host << ":" << e.errorString();
    });
    QObject::connect(reply, &QNetworkReply::finished, reply, [reply, done = std::move(done)] {
        HttpResponse r;
        r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        r.body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError && r.status == 0) r.error = reply->errorString();
        if (reply->hasRawHeader("Retry-After")) r.retry_after_s = reply->rawHeader("Retry-After").toInt();
        if (reply->hasRawHeader("X-RateLimit-Reset")) r.rate_limit_reset_s = reply->rawHeader("X-RateLimit-Reset").toLongLong();
        for (const auto& [k, v] : reply->rawHeaderPairs()) r.headers.push_back({k.toLower(), v});
        reply->deleteLater();
        done(std::move(r));
    });
}

void HttpTransport::send(const HttpRequest& request, std::function<void(HttpResponse)> done) {
    (void)request;
    HttpResponse r;
    r.error = "this transport cannot send requests";
    done(std::move(r));  // status 0 and nothing written
}

void QtHttpTransport::send(const HttpRequest& request, std::function<void(HttpResponse)> done) {
    QNetworkRequest req(request.url);
    req.setRawHeader("Accept", "application/json");
    req.setRawHeader("Content-Type", "application/json");
    req.setHeader(QNetworkRequest::UserAgentHeader, user_agent_);
    for (const auto& [k, v] : request.headers) req.setRawHeader(k, v);
    req.setTransferTimeout(request.timeout_ms);
    QNetworkReply* reply = nam_->sendCustomRequest(req, request.method, request.body);
    QObject::connect(reply, &QNetworkReply::finished, reply, [reply, done = std::move(done)] {
        HttpResponse r;
        r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        r.body = reply->readAll();
        if (reply->error() != QNetworkReply::NoError && r.status == 0) r.error = reply->errorString();
        if (reply->hasRawHeader("Retry-After")) r.retry_after_s = reply->rawHeader("Retry-After").toInt();
        if (reply->hasRawHeader("X-RateLimit-Reset")) r.rate_limit_reset_s = reply->rawHeader("X-RateLimit-Reset").toLongLong();
        for (const auto& [k, v] : reply->rawHeaderPairs()) r.headers.push_back({k.toLower(), v});
        reply->deleteLater();
        done(std::move(r));
    });
}

// ================================================================ scheduler
RequestScheduler::RequestScheduler(std::unique_ptr<HttpTransport> transport, SchedulerRules rules,
                                   std::function<qint64()> clock, QObject* parent)
    : QObject(parent), transport_(std::move(transport)), rules_(rules), clock_(std::move(clock)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &RequestScheduler::process);
    tokens_ = rules_.burst;
    last_refill_ = now();
}

RequestScheduler::~RequestScheduler() = default;

qint64 RequestScheduler::now() const { return clock_ ? clock_() : QDateTime::currentMSecsSinceEpoch(); }

void RequestScheduler::set_rules(const SchedulerRules& r) {
    rules_ = r;
    tokens_ = std::min(tokens_, rules_.burst);
}
SchedulerRules RequestScheduler::rules() const { return rules_; }
void RequestScheduler::set_rate_per_minute(int r) { rules_.rate_per_minute = r; }

void RequestScheduler::hold(bool on) {
    held_ = on;
    if (!on) QMetaObject::invokeMethod(this, &RequestScheduler::process, Qt::QueuedConnection);
}

bool RequestScheduler::pending(const QString& dedupe) const { return waiting_.contains(dedupe); }

int RequestScheduler::queued() const {
    std::lock_guard lock(m_);
    int n = 0;
    for (const auto& [p, q] : queue_) n += static_cast<int>(q.size());
    return n;
}

void RequestScheduler::submit(Request r, Done done) {
    QMetaObject::invokeMethod(
        this, [this, r = std::move(r), done = std::move(done)]() mutable { enqueue(std::move(r), std::move(done)); },
        Qt::QueuedConnection);
}

void RequestScheduler::enqueue(Request r, Done done) {
    if (r.dedupe.isEmpty()) r.dedupe = QStringLiteral("#anon-%1").arg(++seq_);  // never shared
    auto it = waiting_.find(r.dedupe);
    if (it != waiting_.end()) {
        it->done.push_back(std::move(done));
        if (r.priority >= it->priority) return;
        it->priority = r.priority;
        move_raised();
        process();
        return;
    }
    Waiting& w = waiting_[r.dedupe];
    w.done.push_back(std::move(done));
    w.group = r.group;
    w.priority = r.priority;
    {
        std::lock_guard lock(m_);
        queue_[r.priority].push_back(std::move(r));
    }
    process();
}

void RequestScheduler::raise(const QString& group, int priority) {
    if (group.isEmpty()) return;
    // Queued, as submit is: requests submitted before this call are in the queue by then.
    QMetaObject::invokeMethod(this, [this, group, priority] {
        bool any = false;
        for (auto& w : waiting_) {
            if (w.group != group || w.priority <= priority) continue;
            w.priority = priority;
            any = true;
        }
        if (!any) return;
        move_raised();
        process();
    }, Qt::QueuedConnection);
}

void RequestScheduler::move_raised() {
    std::lock_guard lock(m_);
    std::deque<Request> moved;
    for (auto& [priority, q] : queue_) {
        std::deque<Request> kept;
        for (auto& r : q) {
            const auto w = waiting_.constFind(r.dedupe);
            const bool raised = w != waiting_.constEnd() && w->priority < r.priority;
            if (raised) r.priority = w->priority;
            (raised ? moved : kept).push_back(std::move(r));
        }
        q.swap(kept);
    }
    for (auto& r : moved) queue_[r.priority].push_back(std::move(r));
}

void RequestScheduler::requeue_front(Request r) {
    if (const auto w = waiting_.constFind(r.dedupe); w != waiting_.constEnd()) r.priority = std::min(r.priority, w->priority);
    std::lock_guard lock(m_);
    queue_[r.priority].push_front(std::move(r));
}

void RequestScheduler::process() {
    if (held_) return;
    const qint64 t = now();
    const double per_ms = rules_.rate_per_minute / 60000.0;
    tokens_ = std::min(rules_.burst, tokens_ + std::max<qint64>(0, t - last_refill_) * per_ms);
    last_refill_ = t;
    if (t < paused_until_) {
        timer_.start(static_cast<int>(std::min<qint64>(paused_until_ - t, 24 * 3600 * 1000)));
        Q_EMIT queue_changed();
        return;
    }
    const double reserve = std::clamp(rules_.interactive_reserve, 0.0, 0.9) * rules_.burst;
    bool reserved_wait = false;
    int admit_wait = -1;  // the shortest wait among requests the provider's pacing rule held back
    while (active_ < rules_.max_in_flight && tokens_ >= 1.0) {
        Request r;
        bool found = false;
        {
            std::lock_guard lock(m_);
            for (auto& [priority, q] : queue_) {
                if (q.empty()) continue;
                // Background work leaves the reserve for interactive requests.
                if (priority > Interactive && tokens_ < 1.0 + reserve) {
                    reserved_wait = true;
                    break;
                }
                for (auto it = q.begin(); it != q.end(); ++it) {
                    const int wait = admission_ ? admission_(*it) : 0;
                    if (wait <= 0) {
                        r = std::move(*it);
                        q.erase(it);
                        found = true;
                        break;
                    }
                    admit_wait = admit_wait < 0 ? wait : std::min(admit_wait, wait);
                }
                if (found) break;
            }
        }
        if (!found) break;
        tokens_ -= 1.0;
        dispatch(std::move(r));
    }
    if (queued() > 0 && active_ < rules_.max_in_flight) {
        const double need = reserved_wait ? 1.0 + reserve : 1.0;
        int wait = tokens_ >= need || per_ms <= 0 ? 50 : static_cast<int>((need - tokens_) / per_ms) + 1;
        if (tokens_ >= need && admit_wait > 0) wait = admit_wait;
        wait = std::max(10, wait);
        // A timer already set may be for a request held much longer (minutes, for a background one).
        if (!timer_.isActive() || timer_.remainingTime() > wait) timer_.start(wait);
    }
    Q_EMIT queue_changed();
}

void RequestScheduler::dispatch(Request r) {
    ++active_;
    ++sent_;
    if (before_send_) before_send_(r);
    const HttpRequest http = r.build ? r.build(r) : HttpRequest{};
    QElapsedTimer took;
    took.start();
    transport_->get(http, [this, r = std::move(r), took](HttpResponse resp) mutable {
        --active_;
        resp.elapsed_ms = took.elapsed();
        const Outcome o = hook_ ? hook_(r, resp) : Outcome::Default;
        if (o == Outcome::Finish) {
            finish(r.dedupe, resp);
        } else if (o == Outcome::RetryNow) {
            requeue_front(std::move(r));
        } else if (resp.status >= 200 && resp.status < 300) {
            finish(r.dedupe, resp);
        } else if (resp.status == 429) {
            // Pause until the quota refills: Retry-After, else the rate-limit reset time, else the default.
            qint64 pause_ms = 1000LL * rules_.default_pause_s;
            if (resp.retry_after_s > 0) pause_ms = 1000LL * resp.retry_after_s;
            else if (resp.rate_limit_reset_s > 0)
                pause_ms = std::clamp<qint64>(resp.rate_limit_reset_s * 1000 - now(), 1000, 1000LL * rules_.max_pause_s);
            paused_until_ = now() + pause_ms;
            requeue_front(std::move(r));
        } else if ((resp.status == 0 || resp.status >= 500) && r.attempts < rules_.max_retries) {
            const int delay = rules_.retry_exponential ? rules_.retry_base_ms << r.attempts : rules_.retry_base_ms;
            ++r.attempts;
            QTimer::singleShot(delay, this, [this, r = std::move(r)]() mutable {
                requeue_front(std::move(r));
                process();
            });
        } else {
            finish(r.dedupe, resp);
        }
        process();
    });
}

void RequestScheduler::finish(const QString& key, const HttpResponse& resp) {
    auto cbs = waiting_.take(key).done;
    for (auto& cb : cbs)
        if (cb) cb(resp);
}

}  // namespace swa::market
