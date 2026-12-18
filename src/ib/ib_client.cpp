// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_client.hpp"

#include <QDebug>
#include <QHostAddress>
#include <QTimer>

#include <map>

#include "base/base.hpp"
#include "ibproto/ib_errors.hpp"

namespace swa::ib {

bool is_loopback(const QString& host) {
    const QString h = host.trimmed();
    if (h.compare("localhost", Qt::CaseInsensitive) == 0) return true;
    QHostAddress a;
    return a.setAddress(h) && a.isLoopback();
}

bool Config::is_remote() const {
    return !is_loopback(host);
}

hub::BrokerPaper classify_account(const QString& account) {
    const QString a = account.trimmed();
    if (a.startsWith("DU")) return hub::BrokerPaper::Paper;
    if (a.size() >= 2 && a[0] == 'U' && a.mid(1).toLongLong() > 0) return hub::BrokerPaper::Live;
    return hub::BrokerPaper::Unknown;
}

hub::BrokerPaper paper_flag(const QString& account, quint16 port) {
    const auto kind = classify_account(account);
    const bool paper_port = port == 7497 || port == 4002, live_port = port == 7496 || port == 4001;
    if ((kind == hub::BrokerPaper::Live && paper_port) || (kind == hub::BrokerPaper::Paper && live_port)) return hub::BrokerPaper::Unknown;
    return kind;
}

IbClient::IbClient(Config cfg, hub::DataHub& hub) : cfg_(std::move(cfg)), hub_(hub) {}

IbClient::~IbClient() {
    stop();
}

void IbClient::on_message(int message_id, ibproto::Connection::Handler handler) {
    handlers_.emplace_back(message_id, std::move(handler));
}

void IbClient::on_ready(std::function<void(ibproto::Connection&)> fn) {
    ready_callbacks_.push_back(std::move(fn));
}

void IbClient::on_lost(std::function<void()> fn) {
    lost_callbacks_.push_back(std::move(fn));
}

void IbClient::on_error(std::function<void(const ibproto::ErrorMsg&)> fn) {
    error_callbacks_.push_back(std::move(fn));
}

QStringList IbClient::accounts() const {
    std::lock_guard l(m_);
    return accounts_;
}

void IbClient::publish(const QString& state, const QString& message) {
    {
        std::lock_guard l(m_);
        last_state_ = state;
        last_message_ = message;
    }
    hub::BrokerStatus st;
    st.broker = kId;
    st.state = state;
    st.message = message;
    st.server_version = server_version_ > 0 ? QString::number(server_version_) : QString();
    st.lines_used = lines_used_;
    st.lines_capacity = lines_capacity_;
    for (const QString& a : accounts()) st.accounts.push_back({a, paper_flag(a, cfg_.port)});
    hub_.publish(hub::BrokerStatusTopic{kId}, st);
}

void IbClient::set_lines(int used, int capacity) {
    const bool same_used = lines_used_.exchange(used) == used;
    const bool same_capacity = lines_capacity_.exchange(capacity) == capacity;
    if (same_used && same_capacity) return;
    republish();
}

void IbClient::republish() {
    QString state, message;
    {
        std::lock_guard l(m_);
        state = last_state_;
        message = last_message_;
    }
    if (!state.isEmpty()) publish(state, message);
}

void IbClient::start() {
    if (running_) return;
    if (cfg_.is_remote() && !cfg_.allow_remote) {
        state_ = State::Refused;
        const QString msg = "Interactive Brokers: " + cfg_.host + " is not this computer. The IB API is unencrypted, so a remote host "
                            "needs an explicit opt-in (Settings → Brokers) and a protected connection such as an SSH tunnel.";
        qWarning().noquote() << msg;
        publish("refused", msg);
        return;
    }
    running_ = true;
    state_ = State::Connecting;
    feed_.start(
        [this](QObject* ctx) {
            reconnect_ = std::make_unique<market::ReconnectPolicy>(cfg_.reconnect);
            conn_ = new ibproto::Connection(ctx);
            // Every outgoing message goes through one limit, under IB's 50 a second; orders first.
            bucket_ = new market::MessageBucket(cfg_.messages_per_second, [this](const QByteArray& f) {
                {
                    std::lock_guard l(fault_m_);
                    if (write_fault_ && !write_fault_(f)) return false;  // tests: the connection failing at this write
                }
                return conn_ && conn_->write_frame(f);
            }, ctx);
            conn_->set_outgoing([this](QByteArray f) { bucket_->push(std::move(f)); });
            // One connection handler per message id; several adapters may read the same message (e.g. historicalData
            // answers both history requests and keepUpToDate streams), each from its own copy of the frame.
            std::map<int, std::vector<ibproto::Connection::Handler>> by_id;
            for (const auto& [id, h] : handlers_) by_id[id].push_back(h);
            for (auto& [id, hs] : by_id) {
                if (hs.size() == 1) {
                    conn_->on(id, hs.front());
                    continue;
                }
                conn_->on(id, [hs](ibproto::FieldReader& r) {
                    ibproto::FieldReader first = r;
                    hs.front()(first);
                    for (std::size_t k = 1; k < hs.size(); ++k) {
                        ibproto::FieldReader copy = r;
                        hs[k](copy);
                    }
                    r = first;  // the connection checks the first reader: failed, or fields left unread
                });
            }
            conn_->on(ibproto::msg_in::CurrentTime, [this](ibproto::FieldReader& r) {
                qint64 t = 0;
                if (ibproto::decode_current_time(r, t) && heartbeat_timeout_) heartbeat_timeout_->stop();
            });
            QObject::connect(conn_, &ibproto::Connection::ready, ctx, [this] { on_connection_ready(); });
            QObject::connect(conn_, &ibproto::Connection::closed, ctx,
                             [this](const QString& why, bool protocol) { on_closed(why, protocol); });
            QObject::connect(conn_, &ibproto::Connection::error_received, ctx, [this](const ibproto::ErrorMsg& e) {
                // TWS regained its link to IB: a new generation, counted before any handler reads it.
                if (e.id < 0 && (e.code == 1101 || e.code == 1102)) ++link_epoch_;
                for (const auto& fn : error_callbacks_) fn(e);
                const auto cls = ibproto::classify_error(e.code, e.text);
                if (cls == ibproto::ErrorClass::Informational)
                    qInfo().noquote() << "IB:" << e.code << base::redact(e.text);
                else
                    qWarning().noquote() << "IB error" << e.code << "(request" << e.id << "):" << base::redact(e.text);
            });
            reconnect_timer_ = new QTimer(ctx);
            reconnect_timer_->setSingleShot(true);
            QObject::connect(reconnect_timer_, &QTimer::timeout, ctx, [this] { open_connection(); });
            heartbeat_timer_ = new QTimer(ctx);
            heartbeat_timer_->setInterval(cfg_.heartbeat_ms);
            QObject::connect(heartbeat_timer_, &QTimer::timeout, ctx, [this] {
                if (!conn_ || conn_->state() != ibproto::Connection::State::Ready) return;
                // One heartbeat at a time: while one is unanswered, its timeout is running and is not restarted.
                if (heartbeat_timeout_->isActive() || heartbeat_queued_) return;
                // In the orders lane, ahead of the rate-limited queue, and the timeout runs from the write, not from the
                // push: a busy queue must not look like a silent TWS.
                heartbeat_queued_ = true;
                bucket_->push(ibproto::encode_req_current_time().frame(), market::MessageBucket::Orders, [this](bool written) {
                    heartbeat_queued_ = false;
                    if (written && heartbeat_timeout_ && !heartbeat_timeout_->isActive()) heartbeat_timeout_->start(cfg_.heartbeat_timeout_ms);
                });
            });
            heartbeat_timeout_ = new QTimer(ctx);
            heartbeat_timeout_->setSingleShot(true);
            QObject::connect(heartbeat_timeout_, &QTimer::timeout, ctx, [this] {
                qWarning().noquote() << "IB: no answer to the heartbeat; reconnecting";
                if (conn_) conn_->close();
                lost("no answer to the heartbeat", false);
            });
            open_connection();
        },
        [this] {
            if (reconnect_timer_) reconnect_timer_->stop();
            if (heartbeat_timer_) heartbeat_timer_->stop();
            if (heartbeat_timeout_) heartbeat_timeout_->stop();
            if (conn_) {
                conn_->disconnect();
                conn_->close();
            }
            if (bucket_) bucket_->clear();
            conn_ = nullptr;
            bucket_ = nullptr;
            reconnect_timer_ = heartbeat_timer_ = heartbeat_timeout_ = nullptr;
        });
}

void IbClient::stop() {
    if (!running_) return;
    running_ = false;
    feed_.stop();
    for (const auto& fn : lost_callbacks_) fn();  // requests still waiting for an answer will never get one
    {
        std::lock_guard l(m_);
        accounts_.clear();
    }
    server_version_ = 0;
    state_ = State::Off;
    publish("off", {});
}

void IbClient::post(std::function<void(ibproto::Connection&)> fn, std::function<void()> unavailable) {
    const bool queued = feed_.post([this, fn, unavailable] {
        if (conn_ && conn_->state() == ibproto::Connection::State::Ready)
            fn(*conn_);
        else if (unavailable)
            unavailable();
    });
    if (!queued && unavailable) unavailable();
}

void IbClient::send_order(const ibproto::FieldWriter& message, std::function<void(bool)> written, std::function<bool()> still_valid) {
    if (!bucket_ || !conn_ || conn_->state() != ibproto::Connection::State::Ready) {
        if (written) written(false);
        return;
    }
    bucket_->push(message.frame(), market::MessageBucket::Orders, std::move(written), std::move(still_valid));
}

void IbClient::send_order_block(const std::vector<ibproto::FieldWriter>& messages, std::function<void(int)> written,
                                std::function<bool()> still_valid) {
    if (!bucket_ || !conn_ || conn_->state() != ibproto::Connection::State::Ready) {
        if (written) written(0);
        return;
    }
    std::vector<QByteArray> frames;
    frames.reserve(messages.size());
    for (const auto& m : messages) frames.push_back(m.frame());
    bucket_->push_block(std::move(frames), std::move(written), std::move(still_valid));
}

int IbClient::messages_queued() const {
    return bucket_ ? bucket_->queued(market::MessageBucket::Normal) + bucket_->queued(market::MessageBucket::Orders) : 0;
}

void IbClient::open_connection() {
    if (!running_ || !conn_) return;
    state_ = State::Connecting;
    publish("connecting", {});
    qInfo().noquote() << "IB: connecting to" << cfg_.host << "port" << cfg_.port << "(client id" << cfg_.client_id << ")";
    ibproto::Connection::Options o;
    o.client_id = cfg_.client_id;
    conn_->open(cfg_.host, cfg_.port, o);
}

void IbClient::on_connection_ready() {
    reconnect_->on_connected();
    server_version_ = conn_->server_version();
    {
        std::lock_guard l(m_);
        accounts_ = conn_->accounts();
    }
    state_ = State::Connected;
    ++connections_;
    heartbeat_timer_->start();
    QStringList masked;
    for (const QString& a : accounts()) masked << base::mask_account(a);
    qInfo().noquote() << "IB: connected, server version" << server_version_.load() << "| accounts" << masked.join(", ")
                      << (cfg_.is_remote() ? "| REMOTE: trading disabled" : "");
    for (const QString& a : accounts())
        if (paper_flag(a, cfg_.port) != classify_account(a))
            qCritical().noquote() << "IB: account" << base::mask_account(a) << "is"
                                  << (classify_account(a) == hub::BrokerPaper::Live ? "a LIVE account on a paper port" : "a paper account on a live port")
                                  << cfg_.port << "- treated as Unknown: it can never trade. Check which TWS or Gateway this port reaches.";
    publish("connected", cfg_.is_remote() ? "Remote connection: data only, trading is disabled." : QString());
    for (const auto& fn : ready_callbacks_) fn(*conn_);
}

void IbClient::on_closed(const QString& reason, bool protocol_error) {
    lost(reason, protocol_error);
}

void IbClient::lost(const QString& reason, bool protocol_error) {
    if (!running_) return;
    if (bucket_) bucket_->clear();  // nothing queued for this connection is sent on the next one
    heartbeat_timer_->stop();
    heartbeat_timeout_->stop();
    for (const auto& fn : lost_callbacks_) fn();
    if (protocol_error) {
        reconnect_->on_refused();
        state_ = State::Refused;
        qWarning().noquote() << "IB: refused:" << reason;
        publish("refused", reason);
    } else {
        state_ = State::Disconnected;
        qWarning().noquote() << "IB: disconnected:" << reason;
        publish("disconnected", reason);
    }
    schedule_reconnect();
}

void IbClient::schedule_reconnect() {
    if (!reconnect_timer_) return;
    const int delay = reconnect_->next_delay_ms();
    if (delay < 0) return;
    reconnect_timer_->start(delay);
}

}  // namespace swa::ib
