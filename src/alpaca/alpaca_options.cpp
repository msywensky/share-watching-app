// SPDX-License-Identifier: Apache-2.0
// Alpaca options (docs/ib-alpaca-trading-plan.md, Phase 3 items 1-2), written from Alpaca's public
// documentation: "Get Option Contracts" (/v2/options/contracts), "Snapshots" (Option,
// /v1beta1/options/snapshots) and "Real-time Option Data" (wss .../v1beta1/{feed}: MessagePack
// only, quotes q {S,t,bx,bp,bs,ax,ap,as,c} and trades t {S,t,x,p,s,c}; error 412 for JSON, 413 for
// a `*` quote subscription, plus the general stream errors 402, 405, 406, 409).
#include <QDateTime>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QNetworkRequest>
#include <QPointer>
#include <QSet>
#include <QWebSocket>

#include <cmath>

#include "alpaca/alpaca_providers.hpp"
#include "market/black_scholes.hpp"
#include "market/registry.hpp"
#include "market/symbology.hpp"

namespace swa::alpaca {

using market::FetchError;
using market::msgpack::Value;
using market::msgpack::Writer;

namespace {
Millis now_ms() { return QDateTime::currentMSecsSinceEpoch(); }
double num(const Value* v) { return v ? v->to_double(kNaN) : kNaN; }
QString text(const Value* v) { return v ? v->to_string() : QString(); }
Millis stamp(const Value* v) { return v ? v->to_millis() : 0; }
QString underlying_of_root(QString root) {  // adjusted roots end in a digit (AAPL1 -> AAPL)
    while (!root.isEmpty() && root.back().isDigit()) root.chop(1);
    return root;
}
}  // namespace

std::optional<LocalGreeks> local_greeks(double spot, double strike, double years, double rate, bool call, double mid) {
    if (!(spot > 0) || !(strike > 0) || !(years > 0) || !(mid > 0)) return std::nullopt;
    market::bs::Inputs in{spot, strike, years, rate, 0, call};
    const auto iv = market::bs::implied_vol(in, mid);
    if (!iv) return std::nullopt;
    in.vol = *iv;
    const auto g = market::bs::greeks(in);
    if (!g) return std::nullopt;
    return LocalGreeks{*iv, g->delta, g->gamma, g->theta_per_day, g->vega_per_point, g->price};
}

// ================================================================ REST: option snapshots
void AlpacaRest::option_snapshots(const QStringList& symbols, int priority, std::function<void(QVector<OptionSnapshot>, FetchError)> done) {
    if (symbols.isEmpty()) {
        done({}, FetchError::None);
        return;
    }
    struct State {
        std::mutex m;
        QVector<OptionSnapshot> out;
        FetchError error{FetchError::None};
        int pending{0};
    };
    auto st = std::make_shared<State>();
    QVector<QStringList> batches;
    for (int i = 0; i < symbols.size(); i += kOptionSnapshotBatch) batches.push_back(symbols.mid(i, kOptionSnapshotBatch));
    st->pending = int(batches.size());
    for (const auto& b : batches) {
        QUrlQuery q;
        q.addQueryItem("symbols", b.join(','));
        q.addQueryItem("feed", cfg_.option_feed());
        pager_.run(Endpoint::OptionSnapshots, q, priority, QString("option snapshots %1 contracts").arg(b.size()),
                   [st](const QByteArray& body) {
                       auto page = parse_option_snapshots(body);
                       std::lock_guard l(st->m);
                       st->out += page.snapshots;
                       return page.next_page;
                   },
                   [st, done](const market::HttpResponse& last, int) {
                       bool finished = false;
                       QVector<OptionSnapshot> out;
                       FetchError err;
                       {
                           std::lock_guard l(st->m);
                           if (last.status != 200) st->error = map_http(last.status, last.body);
                           finished = --st->pending == 0;
                           out = st->out;
                           err = st->error;
                       }
                       if (finished) done(out, err);
                   });
    }
}

// ================================================================ chain provider
void AlpacaOptionChainProvider::expiries(const Instrument& underlying, quint64 generation, std::function<void(market::ChainSpec)> done) {
    const QDate today = cal_.trading_date("USOPT", now_ms());
    QUrlQuery q;
    q.addQueryItem("underlying_symbols", underlying.symbol());
    q.addQueryItem("status", "active");
    // Without an upper bound the endpoint returns only contracts expiring before the next weekend.
    q.addQueryItem("expiration_date_gte", today.toString(Qt::ISODate));
    q.addQueryItem("expiration_date_lte", today.addDays(kHorizonDays).toString(Qt::ISODate));
    struct Acc {
        std::mutex m;
        QSet<QDate> expiries;
        QSet<double> strikes;
        QVector<market::OptionRoot> roots;
        QSet<QString> seen_roots;
    };
    auto acc = std::make_shared<Acc>();
    const QString und = underlying.symbol();
    rest_.pager().run(Endpoint::OptionContracts, q, market::Interactive, "option expiries " + und,
                      [acc](const QByteArray& body) {
                          auto page = parse_option_contracts(body);
                          std::lock_guard l(acc->m);
                          for (const auto& c : page.contracts) {
                              const auto& in = c.contract.instrument;
                              acc->expiries.insert(in.expiry);
                              acc->strikes.insert(in.strike);
                              if (!acc->seen_roots.contains(in.option_root)) {
                                  acc->seen_roots.insert(in.option_root);
                                  acc->roots.push_back({in.option_root, in.multiplier, c.standard()});
                              }
                          }
                          return page.next_page;
                      },
                      [acc, done, generation](const market::HttpResponse& last, int) {
                          market::ChainSpec spec;
                          spec.provider = kId;
                          spec.generation = generation;
                          if (last.status != 200) {
                              spec.error = map_http(last.status, last.body, &spec.message);
                              qWarning().noquote() << "Alpaca option contracts failed:" << spec.message;
                              done(spec);
                              return;
                          }
                          std::lock_guard l(acc->m);
                          spec.expiries = QVector<QDate>(acc->expiries.begin(), acc->expiries.end());
                          spec.strikes = QVector<double>(acc->strikes.begin(), acc->strikes.end());
                          std::sort(spec.expiries.begin(), spec.expiries.end());
                          std::sort(spec.strikes.begin(), spec.strikes.end());
                          spec.roots = acc->roots;
                          done(spec);
                      });
}

void AlpacaOptionChainProvider::contracts(const Instrument& underlying, const QDate& expiry, const QString& root, quint64 generation,
                                          std::function<void(market::ChainContracts)> done) {
    QUrlQuery q;
    q.addQueryItem("underlying_symbols", underlying.symbol());
    q.addQueryItem("status", "active");
    q.addQueryItem("expiration_date", expiry.toString(Qt::ISODate));
    if (!root.isEmpty()) q.addQueryItem("root_symbol", root);
    auto acc = std::make_shared<std::pair<std::mutex, QVector<OptionContractInfo>>>();
    store::UserStore* user = user_;
    rest_.pager().run(Endpoint::OptionContracts, q, market::Interactive,
                      QString("option contracts %1 %2").arg(underlying.symbol(), expiry.toString(Qt::ISODate)),
                      [acc](const QByteArray& body) {
                          auto page = parse_option_contracts(body);
                          std::lock_guard l(acc->first);
                          acc->second += page.contracts;
                          return page.next_page;
                      },
                      [acc, done, generation, user](const market::HttpResponse& last, int) {
                          market::ChainContracts r;
                          r.generation = generation;
                          if (last.status != 200) {
                              r.error = map_http(last.status, last.body, &r.message);
                              qWarning().noquote() << "Alpaca option contracts failed:" << r.message;
                              done(r);
                              return;
                          }
                          QVector<store::BrokerContractRow> rows;
                          {
                              std::lock_guard l(acc->first);
                              for (const auto& c : acc->second) {
                                  r.contracts.push_back(c.contract);
                                  rows.push_back({kId, c.contract.instrument.code, c.asset_id, c.tradable,
                                                  QJsonObject{{"root", c.contract.instrument.option_root}, {"underlying", c.underlying},
                                                              {"standard", c.standard()}},
                                                  0});
                              }
                          }
                          // Alpaca's asset ids (needed for orders later) go to broker_contract, a cache.
                          if (user && !rows.isEmpty()) market::BrokerContractCache(*user).put_many(rows);
                          done(r);
                      });
}

// ================================================================ option stream
QStringList AlpacaOptionStream::channel_names(std::uint8_t ch) {
    QStringList out;
    if (ch & market::Quotes) out << "quotes";
    if (ch & market::Trades) out << "trades";
    return out;
}

AlpacaOptionStream::AlpacaOptionStream(AlpacaRest& rest, hub::DataHub& hub, market::MarketCalendar& cal, UnderlyingPrice und_price,
                                       QObject* parent)
    : QObject(parent), rest_(rest), hub_(hub), cal_(cal), und_price_(std::move(und_price)) {
    cross_timer_.setInterval(kCrossCheckMs);
    connect(&cross_timer_, &QTimer::timeout, this, &AlpacaOptionStream::cross_check);
}

AlpacaOptionStream::~AlpacaOptionStream() { set_running(false); }

int AlpacaOptionStream::capacity() const {
    std::lock_guard l(m_);
    if (refused_) return 0;
    if (learned_capacity_ >= 0) return learned_capacity_;
    return rest_.config().option_quote_capacity();
}

QString AlpacaOptionStream::state() const {
    std::lock_guard l(m_);
    return state_;
}

bool AlpacaOptionStream::connected() const {
    std::lock_guard l(m_);
    return state_ == "connected";
}

bool AlpacaOptionStream::owns(InstrumentId id) const {
    std::lock_guard l(m_);
    return subs_.contains(id);
}

QHash<InstrumentId, market::SubState> AlpacaOptionStream::states() const {
    std::lock_guard l(m_);
    QHash<InstrumentId, market::SubState> out;
    for (auto it = subs_.begin(); it != subs_.end(); ++it) out.insert(it.key(), it->state);
    return out;
}

void AlpacaOptionStream::set_pools_listener(std::function<void()> fn) {
    std::lock_guard l(m_);
    pools_listener_ = std::move(fn);
}

void AlpacaOptionStream::pools_changed() {
    std::function<void()> fn;
    {
        std::lock_guard l(m_);
        fn = pools_listener_;
    }
    if (fn) fn();
}

void AlpacaOptionStream::set_running(bool on) {
    if (on == running_) return;
    running_ = on;
    if (!on) {
        cross_timer_.stop();
        feed_.stop();
        set_state("off");
        return;
    }
    cross_timer_.start();
    bool any;
    {
        std::lock_guard l(m_);
        any = !subs_.isEmpty();
    }
    if (any) start_feed();
}

void AlpacaOptionStream::apply(const QVector<market::LiveDemand>& upserts, const QVector<InstrumentId>& removed, quint64 generation) {
    QHash<QString, QStringList> sub, unsub;
    {
        std::lock_guard l(m_);
        generation_ = std::max(generation_, generation);
        auto add = [](QHash<QString, QStringList>& into, const QString& sym, std::uint8_t ch) {
            for (const auto& n : channel_names(ch)) into[n] << sym;
        };
        for (const auto& d : upserts) {
            const Instrument& in = d.instrument;
            const std::uint8_t ch = std::uint8_t(d.channels & (market::Quotes | market::Trades)) | market::Quotes;
            auto it = subs_.find(in.id);
            if (it == subs_.end()) {
                Sub s;
                s.id = in.id;
                s.symbol = in.symbol();
                s.underlying = underlying_of_root(in.option_root);
                s.expiry = in.expiry;
                s.strike = in.strike;
                s.call = in.right == 'C';
                s.standard = !in.option_root.isEmpty() && !in.option_root.back().isDigit() && std::abs(in.multiplier - 100) < 1e-9;
                s.channels = ch;
                subs_.insert(in.id, s);
                by_symbol_.insert(s.symbol, in.id);
                add(sub, s.symbol, ch);
            } else {
                add(sub, it->symbol, std::uint8_t(ch & ~it->channels));
                add(unsub, it->symbol, std::uint8_t(it->channels & ~ch));
                it->channels = ch;
            }
        }
        for (auto id : removed) {
            auto it = subs_.find(id);
            if (it == subs_.end()) continue;
            add(unsub, it->symbol, it->channels);
            by_symbol_.remove(it->symbol);
            greeks_at_.remove(it->symbol);
            local_.remove(it->symbol);
            subs_.erase(it);
        }
    }
    if (!running_) return;
    if (!feed_.running()) {
        if (!sub.isEmpty()) start_feed();  // sends everything after authentication
        return;
    }
    if (!sub.isEmpty() || !unsub.isEmpty())
        feed_.post([this, sub, unsub] {
            if (!authenticated_) return;
            if (!unsub.isEmpty()) send_subscription(false, unsub);
            if (!sub.isEmpty()) send_subscription(true, sub);
        });
}

namespace {
// Copies the fields `t` carries into `into`. A quote and a trade arrive as separate messages, and the chain keeps
// only the newest payload per 100 ms, so each update must carry the row's other fields too.
void keep_fields(hub::OptionTick& into, const hub::OptionTick& t) {
    for (auto f : {&hub::OptionTick::bid, &hub::OptionTick::ask, &hub::OptionTick::last, &hub::OptionTick::volume,
                   &hub::OptionTick::open_interest, &hub::OptionTick::iv, &hub::OptionTick::delta, &hub::OptionTick::gamma,
                   &hub::OptionTick::theta, &hub::OptionTick::vega, &hub::OptionTick::model_price, &hub::OptionTick::und_price,
                   &hub::OptionTick::previous_close})
        if ((t.*f).valid()) into.*f = t.*f;
}
}  // namespace

bool AlpacaOptionStream::add_greeks(hub::OptionTick& t, const Sub& s, double mid, Millis now, bool force) {
    if (!s.standard || !std::isfinite(mid) || mid <= 0) return false;  // an adjusted deliverable isn't modelled
    {
        std::lock_guard l(m_);
        if (!force && now - greeks_at_.value(s.symbol, 0) < kGreeksMinMs) return false;
        greeks_at_.insert(s.symbol, now);
    }
    const double spot = und_price_ ? und_price_(s.underlying) : kNaN;
    if (!std::isfinite(spot)) return false;
    const double rate = hub::risk_free_rate(hub_.last(hub::OptionModelTopic{}));
    const auto g = local_greeks(spot, s.strike, cal_.years_to_expiry(s.expiry, now), rate, s.call, mid);
    ++recomputes_;
    if (!g) return false;
    auto f = [now](double v) { return hub::OptionField{v, now, hub::FieldOrigin::LocalModel}; };
    t.iv = f(g->iv);
    t.delta = f(g->delta);
    t.gamma = f(g->gamma);
    t.theta = f(g->theta);
    t.vega = f(g->vega);
    t.model_price = f(g->model);
    t.und_price = f(spot);
    std::lock_guard l(m_);
    local_.insert(s.symbol, *g);
    return true;
}

void AlpacaOptionStream::snapshot(const QVector<Instrument>& batch, std::function<void(QVector<market::SnapshotResult>)> done) {
    QStringList symbols;
    for (const auto& in : batch) symbols << in.symbol();
    QPointer<AlpacaOptionStream> self(this);
    rest_.option_snapshots(symbols, market::PanelRefresh, [self, batch, done](QVector<OptionSnapshot> snaps, FetchError err) {
        if (!self) return;
        QHash<QString, OptionSnapshot> by;
        for (const auto& s : snaps) by.insert(s.symbol, s);
        QVector<market::SnapshotResult> results;
        const Millis now = now_ms();
        quint64 gen;
        {
            std::lock_guard l(self->m_);
            gen = self->generation_;
        }
        for (const auto& in : batch) {
            market::SnapshotResult r;
            r.id = in.id;
            r.completed_at = now;
            auto it = by.find(in.symbol());
            if (it == by.end()) {
                r.error = err != FetchError::None ? err : FetchError::UnknownSymbol;
                results.push_back(r);
                continue;
            }
            r.ok = true;
            const OptionSnapshot& s = *it;
            hub::OptionTick t;
            t.instrument = in.id;
            t.snapshot = true;
            t.provider = kId;
            t.generation = gen;
            auto snap = [](double v, Millis at) { return hub::OptionField{v, at, std::isfinite(v) ? hub::FieldOrigin::Snapshot : hub::FieldOrigin::None}; };
            t.bid = snap(s.bid, s.quote_time);
            t.ask = snap(s.ask, s.quote_time);
            t.last = snap(s.last, s.last_time);
            t.volume = snap(s.volume, now);
            t.previous_close = snap(s.previous_close, now);
            {
                std::lock_guard l(self->m_);
                if (std::isfinite(s.volume) && !self->volume_.contains(s.symbol)) self->volume_.insert(s.symbol, s.volume);
            }
            // IV and greeks: local, from the snapshot's mid (Alpaca's own greeks are only cross-checked).
            Sub sub;
            sub.symbol = in.symbol();
            sub.underlying = underlying_of_root(in.option_root);
            sub.expiry = in.expiry;
            sub.strike = in.strike;
            sub.call = in.right == 'C';
            sub.standard = !in.option_root.isEmpty() && !in.option_root.back().isDigit() && std::abs(in.multiplier - 100) < 1e-9;
            if (std::isfinite(s.bid) && std::isfinite(s.ask)) self->add_greeks(t, sub, (s.bid + s.ask) / 2, now, true);
            self->hub_.publish(hub::OptionTickTopic{in.id}, t);
            results.push_back(r);
        }
        QMetaObject::invokeMethod(self.data(), [done, results] { done(results); }, Qt::QueuedConnection);
    });
}

void AlpacaOptionStream::cross_check() {
    // Diagnostics traffic: only the streamed rows, only when the scheduler is otherwise idle.
    QStringList symbols;
    {
        std::lock_guard l(m_);
        for (const auto& s : subs_)
            if (s.state == market::SubState::Acknowledged && s.standard) symbols << s.symbol;
    }
    if (symbols.isEmpty()) return;
    auto& sch = rest_.scheduler();
    if (sch.queued() > 0 || sch.in_flight() > 0 || sch.paused_until() > now_ms()) {
        ++cross_checks_skipped_;
        return;
    }
    ++cross_checks_;
    symbols = symbols.mid(0, kOptionSnapshotBatch);  // its own small budget: one request per check
    QPointer<AlpacaOptionStream> self(this);
    rest_.option_snapshots(symbols, market::Background, [self](QVector<OptionSnapshot> snaps, FetchError) {
        if (!self) return;
        int diffs = 0;
        {
            std::lock_guard l(self->m_);
            for (const auto& s : snaps) {
                auto it = self->local_.find(s.symbol);
                if (it == self->local_.end()) continue;
                const double dd = std::abs(it->delta - s.delta), di = std::abs(it->iv - s.iv);
                if ((std::isfinite(dd) && dd > kCrossCheckDelta) || (std::isfinite(di) && di > kCrossCheckIv)) {
                    ++diffs;
                    qInfo().noquote() << QString("Option greeks cross-check %1: local IV %2 delta %3, Alpaca IV %4 delta %5")
                                             .arg(s.symbol)
                                             .arg(it->iv, 0, 'f', 4)
                                             .arg(it->delta, 0, 'f', 3)
                                             .arg(s.iv, 0, 'f', 4)
                                             .arg(s.delta, 0, 'f', 3);
                }
            }
        }
        QMetaObject::invokeMethod(self.data(), [self, diffs] {
            if (self) self->cross_check_diffs_ += diffs;
        }, Qt::QueuedConnection);
    });
}

// ---------------------------------------------------------------- connection (feed thread)
void AlpacaOptionStream::start_feed() {
    if (feed_.running() || !rest_.config().has_keys()) return;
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
                if (last_pong_ && now_ms() - last_pong_ > 3LL * ping_ms_) {
                    qWarning().noquote() << "Alpaca option stream: no answer to pings; reconnecting";
                    ws_->abort();
                    return;
                }
                ws_->ping();
            });
            QObject::connect(ws_, &QWebSocket::pong, ctx, [this](quint64, const QByteArray&) { last_pong_ = now_ms(); });
            QObject::connect(ws_, &QWebSocket::binaryMessageReceived, ctx, [this](const QByteArray& f) { on_binary(f); });
            QObject::connect(ws_, &QWebSocket::textMessageReceived, ctx, [this](const QString& t) {
                const auto doc = QJsonDocument::fromJson(t.toUtf8());
                const Value v = json_to_value(doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object()));
                if (v.is_array())
                    for (const auto& m : v.array) handle(m);
                else handle(v);
            });
            QObject::connect(ws_, &QWebSocket::disconnected, ctx, [this] {
                authenticated_ = false;
                ping_timer_->stop();
                {
                    std::lock_guard l(m_);
                    for (auto& s : subs_) s.state = market::SubState::Desired;
                }
                if (!running_) return;
                bool refused;
                {
                    std::lock_guard l(m_);
                    refused = refused_;
                }
                if (!refused) set_state("disconnected", "reconnecting");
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

void AlpacaOptionStream::connect_socket() {
    if (!ws_ || !running_) return;
    authenticated_ = false;
    set_state("connecting");
    QNetworkRequest req{QUrl(rest_.config().option_stream_url())};
    req.setRawHeader("Content-Type", "application/msgpack");  // the option stream refuses JSON (412)
    qInfo().noquote() << "Alpaca option stream: connecting to" << rest_.config().option_stream_url();
    ws_->open(req);
}

void AlpacaOptionStream::schedule_reconnect() {
    if (!reconnect_ || !reconnect_timer_) return;
    const int delay = reconnect_->next_delay_ms();
    if (delay < 0) {
        qWarning().noquote() << "Alpaca option stream: not reconnecting (refused); change the settings to try again";
        return;
    }
    reconnect_timer_->start(delay);
}

void AlpacaOptionStream::on_binary(const QByteArray& frame) {
    const auto r = market::msgpack::decode(frame);
    if (!r.value) {
        qWarning().noquote() << "Alpaca option stream: undecodable frame (" << r.error << ")";
        return;
    }
    if (r.value->is_array())
        for (const auto& m : r.value->array) handle(m);
    else handle(*r.value);
}

void AlpacaOptionStream::send_subscription(bool subscribe, const QHash<QString, QStringList>& by_channel) {
    if (!ws_ || by_channel.isEmpty()) return;
    Writer w;
    w.map(std::uint32_t(1 + by_channel.size()));
    w.str("action").str(subscribe ? "subscribe" : "unsubscribe");
    for (auto it = by_channel.begin(); it != by_channel.end(); ++it) {
        w.str(it.key());
        QStringList syms = it.value();
        syms.removeDuplicates();
        w.array(std::uint32_t(syms.size()));
        for (const auto& s : syms) w.str(s);  // always explicit: `*` is refused for option quotes (413)
    }
    ws_->sendBinaryMessage(w.bytes());
    ++sent_messages_;
}

void AlpacaOptionStream::resubscribe_all() {
    QHash<QString, QStringList> by;
    {
        std::lock_guard l(m_);
        for (const auto& s : subs_)
            for (const auto& n : channel_names(s.channels)) by[n] << s.symbol;
    }
    send_subscription(true, by);
}

void AlpacaOptionStream::handle(const Value& msg) {
    const QString type = text(msg.find("T"));
    if (type == "q" || type == "t") {
        const QString sym = text(msg.find("S"));
        Sub s;
        quint64 gen;
        {
            std::lock_guard l(m_);
            auto id = by_symbol_.value(sym, 0);
            if (!id) return;
            s = subs_.value(id);
            gen = generation_;
        }
        hub::OptionTick t;
        const Millis at = stamp(msg.find("t"));
        auto f = [at](double v) { return hub::OptionField{v, at, std::isfinite(v) ? hub::FieldOrigin::Stream : hub::FieldOrigin::None}; };
        if (type == "q") {
            double bid = num(msg.find("bp")), ask = num(msg.find("ap"));
            if (bid == 0) bid = kNaN;  // 0 = no bid / ask
            if (ask == 0) ask = kNaN;
            t.bid = f(bid);
            t.ask = f(ask);
            if (std::isfinite(bid) && std::isfinite(ask)) add_greeks(t, s, (bid + ask) / 2, now_ms(), false);
        } else {
            const double p = num(msg.find("p")), size = num(msg.find("s"));
            t.last = f(p);
            std::lock_guard l(m_);
            // The day's volume needs the snapshot's daily volume as its base; until then it stays blank.
            if (auto it = volume_.find(sym); it != volume_.end() && std::isfinite(size)) {
                *it += size;
                t.volume = f(*it);
            }
        }
        {
            std::lock_guard l(m_);
            auto it = subs_.find(s.id);
            if (it == subs_.end()) return;  // removed meanwhile
            keep_fields(it->fields, t);
            t = it->fields;
        }
        t.instrument = s.id;
        t.provider = kId;
        t.generation = gen;
        hub_.publish(hub::OptionTickTopic{s.id}, t);
    } else if (type == "success") {
        const QString m = text(msg.find("msg"));
        if (m == "connected") {
            Writer w;
            w.map(3).str("action").str("auth").str("key").str(rest_.config().key_id).str("secret").str(rest_.config().secret);
            ws_->sendBinaryMessage(w.bytes());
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
            qInfo().noquote() << "Alpaca option stream: authenticated (" << rest_.config().option_feed() << ")";
            if (was_refused) pools_changed();
            resubscribe_all();
        }
    } else if (type == "subscription") {
        QSet<QString> listed;
        for (const char* key : {"quotes", "trades"})
            if (const Value* v = msg.find(key); v && v->is_array())
                for (const auto& x : v->array) listed.insert(x.to_string());
        std::lock_guard l(m_);
        for (auto& s : subs_)
            if (listed.contains(s.symbol)) s.state = market::SubState::Acknowledged;
    } else if (type == "error") {
        handle_error(int(msg.find("code") ? msg.find("code")->to_int() : 0), text(msg.find("msg")));
    }
}

void AlpacaOptionStream::handle_error(int code, const QString& msg) {
    qWarning().noquote() << "Alpaca option stream error" << code << msg;
    auto refuse = [this](const QString& why, bool retry_slowly) {
        {
            std::lock_guard l(m_);
            refused_ = true;
        }
        if (retry_slowly) reconnect_->on_refused();
        else {
            reconnect_ = std::make_unique<market::ReconnectPolicy>(market::ReconnectPolicy::Rules{1000, 60000, 2.0, 0, 0});
            reconnect_->on_refused();
        }
        set_state("refused", why);
        pools_changed();
        if (ws_) ws_->close();
    };
    switch (code) {
    case 402: refuse("Alpaca rejected the API key (" + market::fetch_error_text(FetchError::Auth) + ")", false); break;
    case 406: refuse("Alpaca option stream in use elsewhere (connection limit); retrying every minute", true); break;
    case 409: refuse("the Alpaca plan doesn't include the " + rest_.config().option_feed() + " option feed (not entitled)", false); break;
    case 405: {  // symbol limit: learn the capacity; rows beyond it show as not streaming
        int acked = 0;
        {
            std::lock_guard l(m_);
            for (const auto& s : subs_)
                if (s.state == market::SubState::Acknowledged) ++acked;
            learned_capacity_ = acked;
        }
        qWarning().noquote() << "Alpaca option stream: symbol limit reached; capacity lowered to" << acked;
        pools_changed();
        break;
    }
    case 412:  // JSON instead of MessagePack: a bug in the request headers
    case 413:  // `*` for quotes: never sent; a bug if it happens
        qWarning().noquote() << "Alpaca option stream: request refused (a bug in the client):" << code << msg;
        break;
    case 407:
        if (ws_) ws_->abort();
        break;
    default: break;
    }
}

void AlpacaOptionStream::set_state(const QString& state, const QString& message) {
    std::lock_guard l(m_);
    state_ = state;
    message_ = message;
}

}  // namespace swa::alpaca
