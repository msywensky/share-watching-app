// SPDX-License-Identifier: Apache-2.0
// swa_ib: IB stock history (docs/ib-alpaca-trading-plan.md, Phase 5 item 1).
//
// IbTransport lets the shared market::RequestScheduler send IB requests: a request's URL names a prepared job
// ("ib:<dedupe key>"), the job writes the IB request with a fresh request id on the feed thread, and the owner
// answers it with complete() when the frames that answer that id have arrived. Answers use HTTP-like statuses
// so the scheduler's rules apply unchanged: 200 data, 204 nothing in the range, 403 not entitled, 404 unknown
// contract, 413 range too large, 429 pacing (the scheduler pauses 60 s and re-queues), 0 not connected or no
// answer in time, 400 anything else.
//
// IbHistoryProvider asks reqHistoricalData (TRADES, extended hours, formatDate 2, a UTC end time) through that
// scheduler with IbPacer's rules, trims the bars to [from, to), asks reqHeadTimestamp once per instrument (kept
// in instrument.earliest_t) so ranges before it are answered empty without a request, and halves a range IB
// says is too large. Option history is deferred (answered Unavailable).
#pragma once

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QUrl>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ib/ib_pacer.hpp"
#include "market/market.hpp"
#include "market/net.hpp"

namespace swa::store {
class MarketStore;
}

namespace swa::ib {

class IbTransport final : public market::HttpTransport {
public:
    using Sender = std::function<void(ibproto::Connection&, int req_id)>;
    using Canceller = std::function<void(ibproto::Connection&, int req_id)>;
    // `context` is the scheduler's thread object: answers are delivered there.
    IbTransport(IbClient& client, QObject* context, int timeout_ms = 60000);

    // Registers the job the next request with this key sends, and returns the URL that names it. Identical
    // requests share a key (the scheduler merges them), so a later prepare() with the same key replaces the job.
    // The job stays until forget(): a request the scheduler re-queues (after a pacing refusal) sends it again.
    QUrl prepare(const QString& key, Sender send, Canceller cancel = nullptr);
    void forget(const QString& key);  // call when the scheduler has given the final answer
    void get(const market::HttpRequest& request, std::function<void(market::HttpResponse)> done) override;

    // Any thread. Answers the request IB knows by `req_id`; false when nothing waits for that id.
    bool complete(int req_id, market::HttpResponse response);
    bool waiting(int req_id) const;
    // The connection was lost: every request in flight is answered with status 0.
    void fail_all(const QString& why);
    void set_timeout_ms(int ms) { timeout_ms_ = ms; }

    static market::HttpResponse status(int code, const QByteArray& body = {});

private:
    struct Job {
        Sender send;
        Canceller cancel;
    };
    struct Pending {
        std::function<void(market::HttpResponse)> done;
        Canceller cancel;
        int req_id{-1};
    };
    void respond(quint64 token, market::HttpResponse r, bool cancel_at_ib);

    IbClient& client_;
    QPointer<QObject> context_;
    std::atomic<int> timeout_ms_;
    mutable std::mutex m_;
    QHash<QString, Job> jobs_;
    QHash<quint64, Pending> pending_;  // by token
    QHash<int, quint64> by_req_;       // IB request id -> token
    quint64 next_token_{0};
};

class IbHistoryProvider final : public QObject, public market::IHistoryProvider {
    Q_OBJECT
public:
    // How long a fetch made before the connection is ready waits for it (at start, TWS takes a moment).
    static constexpr int kWaitForConnectionMs = 20000;

    // Registers its handlers on `client`: construct it before client.start(). `market` may be null (tests):
    // head timestamps are then kept for the session only.
    IbHistoryProvider(IbClient& client, IbContracts& contracts, market::MarketCalendar& cal, store::MarketStore* market,
                      QObject* parent = nullptr);
    ~IbHistoryProvider() override;

    QString id() const override { return kId; }
    bool available() const override { return client_.running(); }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval iv) const override;
    QString feed(const Instrument&) const override { return kId; }
    void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
               std::function<void(market::FetchResult)> done) override;
    void raise_priority(const Instrument& in, int priority) override;

    market::RequestScheduler& scheduler() { return *scheduler_; }
    IbTransport& transport() { return *transport_; }
    IbPacer& pacer() { return pacer_; }
    qint64 requests_sent() const { return scheduler_->sent(); }
    void set_wait_for_connection_ms(int ms) { wait_ms_ = ms; }

    // Request fields (public for tests).
    static QString bar_size(SourceInterval iv);       // "1 min", "5 mins", "1 hour", "1 day"
    static QString end_time(Millis t);                // UTC "yyyyMMdd-HH:mm:ss"
    static QString duration(Millis from, Millis to, SourceInterval iv);  // "N S", "N D" or "N Y", covering [from, to)
    // One IB bar as a BarRec: epoch seconds for intraday bars, "yyyyMMdd" (the trading date) for daily ones.
    static std::optional<BarRec> to_bar(const ibproto::HistoricalBar& b, SourceInterval iv, const market::MarketCalendar& cal);
    // Maps an IB error with a request id to the transport status; nothing for a notice that is not an answer.
    static std::optional<int> error_status(int code, const QString& text);
    static market::FetchError fetch_error(int status);

private:
    struct Fetch {
        Instrument in;
        SourceInterval iv{SourceInterval::D1};
        Millis from{0}, to{0};
        int priority{market::Interactive};  // GUI thread once started (raise_priority changes it)
        QString group;                      // its requests' group (the contract), once resolved
        std::function<void(market::FetchResult)> done;
        std::atomic<bool> finished{false};
    };
    using FetchPtr = std::shared_ptr<Fetch>;
    void start(const FetchPtr& f);
    void resolved(const FetchPtr& f, const ResolvedContract& rc);
    void with_earliest(const FetchPtr& f, const ResolvedContract& rc, std::optional<Millis> earliest);
    // Fetches [from, to) and halves it when IB says it is too large.
    void request_range(const FetchPtr& f, const ResolvedContract& rc, Millis from, Millis to,
                       std::function<void(market::FetchResult)> done);
    void finish(const FetchPtr& f, market::FetchResult r);
    std::optional<Millis> known_earliest(InstrumentId id);
    void store_earliest(InstrumentId id, Millis t);
    void on_ready();
    void on_lost();

    IbClient& client_;
    IbContracts& contracts_;
    market::MarketCalendar& cal_;
    store::MarketStore* market_;
    IbPacer pacer_;
    IbTransport* transport_{nullptr};  // owned by scheduler_
    std::unique_ptr<market::RequestScheduler> scheduler_;
    int wait_ms_{kWaitForConnectionMs};
    QVector<FetchPtr> waiting_;  // GUI thread: fetches made before the connection was ready
    QVector<std::weak_ptr<Fetch>> started_;  // GUI thread: the fetches not finished yet, for raise_priority

    mutable std::mutex m_;
    QHash<InstrumentId, Millis> earliest_;   // head timestamps known this session (0 = IB has none)
    QHash<int, int> learned_max_days_;       // SourceInterval -> a smaller range after a "too large" answer
};

}  // namespace swa::ib
