// SPDX-License-Identifier: Apache-2.0
// swa_market: HTTP transport and the generic request scheduler every REST provider uses
// (docs/ib-alpaca-trading-plan.md, "Shared components"). Generic:
// priority queue, in-flight de-duplication, token bucket, retry-after pauses, retries with back-off,
// a maximum in flight and an injectable clock. Provider rules (authentication, daily budgets,
// capability signals) plug in through the hooks; no provider runs its own rate limiter.
//
// Order traffic never goes through this scheduler (no retry, de-duplication or replay of orders).
#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

class QNetworkAccessManager;

namespace swa::market {

// ---------------------------------------------------------------- transport
struct HttpRequest {
    QUrl url;
    QList<QPair<QByteArray, QByteArray>> headers;
    int timeout_ms{60000};  // the whole transfer; a longer one fails with status 0 (a network error)
    QByteArray method{"GET"};  // order traffic only: POST, PATCH, DELETE (send())
    QByteArray body;           // JSON for POST and PATCH
    QByteArray header(const QByteArray& name) const;  // case-insensitive; empty if absent
};

struct HttpResponse {
    int status{0};  // 0 = network error
    QByteArray body;
    QString error;
    int retry_after_s{0};
    qint64 rate_limit_reset_s{0};  // X-RateLimit-Reset: epoch seconds when the quota refills (0 = absent)
    QList<QPair<QByteArray, QByteArray>> headers;  // response headers (lower-case names)
    qint64 elapsed_ms{0};  // filled by RequestScheduler
    QByteArray header(const QByteArray& lower_name) const;
};

class HttpTransport {
public:
    virtual ~HttpTransport() = default;
    // Called on the scheduler's thread; `done` must be invoked on the same thread.
    virtual void get(const HttpRequest& request, std::function<void(HttpResponse)> done) = 0;
    // An order request (request.method and body). Order traffic never goes through the scheduler. A transport that
    // can't send answers with status 0 and writes nothing.
    virtual void send(const HttpRequest& request, std::function<void(HttpResponse)> done);
};

class QtHttpTransport final : public HttpTransport {
public:
    explicit QtHttpTransport(QObject* owner, QByteArray user_agent = "ShareWatchingApp/0.1 (open-source desktop client)");
    void get(const HttpRequest& request, std::function<void(HttpResponse)> done) override;
    void send(const HttpRequest& request, std::function<void(HttpResponse)> done) override;

private:
    QNetworkAccessManager* nam_;
    QByteArray user_agent_;
};

// ---------------------------------------------------------------- scheduler
// Lower value = served first.
enum RequestPriority : int { Interactive = 1, VisibleBackfill = 2, Conversion = 3, PanelRefresh = 4, Background = 5 };

struct SchedulerRules {
    int rate_per_minute{60};
    double burst{30};          // token bucket size
    int max_in_flight{6};
    int max_retries{3};        // network errors and 5xx
    int retry_base_ms{1000};   // the wait before a retry: base, then 2 x base, 4 x base, ... (see retry_exponential)
    bool retry_exponential{true};  // false: every retry waits retry_base_ms
    int default_pause_s{60};   // 429 without Retry-After or X-RateLimit-Reset
    int max_pause_s{120};      // a reset time further ahead than this is treated as this
    // Share of the token bucket kept for Interactive requests (opening a chart or chain): other
    // priorities are sent only while more than this share of the burst remains (default 20%).
    double interactive_reserve{0.0};
};

class RequestScheduler : public QObject {
    Q_OBJECT
public:
    struct Request {
        QString dedupe;            // requests with the same key while one is queued or in flight share its answer
        int priority{Interactive};
        int cost{1};               // provider units (e.g. API calls); informational for hooks
        int attempts{0};
        QString label;             // for logs; never contains secrets
        QString group;             // what a pacing rule counts against (e.g. a contract); empty = none
        QString kind;              // what a pacing rule applies to (e.g. "historical"); empty = none
        // Builds the HTTP request at dispatch time, so credentials and auth mode are current.
        std::function<HttpRequest(const Request&)> build;
    };
    using Done = std::function<void(const HttpResponse&)>;
    // What a provider's response hook decides.
    enum class Outcome {
        Default,   // the scheduler's rules: 2xx finish; 429 pause and requeue; network/5xx retry; else finish
        Finish,    // deliver the response to every waiting callback
        RetryNow,  // requeue at the front (e.g. after changing the auth mode), no back-off
    };

    RequestScheduler(std::unique_ptr<HttpTransport> transport, SchedulerRules rules,
                     std::function<qint64()> clock = nullptr, QObject* parent = nullptr);
    ~RequestScheduler() override;

    // Thread-safe: the request is queued on the scheduler's thread. `done` runs on that thread. One that shares the
    // answer of a request still queued at a worse priority moves it up to its own.
    void submit(Request r, Done done);
    // Thread-safe: the queued requests of `group` with a worse priority move behind those already waiting at `priority`,
    // in their order. One already sent has the new priority if it must be sent again.
    void raise(const QString& group, int priority);
    // A provider's extra pacing rule: 0 to send the request now, otherwise the milliseconds to wait before it is
    // asked again. A request that must wait is skipped, so one paced request does not hold up the others.
    // Called on the scheduler's thread with its lock held: it must not call back into the scheduler.
    void set_admission(std::function<int(const Request&)> f) { admission_ = std::move(f); }
    // Called on the scheduler's thread just before each request is sent (counting, logging).
    void set_before_send(std::function<void(const Request&)> f) { before_send_ = std::move(f); }
    // Called on the scheduler's thread with every response before the default rules apply.
    void set_response_hook(std::function<Outcome(Request&, const HttpResponse&)> f) { hook_ = std::move(f); }

    void set_rules(const SchedulerRules& r);
    SchedulerRules rules() const;
    void set_rate_per_minute(int r);
    // Holds every queued request (nothing is sent) until released.
    void hold(bool on);
    bool pending(const QString& dedupe) const;  // queued or in flight
    int queued() const;
    int in_flight() const { return active_; }
    qint64 sent() const { return sent_; }
    qint64 paused_until() const { return paused_until_; }
    // For out-of-band calls that aren't rate limited (e.g. a free account query).
    HttpTransport& transport() { return *transport_; }
    // Sends what the rules allow now. Called by the scheduler's own timers; public for tests.
    void process();

Q_SIGNALS:
    void queue_changed();

private:
    void enqueue(Request r, Done done);
    void dispatch(Request r);
    void finish(const QString& key, const HttpResponse& resp);
    void requeue_front(Request r);
    void move_raised();  // queued requests whose key has a better priority by now go to the end of that queue
    qint64 now() const;

    std::unique_ptr<HttpTransport> transport_;
    SchedulerRules rules_;
    std::function<qint64()> clock_;
    std::function<void(const Request&)> before_send_;
    std::function<int(const Request&)> admission_;
    std::function<Outcome(Request&, const HttpResponse&)> hook_;
    mutable std::mutex m_;
    std::map<int, std::deque<Request>> queue_;
    // By de-duplication key, from submit to the answer: who waits, and the best priority asked for.
    struct Waiting {
        std::vector<Done> done;
        QString group;
        int priority{Interactive};
    };
    QHash<QString, Waiting> waiting_;
    QTimer timer_;
    double tokens_{0};
    qint64 last_refill_{0};
    qint64 paused_until_{0};
    int active_{0};
    bool held_{false};
    qint64 sent_{0};
    quint64 seq_{0};
};

}  // namespace swa::market
