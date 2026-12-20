// SPDX-License-Identifier: Apache-2.0
// Alpaca stock stream: the WebSocket protocol (docs.alpaca.markets, "WebSocket Stream" and
// "Real-time Stock Data"). Connect, wait for [{"T":"success","msg":"connected"}], authenticate with
// {"action":"auth","key","secret"}, then send incremental subscribe/unsubscribe messages. Frames are
// MessagePack ("Content-Type: application/msgpack"), arrays of messages keyed by "T": t trade,
// q quote, b minute bar, u updated bar, d daily bar, c correction, x cancel/error, plus success,
// error and subscription control messages.
#include <QDateTime>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimeZone>
#include <QSet>
#include <QWebSocket>

#include <cmath>

#include "alpaca/alpaca_providers.hpp"
#include "base/base.hpp"
#include "market/sip.hpp"

namespace swa::alpaca {

using market::msgpack::Value;
using market::msgpack::Writer;

namespace {


}  // namespace

// JSON frames (Content-Type application/json, or an error before the content type applies) are
// converted to the same value tree as MessagePack frames.
Value json_to_value(const QJsonValue& j) {
    Value v;
    switch (j.type()) {
    case QJsonValue::Bool: v.type = Value::Type::Bool; v.b = j.toBool(); break;
    case QJsonValue::Double: v.type = Value::Type::Float; v.f = j.toDouble(); break;
    case QJsonValue::String: v.type = Value::Type::Str; v.bytes = j.toString().toUtf8(); break;
    case QJsonValue::Array:
        v.type = Value::Type::Array;
        for (const auto& e : j.toArray()) v.array.push_back(json_to_value(e));
        break;
    case QJsonValue::Object: {
        v.type = Value::Type::Map;
        const auto o = j.toObject();
        for (auto it = o.begin(); it != o.end(); ++it) {
            Value k;
            k.type = Value::Type::Str;
            k.bytes = it.key().toUtf8();
            v.map.push_back(k);
            v.map.push_back(json_to_value(it.value()));
        }
        break;
    }
    default: break;
    }
    return v;
}

namespace {

double d(const Value* v) { return v ? v->to_double(kNaN) : kNaN; }
QString str(const Value* v) { return v ? v->to_string() : QString(); }
Millis ms(const Value* v) { return v ? v->to_millis() : 0; }

}  // namespace

QStringList AlpacaLiveProvider::channel_names(std::uint8_t ch) {
    QStringList out;
    if (ch & market::Trades) out << "trades";
    if (ch & market::Quotes) out << "quotes";
    if (ch & market::SessionBar) out << "dailyBars";
    if (ch & market::FinalBars) out << "bars" << "updatedBars";
    return out;
}

AlpacaLiveProvider::AlpacaLiveProvider(AlpacaRest& rest, hub::DataHub& hub, market::MarketCalendar& cal, QObject* parent)
    : QObject(parent), rest_(rest), hub_(hub), cal_(cal) {
    // Options stream on their own connection; local greeks use the underlying's last price from this
    // (stock) stream, which the chain keeps live with its ChainUnderlying demand.
    options_ = std::make_unique<AlpacaOptionStream>(rest_, hub_, cal_, [this](const QString& sym) {
        std::lock_guard l(m_);
        return last_price_.value(sym, kNaN);
    });
    options_->set_pools_listener([this] { pools_changed(); });
}

AlpacaLiveProvider::~AlpacaLiveProvider() { stop(); }

QVector<market::ResourcePool> AlpacaLiveProvider::pools() const {
    return {{"stock_symbols", capacity()}, {"option_quotes", options_->capacity()}};
}

int AlpacaLiveProvider::capacity() const {
    std::lock_guard l(m_);
    if (refused_) return 0;
    if (learned_capacity_ >= 0) return learned_capacity_;
    return rest_.config().stock_symbol_capacity();
}

bool AlpacaLiveProvider::refused() const {
    std::lock_guard l(m_);
    return refused_;
}

QString AlpacaLiveProvider::state() const {
    std::lock_guard l(m_);
    return state_;
}

QHash<InstrumentId, market::SubState> AlpacaLiveProvider::states() const {
    std::lock_guard l(m_);
    QHash<InstrumentId, market::SubState> out;
    for (auto it = subs_.begin(); it != subs_.end(); ++it) out.insert(it.key(), it->state);
    const auto opts = options_->states();
    for (auto it = opts.begin(); it != opts.end(); ++it) out.insert(it.key(), it.value());
    return out;
}

InstrumentId AlpacaLiveProvider::id_of(const QString& symbol) const {
    std::lock_guard l(m_);
    return by_symbol_.value(symbol, 0);
}

// ================================================================ demand (GUI thread)
void AlpacaLiveProvider::apply(const market::DemandDiff& in_diff) {
    // Options go to the option stream; the rest of the diff is the stock stream's.
    market::DemandDiff diff;
    diff.generation = in_diff.generation;
    QVector<market::LiveDemand> opt_upserts;
    QVector<InstrumentId> opt_removed;
    for (const auto& d : in_diff.added) (d.instrument.is_option() ? opt_upserts : diff.added).push_back(d);
    for (const auto& d : in_diff.changed) (d.instrument.is_option() ? opt_upserts : diff.changed).push_back(d);
    for (auto id : in_diff.removed) (options_->owns(id) ? opt_removed : diff.removed).push_back(id);
    if (!opt_upserts.isEmpty() || !opt_removed.isEmpty() || in_diff.generation != 0) options_->apply(opt_upserts, opt_removed, in_diff.generation);
    QHash<QString, QStringList> sub, unsub;
    QStringList need_prev;
    QVector<InstrumentId> gone;
    {
        std::lock_guard l(m_);
        generation_ = std::max(generation_, diff.generation);
        auto add_channels = [&](QHash<QString, QStringList>& into, const QString& sym, std::uint8_t ch) {
            for (const auto& name : channel_names(ch)) into[name] << sym;
        };
        for (const auto& dm : diff.added) {
            const QString sym = dm.instrument.symbol();
            Sub s{dm.instrument.id, sym, dm.channels, market::SubState::Desired};
            if (auto old = subs_.find(dm.instrument.id); old != subs_.end()) {  // re-added: only the difference
                add_channels(unsub, sym, std::uint8_t(old->channels & ~dm.channels));
                add_channels(sub, sym, std::uint8_t(dm.channels & ~old->channels));
            } else {
                add_channels(sub, sym, dm.channels);
            }
            subs_.insert(dm.instrument.id, s);
            by_symbol_.insert(sym, dm.instrument.id);
            if ((dm.channels & market::SessionBar) && !prev_close_.contains(sym)) need_prev << sym;
        }
        for (const auto& dm : diff.changed) {
            auto it = subs_.find(dm.instrument.id);
            const QString sym = dm.instrument.symbol();
            const std::uint8_t old = it == subs_.end() ? 0 : it->channels;
            add_channels(sub, sym, std::uint8_t(dm.channels & ~old));
            add_channels(unsub, sym, std::uint8_t(old & ~dm.channels));
            if (it == subs_.end()) {
                subs_.insert(dm.instrument.id, Sub{dm.instrument.id, sym, dm.channels, market::SubState::Desired});
                by_symbol_.insert(sym, dm.instrument.id);
            } else {
                it->channels = dm.channels;
            }
            if ((dm.channels & market::SessionBar) && !prev_close_.contains(sym)) need_prev << sym;
        }
        for (auto id : diff.removed) {
            auto it = subs_.find(id);
            if (it == subs_.end()) continue;
            add_channels(unsub, it->symbol, it->channels);
            by_symbol_.remove(it->symbol);
            subs_.erase(it);
            gone.push_back(id);
        }
    }
    for (auto id : gone) hub_.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, "off", {}});
    if (running_ && (!sub.isEmpty() || !unsub.isEmpty()))
        feed_.post([this, sub, unsub] {
            if (!authenticated_) return;  // sent in full after authentication
            if (!unsub.isEmpty()) send_subscription(false, unsub);
            if (!sub.isEmpty()) send_subscription(true, sub);
        });
    if (!need_prev.isEmpty()) fetch_previous_close(need_prev);
    publish_status();
}

void AlpacaLiveProvider::fetch_previous_close(const QStringList& symbols) {
    // One multi-symbol snapshot call when symbols are first subscribed: the dailyBars channel has no
    // previous close.
    QPointer<AlpacaLiveProvider> self(this);
    rest_.snapshots(symbols, market::PanelRefresh, [self](QVector<Snapshot> snaps, market::FetchError) {
        if (!self) return;
        quint64 gen;
        QVector<QPair<InstrumentId, Snapshot>> found;
        {
            std::lock_guard l(self->m_);
            gen = self->generation_;
            for (const auto& s : snaps) {
                if (std::isfinite(s.previous_close)) self->prev_close_.insert(s.symbol, s.previous_close);
                if (std::isfinite(s.last) && !self->last_price_.contains(s.symbol)) self->last_price_.insert(s.symbol, s.last);
                if (auto id = self->by_symbol_.value(s.symbol, 0)) found.push_back({id, s});
            }
        }
        for (const auto& [id, s] : found) {
            hub::SessionStats st;
            st.instrument = id;
            st.open = s.open;
            st.high = s.high;
            st.low = s.low;
            st.last = std::isfinite(s.last) ? s.last : s.close;
            st.volume = s.volume;
            st.previous_close = s.previous_close;
            st.time = s.last_time;
            st.origin = hub::FieldOrigin::Snapshot;
            st.provider = kId;
            st.generation = gen;
            self->hub_.publish(hub::SessionTopic{id}, st);
        }
    });
}

void AlpacaLiveProvider::snapshot(const QVector<Instrument>& all, std::uint8_t missing, Millis,
                                  std::function<void(QVector<market::SnapshotResult>)> all_done) {
    // Option contracts use the option snapshots endpoint; one `done` for the whole batch.
    QVector<Instrument> batch, opts;
    for (const auto& in : all) (in.is_option() ? opts : batch).push_back(in);
    auto parts = std::make_shared<std::pair<int, QVector<market::SnapshotResult>>>(int(!batch.isEmpty()) + int(!opts.isEmpty()), QVector<market::SnapshotResult>{});
    auto done = [parts, all_done](QVector<market::SnapshotResult> r) {
        parts->second += r;
        if (--parts->first == 0) all_done(parts->second);
    };
    if (parts->first == 0) {
        QMetaObject::invokeMethod(this, [all_done] { all_done({}); }, Qt::QueuedConnection);
        return;
    }
    if (!opts.isEmpty()) options_->snapshot(opts, done);
    if (batch.isEmpty()) return;
    QStringList symbols;
    for (const auto& in : batch) symbols << in.symbol();
    QPointer<AlpacaLiveProvider> self(this);
    rest_.snapshots(symbols, market::PanelRefresh, [self, batch, missing, done](QVector<Snapshot> snaps, market::FetchError err) {
        if (!self) return;
        QHash<QString, Snapshot> by;
        for (const auto& s : snaps) by.insert(s.symbol, s);
        quint64 gen;
        {
            std::lock_guard l(self->m_);
            gen = self->generation_;
            for (const auto& s : snaps) {
                if (std::isfinite(s.previous_close)) self->prev_close_.insert(s.symbol, s.previous_close);
                if (std::isfinite(s.last) && !self->last_price_.contains(s.symbol)) self->last_price_.insert(s.symbol, s.last);
            }
        }
        QVector<market::SnapshotResult> results;
        const Millis now = now_ms();
        for (const auto& in : batch) {
            market::SnapshotResult r;
            r.id = in.id;
            r.completed_at = now;
            auto it = by.find(in.symbol());
            if (it == by.end()) {
                r.ok = false;
                r.error = err != market::FetchError::None ? err : market::FetchError::UnknownSymbol;
                results.push_back(r);
                continue;
            }
            r.ok = true;
            const Snapshot& s = *it;
            if ((missing & market::Trades) && std::isfinite(s.last)) {
                hub::TradeEvent t;
                t.instrument = in.id;
                t.price = s.last;  // the last price that counts (SIP rules)
                t.size = s.last_size;
                t.updates = hub::TradeUpdatesLast;
                t.time = s.last_time;
                t.origin = hub::FieldOrigin::Snapshot;
                t.provider = kId;
                t.generation = gen;
                self->hub_.publish(hub::TradeTopic{in.id}, t);
            }
            if ((missing & market::Quotes) && (std::isfinite(s.bid) || std::isfinite(s.ask))) {
                hub::QuoteEvent q;
                q.instrument = in.id;
                q.bid = s.bid;
                q.ask = s.ask;
                q.bid_size = s.bid_size;
                q.ask_size = s.ask_size;
                q.time = s.quote_time;
                q.origin = hub::FieldOrigin::Snapshot;
                q.provider = kId;
                q.generation = gen;
                self->hub_.publish(hub::QuoteTopic{in.id}, q);
            }
            if (missing & market::SessionBar) {
                hub::SessionStats st;
                st.instrument = in.id;
                st.open = s.open;
                st.high = s.high;
                st.low = s.low;
                st.last = std::isfinite(s.last) ? s.last : s.close;
                st.volume = s.volume;
                st.previous_close = s.previous_close;
                st.time = s.last_time;
                st.origin = hub::FieldOrigin::Snapshot;
                st.provider = kId;
                st.generation = gen;
                self->hub_.publish(hub::SessionTopic{in.id}, st);
            }
            results.push_back(r);
        }
        QMetaObject::invokeMethod(self.data(), [done, results] { done(results); }, Qt::QueuedConnection);
    });
}

// ================================================================ connection
void AlpacaLiveProvider::start() {
    if (running_) return;
    if (!rest_.config().has_keys()) {
        set_state("off", "no Alpaca API key");
        return;
    }
    running_ = true;
    options_->set_running(true);
    activity_.begin("streaming Alpaca market data");
    feed_.start(
        [this](QObject* ctx) {
            reconnect_ = std::make_unique<market::ReconnectPolicy>(reconnect_rules_);
            ws_ = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, ctx);
            reconnect_timer_ = new QTimer(ctx);
            reconnect_timer_->setSingleShot(true);
            QObject::connect(reconnect_timer_, &QTimer::timeout, ctx, [this] { connect_socket(); });
            ping_timer_ = new QTimer(ctx);
            QObject::connect(ping_timer_, &QTimer::timeout, ctx, [this] {
                if (!ws_ || ws_->state() != QAbstractSocket::ConnectedState) return;
                // No pong for three intervals (e.g. after sleep): the connection is dead.
                if (last_pong_ && now_ms() - last_pong_ > 3LL * ping_ms_) {
                    qWarning().noquote() << "Alpaca stream: no answer to pings; reconnecting";
                    ws_->abort();
                    return;
                }
                ws_->ping();
            });
            QObject::connect(ws_, &QWebSocket::pong, ctx, [this](quint64, const QByteArray&) { last_pong_ = now_ms(); });
            QObject::connect(ws_, &QWebSocket::binaryMessageReceived, ctx, [this](const QByteArray& f) { on_binary(f); });
            QObject::connect(ws_, &QWebSocket::textMessageReceived, ctx, [this](const QString& t) { on_text(t); });
            QObject::connect(ws_, &QWebSocket::disconnected, ctx, [this] {
                const bool was = authenticated_;
                authenticated_ = false;
                ping_timer_->stop();
                {
                    std::lock_guard l(m_);
                    for (auto& s : subs_) s.state = market::SubState::Desired;
                }
                if (was) publish_feed("offline", "Alpaca stream disconnected");
                if (!running_) return;
                if (!refused()) set_state("disconnected", "reconnecting");
                schedule_reconnect();
            });
            connect_socket();
        },
        [this] {
            if (reconnect_timer_) reconnect_timer_->stop();
            if (ping_timer_) ping_timer_->stop();
            if (ws_) {
                ws_->disconnect();
                ws_->abort();
            }
            ws_ = nullptr;
            reconnect_timer_ = nullptr;
            ping_timer_ = nullptr;
            authenticated_ = false;
        });
}

void AlpacaLiveProvider::stop() {
    if (!running_) return;
    running_ = false;
    options_->set_running(false);
    feed_.stop();
    activity_.end();
    publish_feed("off", {});
    set_state("off");
}

void AlpacaLiveProvider::connect_socket() {
    if (!ws_ || !running_) return;
    authenticated_ = false;
    if (!refused()) set_state("connecting");
    QNetworkRequest req{QUrl(rest_.config().stream_url())};
    req.setRawHeader("Content-Type", "application/msgpack");
    qInfo().noquote() << "Alpaca stream: connecting to" << rest_.config().stream_url();
    ws_->open(req);
}

void AlpacaLiveProvider::schedule_reconnect() {
    if (!reconnect_ || !reconnect_timer_) return;
    const int delay = reconnect_->next_delay_ms();
    if (delay < 0) {
        qWarning().noquote() << "Alpaca stream: not reconnecting (refused); change the settings to try again";
        return;
    }
    reconnect_timer_->start(delay);
}

void AlpacaLiveProvider::on_binary(const QByteArray& frame) {
    const auto r = market::msgpack::decode(frame);
    if (!r.value) {
        qWarning().noquote() << "Alpaca stream: undecodable frame (" << r.error << ")";
        return;
    }
    if (r.value->is_array())
        for (const auto& m : r.value->array) handle(m);
    else handle(*r.value);
}

void AlpacaLiveProvider::on_text(const QString& text) {
    const auto doc = QJsonDocument::fromJson(text.toUtf8());
    const Value v = json_to_value(doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object()));
    if (v.is_array())
        for (const auto& m : v.array) handle(m);
    else handle(v);
}

void AlpacaLiveProvider::send_auth() {
    Writer w;
    w.map(3).str("action").str("auth").str("key").str(rest_.config().key_id).str("secret").str(rest_.config().secret);
    ws_->sendBinaryMessage(w.bytes());
}

void AlpacaLiveProvider::send_subscription(bool subscribe, const QHash<QString, QStringList>& by_channel) {
    if (!ws_ || by_channel.isEmpty()) return;
    Writer w;
    w.map(std::uint32_t(1 + by_channel.size()));
    w.str("action").str(subscribe ? "subscribe" : "unsubscribe");
    for (auto it = by_channel.begin(); it != by_channel.end(); ++it) {
        w.str(it.key());
        QStringList syms = it.value();
        syms.removeDuplicates();
        w.array(std::uint32_t(syms.size()));
        for (const auto& s : syms) w.str(s);
    }
    ws_->sendBinaryMessage(w.bytes());
    ++sent_messages_;
}

void AlpacaLiveProvider::resubscribe_all() {
    QHash<QString, QStringList> by;
    {
        std::lock_guard l(m_);
        for (const auto& s : subs_)
            for (const auto& name : channel_names(s.channels)) by[name] << s.symbol;
    }
    send_subscription(true, by);
}

void AlpacaLiveProvider::handle(const Value& msg) {
    const QString type = str(msg.find("T"));
    if (type == "t") {
        const auto id = id_of(str(msg.find("S")));
        if (!id) return;
        hub::TradeEvent e;
        e.instrument = id;
        e.price = d(msg.find("p"));
        e.size = d(msg.find("s"));
        e.time = ms(msg.find("t"));
        e.provider = kId;
        // Sale conditions and tape decide what the trade may update (SIP rules).
        QStringList conds;
        if (const Value* c = msg.find("c"); c && c->is_array())
            for (const auto& x : c->array) conds << x.to_string();
        const QString tape = str(msg.find("z"));
        e.updates = market::sip_trade_flags(tape.isEmpty() ? QChar() : tape.at(0), conds);
        const QString sym = str(msg.find("S"));
        {
            std::lock_guard l(m_);
            e.generation = generation_;
            if ((e.updates & hub::TradeUpdatesLast) && std::isfinite(e.price)) last_price_.insert(sym, e.price);
            if ((e.updates & hub::TradeUpdatesSessionLast) && std::isfinite(e.price) && e.time > session_last_time_.value(sym, 0))
                session_last_time_.insert(sym, e.time);
            e.last = last_price_.value(sym, kNaN);
        }
        hub_.publish(hub::TradeTopic{id}, e);
    } else if (type == "q") {
        const auto id = id_of(str(msg.find("S")));
        if (!id) return;
        hub::QuoteEvent q;
        q.instrument = id;
        q.bid = d(msg.find("bp"));
        q.ask = d(msg.find("ap"));
        q.bid_size = d(msg.find("bs"));
        q.ask_size = d(msg.find("as"));
        if (q.bid == 0) q.bid = kNaN;
        if (q.ask == 0) q.ask = kNaN;
        q.time = ms(msg.find("t"));
        q.provider = kId;
        {
            std::lock_guard l(m_);
            q.generation = generation_;
        }
        hub_.publish(hub::QuoteTopic{id}, q);
    } else if (type == "b" || type == "u") {
        const auto id = id_of(str(msg.find("S")));
        if (!id) return;
        hub::LiveBar lb;
        lb.instrument = id;
        lb.bar.t = ms(msg.find("t"));
        lb.bar.t_end = lb.bar.t + 60000;
        lb.bar.o = d(msg.find("o"));
        lb.bar.h = d(msg.find("h"));
        lb.bar.l = d(msg.find("l"));
        lb.bar.c = d(msg.find("c"));
        lb.bar.v = d(msg.find("v"));
        lb.closed = true;
        lb.final = true;  // "u" authoritatively replaces the stored minute
        lb.feed = rest_.config().effective_feed();
        lb.provider = kId;
        {
            std::lock_guard l(m_);
            lb.generation = generation_;
        }
        if (lb.bar.t > 0 && std::isfinite(lb.bar.c)) hub_.publish(hub::LiveBarTopic{id}, lb);
    } else if (type == "d") {
        const QString sym = str(msg.find("S"));
        const auto id = id_of(sym);
        if (!id) return;
        hub::SessionStats st;
        st.instrument = id;
        st.open = d(msg.find("o"));
        st.high = d(msg.find("h"));
        st.low = d(msg.find("l"));
        st.last = d(msg.find("c"));
        st.volume = d(msg.find("v"));
        // The bar covers every trade so far (as_of), but its close is the latest trade that set the session close.
        // After hours that is the regular close, not the clock: with the clock's time the close would replace the
        // after-hours last price. Unknown (no such trade streamed yet) is 0, which never replaces a known last price.
        st.as_of = now_ms();
        const Millis t = ms(msg.find("t"));
        if (t) st.session_open_time = cal_.daily_bar_time("US", QDateTime::fromMSecsSinceEpoch(t, QTimeZone::UTC).date());
        st.provider = kId;
        {
            std::lock_guard l(m_);
            st.time = session_last_time_.value(sym, 0);
            st.previous_close = prev_close_.value(sym, kNaN);
            st.generation = generation_;
        }
        hub_.publish(hub::SessionTopic{id}, st);
    } else if (type == "c" || type == "x") {
        // A corrected or cancelled trade: the minute it fell in is fetched again.
        const auto id = id_of(str(msg.find("S")));
        if (!id) return;
        const Millis t = ms(msg.find("t"));
        if (!t) return;
        hub::LiveBar lb;
        lb.instrument = id;
        lb.refetch = true;
        lb.bar.t = t / 60000 * 60000;
        lb.bar.t_end = lb.bar.t + 60000;
        lb.feed = rest_.config().effective_feed();
        lb.provider = kId;
        {
            std::lock_guard l(m_);
            lb.generation = generation_;
        }
        hub_.publish(hub::LiveBarTopic{id}, lb);
    } else if (type == "success") {
        const QString m = str(msg.find("msg"));
        if (m == "connected") {
            send_auth();
        } else if (m == "authenticated") {
            authenticated_ = true;
            reconnect_->on_connected();
            last_pong_ = now_ms();
            ping_timer_->start(ping_ms_);
            bool was_refused;
            {
                std::lock_guard l(m_);
                was_refused = refused_;
                refused_ = false;
            }
            set_state("connected");
            qInfo().noquote() << "Alpaca stream: authenticated (" << rest_.config().effective_feed() << ")";
            if (was_refused) pools_changed();
            resubscribe_all();
        }
    } else if (type == "subscription") {
        QSet<QString> listed;
        for (std::size_t k = 0; k + 1 < msg.map.size(); k += 2) {
            const Value& v = msg.map[k + 1];
            if (!v.is_array()) continue;
            for (const auto& s : v.array) listed.insert(s.to_string());
        }
        QVector<InstrumentId> now_live;
        {
            std::lock_guard l(m_);
            for (auto& s : subs_)
                if (listed.contains(s.symbol) && s.state != market::SubState::Acknowledged) {
                    s.state = market::SubState::Acknowledged;
                    now_live.push_back(s.id);
                }
        }
        for (auto id : now_live) hub_.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, "live", {}});
        publish_status();
    } else if (type == "error") {
        handle_error(int(msg.find("code") ? msg.find("code")->to_int() : 0), str(msg.find("msg")));
    }
}

void AlpacaLiveProvider::handle_error(int code, const QString& text) {
    qWarning().noquote() << "Alpaca stream error" << code << text;
    switch (code) {
    case 402:  // auth failed: no reconnect until the key changes
        {
            std::lock_guard l(m_);
            refused_ = true;
        }
        reconnect_->on_refused();
        reconnect_ = std::make_unique<market::ReconnectPolicy>(market::ReconnectPolicy::Rules{1000, 60000, 2.0, 0, 0});
        reconnect_->on_refused();
        set_state("refused", "Alpaca rejected the API key (" + market::fetch_error_text(market::FetchError::Auth) + ")");
        pools_changed();
        if (ws_) ws_->close();
        break;
    case 406:  // connection limit: someone else streams with this account; retry slowly
        {
            std::lock_guard l(m_);
            refused_ = true;
        }
        reconnect_->on_refused();
        set_state("refused", "Alpaca stream in use elsewhere (connection limit); retrying every minute");
        publish_feed("refused", "Alpaca stream in use elsewhere");
        pools_changed();
        if (ws_) ws_->close();
        break;
    case 405: {  // symbol limit: learn the capacity; the overflow goes to snapshots
        int acked = 0;
        {
            std::lock_guard l(m_);
            for (const auto& s : subs_)
                if (s.state == market::SubState::Acknowledged) ++acked;
            learned_capacity_ = acked;
        }
        qWarning().noquote() << "Alpaca stream: symbol limit reached; capacity lowered to" << acked;
        pools_changed();
        break;
    }
    case 407:  // slow client: reconnect; the gap is reconciled when the stream is live again
        if (ws_) ws_->abort();
        break;
    case 409: {  // insufficient subscription: the feed isn't entitled
        const QString feed = rest_.config().effective_feed();
        QPointer<AlpacaRest> rest(&rest_);
        QMetaObject::invokeMethod(&rest_, [rest, feed] {
            if (rest) rest->set_not_entitled(feed, "stream error 409: insufficient subscription");
        }, Qt::QueuedConnection);
        {
            std::lock_guard l(m_);
            refused_ = true;
        }
        reconnect_ = std::make_unique<market::ReconnectPolicy>(market::ReconnectPolicy::Rules{1000, 60000, 2.0, 0, 0});
        reconnect_->on_refused();
        set_state("refused", "the Alpaca plan doesn't include the " + feed + " feed (not entitled)");
        pools_changed();
        if (ws_) ws_->close();
        break;
    }
    default: break;
    }
}

void AlpacaLiveProvider::pools_changed() {
    std::function<void()> fn;
    {
        std::lock_guard l(m_);
        fn = pools_listener_;
    }
    if (fn) fn();
    publish_status();
}

void AlpacaLiveProvider::set_state(const QString& state, const QString& message) {
    {
        std::lock_guard l(m_);
        if (state_ == state && message_ == message) return;
        state_ = state;
        message_ = message;
    }
    const QString global = state == "connected" ? "live" : state == "refused" ? "refused" : state == "off" ? "off" : "connecting";
    hub_.publish(hub::FeedStatusTopic{0}, hub::FeedStatus{0, global, message.isEmpty() ? "Alpaca " + rest_.config().effective_feed() : message});
    publish_status();
}

void AlpacaLiveProvider::publish_feed(const QString& state, const QString& message) {
    QVector<InstrumentId> ids;
    {
        std::lock_guard l(m_);
        ids = subs_.keys().toVector();
    }
    for (auto id : ids) hub_.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, state, message});
}

void AlpacaLiveProvider::publish_status() {
    hub::BrokerStatus st;
    st.broker = kId;
    st.feed = rest_.config().effective_feed();
    {
        std::lock_guard l(m_);
        st.state = state_;
        st.message = message_;
        st.lines_used = int(subs_.size());
        st.accounts = accounts_;
    }
    st.lines_capacity = capacity();
    hub_.publish(hub::BrokerStatusTopic{kId}, st);
}

void AlpacaLiveProvider::set_accounts(QVector<hub::BrokerAccountStatus> accounts) {
    {
        std::lock_guard l(m_);
        accounts_ = std::move(accounts);
    }
    publish_status();
}

}  // namespace swa::alpaca
