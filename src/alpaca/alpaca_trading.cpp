// SPDX-License-Identifier: Apache-2.0
#include "alpaca/alpaca_trading.hpp"

#include "market/msgpack.hpp"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QMetaObject>
#include <QPointer>
#include <QUuid>
#include <QTimeZone>
#include <QUrl>
#include <QWebSocket>

#include <algorithm>
#include <array>
#include <vector>
#include <cmath>
#include <limits>

namespace swa::alpaca::trading {
namespace {

namespace mp = market::msgpack;

QString str_of(const QJsonValue& v) {
    if (v.isString()) return v.toString();
    if (v.isDouble()) return QString::number(v.toDouble());
    return {};
}

double num_of(const QJsonValue& v) {
    if (v.isDouble()) return v.toDouble();
    if (v.isString()) {
        bool ok = false;
        const double d = v.toString().toDouble(&ok);
        if (ok) return d;
    }
    return kNaN;
}

bool bool_of(const QJsonValue& v) {
    if (v.isBool()) return v.toBool();
    return v.toString().compare("true", Qt::CaseInsensitive) == 0;
}

std::optional<double> opt_of(double v) {
    if (std::isnan(v)) return std::nullopt;
    return v;
}

// A MessagePack value as the JSON it stands for. Timestamps become RFC 3339 strings, as the JSON frames send them.
QJsonValue from_msgpack(const mp::Value& v) {
    switch (v.type) {
    case mp::Value::Type::Bool: return v.b;
    case mp::Value::Type::Int: return double(v.i);
    case mp::Value::Type::UInt: return double(v.u);
    case mp::Value::Type::Float: return v.f;
    case mp::Value::Type::Str: return QString::fromUtf8(v.bytes);
    case mp::Value::Type::Array: {
        QJsonArray a;
        for (const auto& e : v.array) a.append(from_msgpack(e));
        return a;
    }
    case mp::Value::Type::Map: {
        QJsonObject o;
        for (std::size_t i = 0; i + 1 < v.map.size(); i += 2) o.insert(v.map[i].to_string(), from_msgpack(v.map[i + 1]));
        return o;
    }
    case mp::Value::Type::Timestamp:
        return QDateTime::fromMSecsSinceEpoch(v.to_millis(), QTimeZone::utc()).toString(Qt::ISODateWithMs);
    default: return {};
    }
}

}  // namespace

// =============================================================== pure parsing and mapping
AccountInfo parse_account(const QByteArray& json) {
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    AccountInfo a;
    a.account_number = str_of(o.value("account_number"));
    a.valid = !a.account_number.isEmpty();
    a.status = str_of(o.value("status"));
    a.currency = str_of(o.value("currency"));
    a.trading_blocked = bool_of(o.value("trading_blocked"));
    a.account_blocked = bool_of(o.value("account_blocked"));
    a.pattern_day_trader = bool_of(o.value("pattern_day_trader"));
    a.buying_power = num_of(o.value("buying_power"));
    a.cash = num_of(o.value("cash"));
    a.equity = num_of(o.value("equity"));
    a.last_equity = num_of(o.value("last_equity"));
    a.options_buying_power = num_of(o.value("options_buying_power"));
    a.options_approved_level = str_of(o.value("options_approved_level"));
    a.options_trading_level = str_of(o.value("options_trading_level"));
    return a;
}

std::optional<double> day_pnl_of(const AccountInfo& a) {
    if (!std::isfinite(a.equity) || !std::isfinite(a.last_equity)) return std::nullopt;
    return a.equity - a.last_equity;
}

std::optional<double> unrealised_of(const std::optional<QVector<market::Position>>& positions) {
    if (!positions) return std::nullopt;
    double sum = 0;
    for (const auto& p : *positions) {
        if (!p.unrealised) return std::nullopt;
        sum += *p.unrealised;
    }
    return sum;
}

QVector<market::Position> parse_positions(const QByteArray& json, const QString& account, Millis time) {
    QVector<market::Position> out;
    const QJsonArray list = QJsonDocument::fromJson(json).array();
    for (const QJsonValue& v : list) {
        const QJsonObject o = v.toObject();
        const QString symbol = str_of(o.value("symbol"));
        double qty = num_of(o.value("qty"));
        if (symbol.isEmpty() || std::isnan(qty)) continue;
        market::Position p;
        p.account = account;
        p.symbol = symbol;
        p.currency = "USD";
        p.time = time;
        const QString cls = str_of(o.value("asset_class"));
        if (cls == "us_option") {
            p.kind = InstrumentKind::Option;
            p.multiplier = 100;
        } else if (cls == "us_equity") {
            p.kind = InstrumentKind::Stock;
        } else {
            p.description = cls;  // shown with the broker's values only
        }
        if (str_of(o.value("side")) == "short" && qty > 0) qty = -qty;
        p.qty = qty;
        p.avg_cost = num_of(o.value("avg_entry_price"));
        p.available = opt_of(num_of(o.value("qty_available")));
        p.market_price = opt_of(num_of(o.value("current_price")));
        p.market_value = opt_of(num_of(o.value("market_value")));
        p.unrealised = opt_of(num_of(o.value("unrealized_pl")));
        p.day_pnl = opt_of(num_of(o.value("unrealized_intraday_pl")));
        out.push_back(p);
    }
    return out;
}

ApiError parse_error(int status, const QByteArray& body) {
    ApiError e;
    e.status = status;
    const QJsonObject o = QJsonDocument::fromJson(body).object();
    if (o.isEmpty()) {
        e.message = QString::fromUtf8(body.left(200)).trimmed();
    } else {
        e.code = o.value("code").toInt();
        e.message = str_of(o.value("message"));
    }
    return e;
}

hub::BrokerPaper paper_of_host(const QString& trading_host) {
    const QString host = QUrl(trading_host).host();
    if (host == "paper-api.alpaca.markets") return hub::BrokerPaper::Paper;
    if (host == "api.alpaca.markets") return hub::BrokerPaper::Live;
    return hub::BrokerPaper::Unknown;
}

QJsonObject frame_json(const QByteArray& frame) {
    if (frame.trimmed().startsWith('{')) return QJsonDocument::fromJson(frame).object();
    const auto r = mp::decode(frame);
    if (!r.value || r.value->type != mp::Value::Type::Map) return {};
    return from_msgpack(*r.value).toObject();
}

// =============================================================== order lane
AlpacaOrderLane::AlpacaOrderLane(std::unique_ptr<market::HttpTransport> transport, int per_minute, QObject* parent)
    : QObject(parent),
      transport_(std::move(transport)),
      per_minute_(std::max(1, per_minute)),
      tokens_(per_minute_),
      last_refill_(now_ms()) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &AlpacaOrderLane::pump);
}

AlpacaOrderLane::~AlpacaOrderLane() {
    // Every queued request is answered once, so the owner is never left waiting on a send that will not happen.
    while (!queue_.empty()) {
        Pending p = std::move(queue_.front());
        queue_.pop_front();
        if (p.written) p.written(false, tr("The app closed before the order was sent."));
    }
}

void AlpacaOrderLane::send(market::HttpRequest request, Millis deadline, Check check, Written written, Reply reply) {
    queue_.push_back(Pending{std::move(request), deadline, std::move(check), std::move(written), std::move(reply)});
    pump();
}

void AlpacaOrderLane::refill() {
    const Millis now = now_ms();
    tokens_ = std::min<double>(per_minute_, tokens_ + double(now - last_refill_) * per_minute_ / 60000.0);
    last_refill_ = now;
}

void AlpacaOrderLane::pump() {
    refill();
    while (!queue_.empty()) {
        if (queue_.front().deadline > 0 && now_ms() > queue_.front().deadline) {
            Pending p = std::move(queue_.front());
            queue_.pop_front();
            p.written(false, tr("The order waited too long and was not sent."));
            continue;
        }
        if (tokens_ < 1.0) {
            timer_.start(std::max(1, int(std::ceil((1.0 - tokens_) * 60000.0 / per_minute_))));
            return;
        }
        // Taken off the queue before anything is called, so a callback may send again without disturbing this loop.
        Pending p = std::move(queue_.front());
        queue_.pop_front();
        if (p.check) {
            if (const QString why = p.check(); !why.isEmpty()) {
                p.written(false, why);
                continue;
            }
        }
        tokens_ -= 1.0;
        p.written(true, {});
        transport_->send(p.request, [reply = std::move(p.reply)](market::HttpResponse r) {
            if (reply) reply(r);
        });
    }
}

// =============================================================== trade_updates connection
AlpacaTradeStream::AlpacaTradeStream(Config cfg, Callbacks cb, QObject* parent)
    : QObject(parent), cfg_(std::move(cfg)), cb_(std::move(cb)), feed_("alpaca-trade-updates") {}

AlpacaTradeStream::~AlpacaTradeStream() { stop(); }

QString AlpacaTradeStream::url_for(const QString& host) {
    QString h = host;
    if (h.startsWith("https://")) h = "wss://" + h.mid(8);
    else if (h.startsWith("http://")) h = "ws://" + h.mid(7);
    return h + "/stream";
}

void AlpacaTradeStream::start() {
    if (running_) return;
    if (!cfg_.has_keys()) {
        set_state(State::Off, "no Alpaca API key");
        return;
    }
    running_ = true;
    set_state(State::Connecting, "connecting");
    feed_.start(
        [this](QObject* ctx) {
            reconnect_ = std::make_unique<market::ReconnectPolicy>();
            ws_ = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, ctx);
            reconnect_timer_ = new QTimer(ctx);
            reconnect_timer_->setSingleShot(true);
            QObject::connect(reconnect_timer_, &QTimer::timeout, ctx, [this] { connect_socket(); });
            QObject::connect(ws_, &QWebSocket::connected, ctx, [this] {
                const QJsonObject auth{{"action", "auth"}, {"key", cfg_.key_id}, {"secret", cfg_.secret}};
                ws_->sendTextMessage(QString::fromUtf8(QJsonDocument(auth).toJson(QJsonDocument::Compact)));
            });
            QObject::connect(ws_, &QWebSocket::textMessageReceived, ctx, [this](const QString& t) { on_text(t.toUtf8()); });
            QObject::connect(ws_, &QWebSocket::binaryMessageReceived, ctx, [this](const QByteArray& b) { on_text(b); });
            QObject::connect(ws_, &QWebSocket::disconnected, ctx, [this] {
                set_state(State::Lost, "the connection closed");
                schedule_reconnect();
            });
            connect_socket();
        },
        [this] {
            ws_ = nullptr;
            reconnect_timer_ = nullptr;
            reconnect_.reset();
        });
}

void AlpacaTradeStream::stop() {
    if (!running_) return;
    running_ = false;
    feed_.stop();
    set_state(State::Off, "stopped");
}

void AlpacaTradeStream::connect_socket() {
    if (!ws_) return;
    set_state(State::Connecting, "connecting");
    ws_->open(QUrl(url_for(cfg_.trading_host())));
}

void AlpacaTradeStream::on_text(const QByteArray& frame) {
    const QJsonObject o = frame_json(frame);
    const QString stream = str_of(o.value("stream"));
    const QJsonObject data = o.value("data").toObject();
    if (stream == "authorization") {
        if (str_of(data.value("status")) != "authorized") {
            set_state(State::Refused, "Alpaca did not authorize the keys");
            if (reconnect_) reconnect_->on_refused();
            if (ws_) ws_->close();
            return;
        }
        const QJsonObject listen{{"action", "listen"}, {"data", QJsonObject{{"streams", QJsonArray{QString("trade_updates")}}}}};
        ws_->sendTextMessage(QString::fromUtf8(QJsonDocument(listen).toJson(QJsonDocument::Compact)));
        return;
    }
    if (stream == "listening") {
        if (reconnect_) reconnect_->on_connected();
        set_state(State::Listening, "listening for trade updates");
        return;
    }
    if (stream == "trade_updates") {
        if (cb_.frame) cb_.frame(o);
        return;
    }
    if (stream == "error" || o.contains("code")) {
        const QJsonObject e = data.isEmpty() ? o : data;
        qWarning().noquote() << "Alpaca trade updates: error" << e.value("code").toInt() << str_of(e.value("msg"));
    }
}

void AlpacaTradeStream::set_state(State s, const QString& message) {
    if (cb_.state) cb_.state(s, message);
}

void AlpacaTradeStream::schedule_reconnect() {
    if (!reconnect_ || !reconnect_timer_) return;
    const int delay = reconnect_->next_delay_ms();
    if (delay < 0) {
        set_state(State::Refused, "not reconnecting until the settings change");
        return;
    }
    set_state(State::Lost, "reconnecting");
    reconnect_timer_->start(delay);
}

// =============================================================== account
AlpacaAccount::AlpacaAccount(AlpacaRest& rest, hub::DataHub& hub, QObject* parent) : QObject(parent), rest_(rest), hub_(hub) {
    refresh_.setInterval(30000);
    connect(&refresh_, &QTimer::timeout, this, &AlpacaAccount::reload);
}

void AlpacaAccount::start() {
    started_ = true;
    reload();
    if (trading_on_) refresh_.start();
}

void AlpacaAccount::stop() {
    started_ = false;
    refresh_.stop();
}

void AlpacaAccount::set_trading_enabled(bool on) {
    trading_on_ = on;
    if (started_ && on) refresh_.start();
    else refresh_.stop();
}

std::optional<double> AlpacaAccount::held(const QString& symbol) const {
    if (!positions_) return std::nullopt;
    double q = 0;
    for (const auto& p : *positions_)
        if (p.symbol == symbol) q += p.qty;
    return q;
}

void AlpacaAccount::expect_fill(const QString& symbol, double signed_qty) {
    if (symbol.isEmpty() || !positions_) return;  // no list yet: the order service refuses until a complete one comes
    const double base = expected_.contains(symbol) ? expected_.value(symbol) : held(symbol).value_or(0.0);
    expected_.insert(symbol, base + signed_qty);
}

void AlpacaAccount::reload() {
    if (reading_) {
        again_ = true;
        return;
    }
    if (!rest_.config().has_keys()) return;
    reading_ = true;
    again_ = false;

    struct Reads {
        int left{2};
        bool account_ok{false}, positions_ok{false};
        QByteArray account, positions;
    };
    auto reads = std::make_shared<Reads>();
    QPointer<AlpacaAccount> self(this);
    const Millis sent = now_ms();  // a list is never newer than its read's request
    const quint64 gen = generation_ ? generation_() : 0;  // and of the connection its request was sent on
    auto finish = [self, reads, sent, gen] {
        if (!self || --reads->left > 0) return;
        self->reading_ = false;
        // The account first: the positions' account number comes from it. A failed read means not known, never empty.
        self->info_.reset();
        if (reads->account_ok) {
            const AccountInfo info = parse_account(reads->account);
            if (info.valid) {
                self->info_ = info;
                self->number_ = info.account_number;
                if (self->on_account_) self->on_account_(info);
            }
        }
        self->positions_.reset();
        bool settle_again = false;
        if (reads->positions_ok) {
            const QString account = self->info_ ? self->info_->account_number : QString();
            self->positions_ = parse_positions(reads->positions, account, now_ms());
            self->positions_generation_ = gen;
            // Read across a reconnect: what it shows may predate fills reported while the stream was down. Read again on
            // the new connection (the Listening reload usually asked already).
            if (self->generation_ && self->generation_() != gen) self->again_ = true;
            // Trusted as of this read only if it shows every fill received so far (expect_fill).
            bool shows_fills = true;
            for (auto it = self->expected_.cbegin(); it != self->expected_.cend(); ++it)
                if (std::abs(self->held(it.key()).value_or(0.0) - it.value()) > 1e-9) shows_fills = false;
            if (shows_fills || ++self->settle_tries_ >= kSettleTries) {
                if (!shows_fills)
                    qWarning().noquote() << "Alpaca positions: a fill is still not in the positions after" << kSettleTries
                                         << "reads; taking the list as it is";
                self->expected_.clear();
                self->settle_tries_ = 0;
                self->as_of_ = sent;
            } else {
                settle_again = true;  // keep the earlier as_of_: the fill stays counted as not in the positions
            }
        }
        self->publish();
        if (self->again_) self->reload();
        else if (settle_again) QTimer::singleShot(kSettleMs, self.data(), [self] {
            if (self) self->reload();
        });
    };

    auto get = [this, reads, finish](const QString& path, bool positions) {
        market::RequestScheduler::Request r;
        r.dedupe = "alpaca-trading-read:" + path;
        r.priority = market::Interactive;
        r.label = path;
        AlpacaRest* rest = &rest_;
        r.build = [rest, path](const market::RequestScheduler::Request&) {
            market::HttpRequest h;
            h.url = QUrl(rest->config().trading_host() + path);
            h.headers = rest->config().auth_headers();
            return h;
        };
        rest_.scheduler().submit(std::move(r), [reads, finish, positions](const market::HttpResponse& resp) {
            const bool ok = resp.status == 200;
            if (positions) {
                reads->positions_ok = ok;
                reads->positions = resp.body;
            } else {
                reads->account_ok = ok;
                reads->account = resp.body;
            }
            // The status only: a body can hold account details.
            if (!ok) qWarning().noquote() << "Alpaca" << (positions ? "positions" : "account") << "read failed with status" << resp.status;
            finish();
        });
    };
    get("/v2/account", false);
    get("/v2/positions", true);
}

void AlpacaAccount::publish() {
    market::PositionList list;
    list.complete = positions_.has_value();
    if (positions_) list.positions = *positions_;
    list.generation = positions_ ? positions_generation_ : (generation_ ? generation_() : 0);
    // As of the read that showed every fill received (expect_fill); until a read has, the time before them.
    list.time = as_of_;
    hub_.publish(market::PositionsTopic{kId}, list);
    if (info_) {
        market::AccountSummary s;
        s.broker = kId;
        s.account = info_->account_number;
        s.currency = info_->currency.isEmpty() ? QString("USD") : info_->currency;
        s.cash = opt_of(info_->cash);
        s.net_liquidation = opt_of(info_->equity);
        s.buying_power = opt_of(info_->buying_power);
        s.day_pnl = day_pnl_of(*info_);
        s.unrealised = unrealised_of(positions_);
        s.time = list.time;
        hub_.publish(market::AccountSummaryTopic{kId, info_->account_number}, s);
    }
}

// =============================================================== router (A0: refuses every order)
namespace {

// A stored contract is kept a day, like the asset list. Facts are stored raw; the refusals are worked out at each
// lookup, so a contract that expires while the row is cached is still refused.
constexpr qint64 kContractMaxAgeMs = 24LL * 3600000;

// Default tick rules: stock $0.0001 below $1 and $0.01 from $1; option $0.05 below $3 and $0.10 from $3, and in the penny
// program $0.01 below $3 and $0.05 from $3. The values are the exchange rules. They are confirmed on paper (plan Still
// open, 7) before a live order depends on them.
market::TickLadder stock_ladder() {
    market::TickLadder l;
    l.tiers = {{0.0, 0.0001}, {1.0, 0.01}};
    return l;
}

market::TickLadder option_ladder(bool penny) {
    market::TickLadder l;
    l.tiers = penny ? QVector<QPair<double, double>>{{0.0, 0.01}, {3.0, 0.05}} : QVector<QPair<double, double>>{{0.0, 0.05}, {3.0, 0.10}};
    return l;
}

// The contract the ticket sees, from a stored record. A refusal has tradable false and the reason in message.
market::BrokerContract contract_from(const store::BrokerContractRow& row, bool option, QDate today) {
    market::BrokerContract c;
    c.ref = row.ref;
    c.tradable = row.tradable;
    const QJsonObject& d = row.detail;
    const auto say = [](const char* text) { return QCoreApplication::translate("AlpacaOrderRouter", text); };
    if (!option) {
        c.multiplier = 1;
        c.ladder = stock_ladder();
        const QString status = d.value("status").toString();
        if (!c.tradable) c.message = say("Alpaca does not allow trading %1.").arg(row.symbol);
        else if (!status.isEmpty() && status != "active") c.message = say("Alpaca reports %1 as %2.").arg(row.symbol, status);
        if (!c.message.isEmpty()) c.tradable = false;
        return c;
    }
    c.multiplier = d.contains("multiplier") ? d.value("multiplier").toDouble(100) : 100;
    c.ladder = option_ladder(d.value("penny").toBool());
    const QString status = d.value("status").toString();
    const QDate expiry = QDate::fromString(d.value("expiry").toString(), Qt::ISODate);
    const double size = d.contains("size") ? d.value("size").toDouble() : std::numeric_limits<double>::quiet_NaN();
    // A missing size is unknown, not standard: the app trades only a contract whose size it can read as 100 (review, minor 7).
    c.standard = !d.value("adjusted").toBool() && std::abs(c.multiplier - 100) < 1e-9 && std::isfinite(size) && std::abs(size - 100) < 1e-9;
    if (!c.tradable) c.message = say("Alpaca does not allow trading %1.").arg(row.symbol);
    else if (!status.isEmpty() && status != "active") c.message = say("Alpaca reports %1 as %2.").arg(row.symbol, status);
    else if (expiry.isValid() && expiry < today) c.message = say("%1 expired on %2.").arg(row.symbol, expiry.toString(Qt::ISODate));
    else if (!c.standard)
        c.message = say("%1 is not a standard contract (size %2, multiplier %3); the app does not trade it.")
                        .arg(row.symbol, std::isfinite(size) ? QString::number(size) : QStringLiteral("unknown"), QString::number(c.multiplier));
    if (!c.message.isEmpty()) c.tradable = false;
    return c;
}

// A lookup that gave no record: "no such contract" for a 404, the request's own reason otherwise. Never stored.
market::BrokerContract lookup_refusal(const QString& code, market::FetchError e) {
    market::BrokerContract c;
    if (e == market::FetchError::UnknownSymbol)
        c.message = QCoreApplication::translate("AlpacaOrderRouter", "Alpaca has no contract or asset with the symbol %1.").arg(code);
    else
        c.message = QCoreApplication::translate("AlpacaOrderRouter", "Could not check %1 with Alpaca: %2 Try again.")
                        .arg(code, market::fetch_error_text(e));
    return c;
}

}  // namespace

bool market_order_feed_ok(const QString& feed, bool paper, bool option) {
    return paper || feed.compare(option ? "opra" : "sip", Qt::CaseInsensitive) == 0;
}

QString position_intent(const market::OrderRequest& r) {
    if (!r.instrument.is_option() || r.effect == market::PositionEffect::Unset) return {};
    const bool buy = r.side == market::Side::Buy;
    if (r.effect == market::PositionEffect::Close) return buy ? "buy_to_close" : "sell_to_close";
    return buy ? "buy_to_open" : "sell_to_open";
}

// ================================================================ orders (A3): the pure parts
namespace {

// A count or a quantity from a JSON field: a missing or unreadable one is zero (never NaN in a count).
double or_zero(double v) { return std::isfinite(v) ? v : 0.0; }

Millis time_of(const QJsonValue& v) {
    const QDateTime t = QDateTime::fromString(str_of(v), Qt::ISODateWithMs);
    return t.isValid() ? t.toMSecsSinceEpoch() : 0;
}

market::Side side_of(const QString& s) { return s.compare("sell", Qt::CaseInsensitive) == 0 ? market::Side::Sell : market::Side::Buy; }

// The order as the neutral update. The ref is the client id without the app's prefix (an outside order keeps its client id).
market::OrderUpdate update_from(const TradeOrder& o, market::OrderState state, const QString& account, const QString& source,
                                const QString& message) {
    market::OrderUpdate u;
    u.handle.broker = kId;
    u.handle.order_ref = ref_from_client_id(o.client_order_id);
    u.handle.broker_order_id = o.id;
    u.state = state;
    u.filled = or_zero(o.filled_qty);
    u.avg_fill = or_zero(o.filled_avg_price);
    // What is left to fill, for diagnosis only: Alpaca's order has no such field, so it is the quantity less the fills.
    // Only an order record from Alpaca has a quantity; an update the router makes itself (a refusal, a cancel sent) and a
    // notional order (no qty) carry none.
    if (o.qty > 0) u.remaining = o.qty - o.filled_qty;
    u.broker_status = o.status;
    u.message = message;
    u.account = account;
    u.perm_ref = o.id;
    u.app_owned = is_app_order_ref(o.client_order_id);
    // Always carried: an order entered in Alpaca's own app can have a UUID client id that reads as app-owned, and the
    // order service's netting needs the symbol, side and quantity for any order it doesn't own.
    market::OrderDetails d;
    d.symbol = o.symbol;
    d.side = side_of(o.side);
    d.quantity = or_zero(o.qty);
    d.type = order_type_from_alpaca(o.type).value_or(market::OrderType::Limit);
    d.limit_price = o.limit_price;
    d.stop_price = o.stop_price;
    d.tif = market::Tif::Day;
    u.details = d;
    u.source = source;
    u.time = o.time ? o.time : now_ms();
    return u;
}

}  // namespace

QString alpaca_order_type(market::OrderType t) {
    switch (t) {
    case market::OrderType::Market: return "market";
    case market::OrderType::Limit: return "limit";
    case market::OrderType::Stop: return "stop";
    case market::OrderType::StopLimit: return "stop_limit";
    }
    return "limit";
}

std::optional<market::OrderType> order_type_from_alpaca(const QString& type) {
    for (auto t : {market::OrderType::Market, market::OrderType::Limit, market::OrderType::Stop, market::OrderType::StopLimit})
        if (alpaca_order_type(t) == type) return t;
    return std::nullopt;
}

TradeOrder parse_trade_order(const QJsonObject& o) {
    TradeOrder t;
    t.id = str_of(o.value("id"));
    t.client_order_id = str_of(o.value("client_order_id"));
    t.symbol = str_of(o.value("symbol"));
    t.side = str_of(o.value("side"));
    t.type = str_of(o.value("type")).isEmpty() ? str_of(o.value("order_type")) : str_of(o.value("type"));
    t.status = str_of(o.value("status"));
    t.replaced_by = str_of(o.value("replaced_by"));
    t.replaces = str_of(o.value("replaces"));
    t.asset_class = str_of(o.value("asset_class"));
    t.time_in_force = str_of(o.value("time_in_force"));
    t.qty = or_zero(num_of(o.value("qty")));
    t.filled_qty = or_zero(num_of(o.value("filled_qty")));
    t.filled_avg_price = num_of(o.value("filled_avg_price"));
    t.limit_price = num_of(o.value("limit_price"));
    t.stop_price = num_of(o.value("stop_price"));
    t.time = time_of(o.value("updated_at"));
    if (!t.time) t.time = time_of(o.value("submitted_at"));
    if (!t.time) t.time = time_of(o.value("created_at"));
    t.order_class = str_of(o.value("order_class"));
    t.group_id = str_of(o.value("group_id"));
    t.group_role = str_of(o.value("group_role"));
    const QJsonArray legs = o.value("legs").toArray();
    if (!legs.isEmpty() && t.group_id.isEmpty()) {
        // Alpaca documents group_id and group_role on every order of a bracket; should a record lack them, its nesting
        // still says which legs are its (the paper check confirms the fields).
        t.group_id = "nest:" + t.id;
        if (t.group_role.isEmpty()) t.group_role = "entry";
    }
    for (const auto& v : legs) {
        TradeOrder leg = parse_trade_order(v.toObject());
        if (leg.id.isEmpty()) continue;
        if (leg.group_id.isEmpty()) leg.group_id = t.group_id;  // nested under its entry: the same group
        if (leg.group_role.isEmpty()) leg.group_role = leg.type == "limit" ? "take_profit" : "stop_loss";  // by its type
        t.legs.push_back(std::move(leg));
    }
    return t;
}

market::BracketRole bracket_role_from_alpaca(const QString& group_role) {
    if (group_role == "entry") return market::BracketRole::Entry;
    if (group_role == "take_profit") return market::BracketRole::TakeProfit;
    if (group_role == "stop_loss") return market::BracketRole::StopLoss;
    return market::BracketRole::None;
}

market::OrderState state_for_status(const QString& s) {
    using market::OrderState;
    if (s == "new" || s == "accepted") return OrderState::Working;  // accepted: held by Alpaca, e.g. a DAY order off hours
    if (s == "held") return OrderState::Working;  // a bracket's leg until its entry fills (B4); the app shows it Held
    if (s == "pending_new") return OrderState::Submitting;
    if (s == "partially_filled" || s == "partial_fill") return OrderState::PartiallyFilled;
    if (s == "filled" || s == "fill") return OrderState::Filled;
    if (s == "canceled" || s == "expired") return OrderState::Cancelled;
    if (s == "rejected") return OrderState::Rejected;
    if (s == "replaced") return OrderState::Replaced;
    if (s == "pending_replace") return OrderState::PendingReplace;
    if (s == "pending_cancel") return OrderState::PendingCancel;
    return OrderState::Unknown;  // done_for_day, stopped, suspended, pending_review, calculated, anything new
}

namespace {
const QString kClientIdPrefix = QStringLiteral("swa-");
}

bool is_app_order_ref(const QString& client_order_id) {
    return client_order_id.startsWith(kClientIdPrefix) && !QUuid::fromString(client_order_id.mid(kClientIdPrefix.size())).isNull();
}

QString wire_client_id(const QString& ref) { return kClientIdPrefix + ref; }

QString ref_from_client_id(const QString& client_order_id) {
    return is_app_order_ref(client_order_id) ? client_order_id.mid(kClientIdPrefix.size()) : client_order_id;
}

QJsonObject place_body(const market::OrderRequest& r) {
    QJsonObject b{{"symbol", r.instrument.code},
                  {"qty", QString::number(r.quantity, 'f', 0)},
                  {"side", r.side == market::Side::Sell ? "sell" : "buy"},
                  {"type", alpaca_order_type(r.type)},
                  {"time_in_force", "day"},
                  {"client_order_id", wire_client_id(r.order_ref)}};
    if (market::has_limit(r.type)) b.insert("limit_price", QString::number(r.limit_price, 'f', 4));
    if (market::has_stop(r.type)) b.insert("stop_price", QString::number(r.stop_price, 'f', 4));
    // An option always says whether it opens or closes (plan A4, item 2); Alpaca refuses a mismatch with its own view.
    if (const QString intent = position_intent(r); !intent.isEmpty()) b.insert("position_intent", intent);
    return b;
}

QJsonObject bracket_body(const market::OrderRequest& entry, const market::OrderRequest& take_profit, const market::OrderRequest& stop_loss) {
    QJsonObject b = place_body(entry);
    b.insert("order_class", "bracket");
    b.insert("take_profit", QJsonObject{{"limit_price", QString::number(take_profit.limit_price, 'f', 4)}});
    QJsonObject sl{{"stop_price", QString::number(stop_loss.stop_price, 'f', 4)}};
    if (stop_loss.type == market::OrderType::StopLimit) sl.insert("limit_price", QString::number(stop_loss.limit_price, 'f', 4));
    b.insert("stop_loss", sl);
    return b;
}

QJsonObject amend_body(const market::OrderRequest& r) {
    QJsonObject b{{"qty", QString::number(r.quantity, 'f', 0)}, {"time_in_force", "day"}, {"client_order_id", wire_client_id(r.order_ref)}};
    if (market::has_limit(r.type)) b.insert("limit_price", QString::number(r.limit_price, 'f', 4));
    if (market::has_stop(r.type)) b.insert("stop_price", QString::number(r.stop_price, 'f', 4));
    return b;
}

TradeEvent map_trade_event(const QJsonObject& frame, const QString& account, Millis now) {
    TradeEvent out;
    // The stream hands over the whole frame; a bare data object is accepted too.
    const QJsonObject d = frame.contains("data") ? frame.value("data").toObject() : frame;
    const QString event = str_of(d.value("event"));
    const TradeOrder o = parse_trade_order(d.value("order").toObject());
    if (event.isEmpty() || (o.id.isEmpty() && o.client_order_id.isEmpty())) return out;
    out.order = o;

    if (event == "order_replace_rejected" || event == "order_cancel_rejected") {
        // The order stands as it was: a change is refused, not the order (plan A3, item 3 and 4).
        const QString reason = str_of(d.value("reason"));
        market::OrderUpdate u = update_from(o, market::OrderState::Unknown, account, "error",
                                            reason.isEmpty() ? (event == "order_cancel_rejected" ? "Alpaca refused the cancel." : "Alpaca refused the change.") : reason);
        u.warning_only = true;
        u.change_refused = true;
        u.refusal_certain = true;  // Alpaca's own rejection of the change
        u.refused = event == "order_cancel_rejected" ? market::OrderUpdate::Refused::Cancel : market::OrderUpdate::Refused::Unspecified;
        out.update = u;
        return out;
    }
    const market::OrderState state = state_for_status(event);
    QString message;
    if (event == "done_for_day") message = QObject::tr("Ended for the day by Alpaca. Not filled; not counted as unresolved.");
    else if (state == market::OrderState::Unknown) message = QObject::tr("Alpaca reports %1; the app doesn't map it yet.").arg(event);
    market::OrderUpdate u = update_from(o, state, account, "order_status", message);
    u.broker_status = event;
    u.time = now;
    if (state == market::OrderState::Replaced && !o.replaced_by.isEmpty()) u.replaced_by = market::OrderHandle{kId, {}, o.replaced_by};
    out.update = u;
    if (event == "fill" || event == "partial_fill") {
        market::Execution x;
        x.account = account;
        x.order_ref = ref_from_client_id(o.client_order_id);
        x.exec_id = str_of(d.value("execution_id"));
        x.symbol = o.symbol;
        x.side = side_of(o.side);
        x.qty = or_zero(num_of(d.value("qty")));
        x.price = or_zero(num_of(d.value("price")));
        x.time = time_of(d.value("timestamp"));
        if (!x.time) x.time = now;
        x.broker_order_id = o.id;
        x.perm_ref = o.id;
        x.cum_qty = or_zero(o.filled_qty);
        x.received = now;  // live: this app received it now
        if (!x.exec_id.isEmpty()) out.exec = x;
    }
    return out;
}

AlpacaOrderRouter::AlpacaOrderRouter(AlpacaAccount& account, AlpacaRest& rest, hub::DataHub& hub, store::UserStore* user,
                                     std::unique_ptr<market::HttpTransport> order_transport, QObject* parent)
    : QObject(parent),
      account_(account),
      rest_(rest),
      hub_(hub),
      cache_(user ? std::make_unique<market::BrokerContractCache>(*user) : nullptr),
      lane_(std::move(order_transport)) {
    // A leg seen before its entry waits this long for it (the stream may deliver the legs first); then it goes out as it
    // is. A reconcile's reads flush them once both order reads are in.
    held_flush_.setInterval(500);
    connect(&held_flush_, &QTimer::timeout, this, [this] { release_stale(now_ms() - 3000); });
}

AlpacaOrderRouter::~AlpacaOrderRouter() {
    if (stream_) stream_->stop();
}

market::BrokerCapabilities AlpacaOrderRouter::capabilities() const {
    market::BrokerCapabilities c;
    c.order_types = {market::OrderType::Limit, market::OrderType::Market, market::OrderType::Stop, market::OrderType::StopLimit};
    c.tifs = {market::Tif::Day};
    c.preview = false;
    c.fractional_shares = false;
    c.outside_rth = false;
    c.options = true;  // single-leg, from phase A4: every option order carries its position_intent
    c.position_intent = true;  // so the order service never guesses one (decision 7)
    c.multi_leg = false;
    c.reports_commission = false;
    c.modify_keeps_id = false;  // a replace is a new order with a new id (decision 1)
    c.brackets = true;          // B4: order_class bracket, one request
    c.bracket_entry_types = {market::OrderType::Limit, market::OrderType::Market};  // no stop entry in an order_class bracket
    // D8: Alpaca documents replacing a bracket's limit_price and stop_price, but not whether a held leg can be replaced.
    // Off until the owner's paper check says; the app never cancels and places again on its own.
    c.bracket_leg_modify = false;
    c.cancel_cancels_bracket = true;  // "if any one of the orders is canceled, any remaining open order in the group is canceled"
    return c;
}

// The Alpaca contract for an instrument, by its symbol: an OCC symbol for an option (a mixed-case option seen on another
// broker's chain resolves the same way), the ticker for a stock or ETF. A cached record is used when it is a day old or
// newer; otherwise one request answers every caller of that symbol. Only a record or a 404 is answered and stored: a
// failed request refuses this order and is not cached.
void AlpacaOrderRouter::resolve(const Instrument& in, std::function<void(market::BrokerContract)> done) {
    const bool option = in.kind == InstrumentKind::Option;
    if (!option && in.kind != InstrumentKind::Stock && in.kind != InstrumentKind::Etf) {
        market::BrokerContract c;
        c.message = tr("Alpaca trades stocks, ETFs and single-leg options. %1 is none of those.").arg(in.code);
        done(c);
        return;
    }
    const QString code = in.code.trimmed().toUpper();
    if (code.isEmpty()) {
        market::BrokerContract c;
        c.message = tr("This instrument has no symbol to look up at Alpaca.");
        done(c);
        return;
    }
    // An option row without a size is not used: rows the chain cached before it stored the full detail carry no size,
    // status or penny flag, and would refuse every order as non-standard and price on the wrong ladder. It is looked up
    // again, and the answer replaces it.
    if (cache_)
        if (auto row = cache_->get(kId, code, kContractMaxAgeMs); row && (!option || row->detail.contains("size"))) {
            done(contract_from(*row, option, QDate::currentDate()));
            return;
        }
    QPointer<AlpacaOrderRouter> self(this);
    merger_.request(code, std::move(done), [self, code, option](std::function<void(market::BrokerContract)> complete) {
        // The record is stored (the cache is the router's own; a destroyed router stores nothing) and answered.
        auto answer = [self, complete, option](store::BrokerContractRow row) {
            if (self && self->cache_) self->cache_->put(row);
            complete(contract_from(row, option, QDate::currentDate()));
        };
        if (!self) return complete(lookup_refusal(code, market::FetchError::Other));
        if (option) {
            self->rest_.option_contract(code, [complete, code, answer](std::optional<OptionContractInfo> o, market::FetchError e) {
                if (!o) return complete(lookup_refusal(code, e));
                store::BrokerContractRow row;
                row.broker = kId;
                row.symbol = code;
                row.ref = o->asset_id;
                row.tradable = o->tradable;
                row.detail = option_contract_detail(*o);
                answer(row);
            });
        } else {
            self->rest_.asset(code, [complete, code, answer](std::optional<Asset> a, market::FetchError e) {
                if (!a) return complete(lookup_refusal(code, e));
                if (a->asset_class != "us_equity") {
                    market::BrokerContract c;
                    c.message = QCoreApplication::translate("AlpacaOrderRouter", "%1 is not a US stock or ETF at Alpaca.").arg(code);
                    return complete(c);
                }
                store::BrokerContractRow row;
                row.broker = kId;
                row.symbol = code;
                row.ref = a->id;
                row.tradable = a->tradable;
                row.detail = QJsonObject{{"status", a->status}, {"exchange", a->exchange}};
                answer(row);
            });
        }
    });
}

void AlpacaOrderRouter::preview(const market::OrderRequest& req, std::function<void(market::OrderPreview)> done) {
    (void)req;
    market::OrderPreview p;
    p.ok = false;
    p.message = tr("Alpaca does not preview orders.");
    done(p);
}

QString AlpacaOrderRouter::write_gate() {
    if (const QString why = trading_blocked(); !why.isEmpty()) return why;
    // A refused connection is not retried (ReconnectPolicy is not cleared): say so, rather than "connecting".
    if (refused_) return tr("Alpaca refused the trade-updates connection. Trading is blocked until the keys are fixed and the app is restarted. Not sent.");
    // Order updates come back on the stream: without it a write would go out with no fill or status coming back.
    // Starting it here means a refusal now is followed by the stream coming up.
    if (!listening_) {
        start_stream();
        return tr("Order updates are not connected yet; the app is connecting to Alpaca's trade updates. Not sent.");
    }
    if (reconciling_) return tr("Alpaca's orders and fills are being read again; order writes wait until that read succeeds. Not sent.");
    return {};
}

QString AlpacaOrderRouter::trading_blocked() const {
    // The account gates first (A1, item 2): a status Alpaca doesn't call ACTIVE, or a block on trading or on the account.
    const auto info = account_.info();
    if (!info) return tr("The Alpaca account has not been read yet.");
    if (info->status != "ACTIVE") return tr("Alpaca reports the account as %1.").arg(info->status.isEmpty() ? tr("not active") : info->status);
    if (info->trading_blocked) return tr("Alpaca has blocked trading on this account.");
    if (info->account_blocked) return tr("Alpaca has blocked this account.");
    return {};
}

// ---------------------------------------------------------------- the trade-updates connection
void AlpacaOrderRouter::start_stream() {
    if (stream_) return;
    AlpacaTradeStream::Callbacks cb;
    // The stream's callbacks run on its feed thread: they are posted to this router, which runs on the GUI thread.
    cb.frame = [this](const QJsonObject& frame) {
        QMetaObject::invokeMethod(this, [this, frame] { on_frame(frame); }, Qt::QueuedConnection);
    };
    cb.state = [this](AlpacaTradeStream::State s, QString message) {
        QMetaObject::invokeMethod(this, [this, s, message] { on_stream_state(s, message); }, Qt::QueuedConnection);
    };
    stream_ = std::make_unique<AlpacaTradeStream>(rest_.config(), std::move(cb), nullptr);
    stream_->start();
}

void AlpacaOrderRouter::on_stream_state(AlpacaTradeStream::State s, const QString& message) {
    if (s == AlpacaTradeStream::State::Listening) {
        // Each connection is a new generation: an op prepared on the last one is refused, not sent. What happened while the
        // stream was down is read back first: writes wait for that reconcile (review M5), and the positions are re-read
        // (A1 items 3 and 8).
        listening_ = true;
        refused_ = false;
        ++generation_;
        reconciling_ = true;
        qInfo().noquote() << "Alpaca trade updates: listening";
        account_.reload();
        reconcile_reads([](market::ReconcileResult) {});
        return;
    }
    if (listening_) {
        listening_ = false;
        ++generation_;
    }
    if (s == AlpacaTradeStream::State::Refused) {
        refused_ = true;
        qWarning().noquote() << "Alpaca trade updates refused:" << message;
    }
}

bool AlpacaOrderRouter::new_fill(const market::Execution& x) {
    if (x.exec_id.isEmpty()) return false;
    // A fill is new when the order's cumulative quantity passes what was already published. The stream's execution id
    // and the activity id are not known to match (plan, Still open 3), so the id alone can't decide this.
    if (x.cum_qty <= 0) {  // no cumulative quantity in the record: fall back to the id
        if (seen_execs_.contains(x.exec_id)) return false;
        seen_execs_.insert(x.exec_id);
        return true;
    }
    const double published = filled_hw_.value(x.broker_order_id, 0.0);
    if (x.cum_qty <= published + 1e-9) return false;
    filled_hw_[x.broker_order_id] = x.cum_qty;
    seen_execs_.insert(x.exec_id);
    return true;
}

void AlpacaOrderRouter::on_frame(const QJsonObject& frame) {
    TradeEvent e = map_trade_event(frame, account_.account_number(), now_ms());
    if (!e.update) {
        if (e.exec) emit_fill(*e.exec);
        return;
    }
    const bool known = annotate(e.order, *e.update);
    const bool leg = e.update->details && market::is_exit(e.update->details->bracket_role);
    if (!leg) {
        if (e.exec) emit_fill(*e.exec);
        publish_update(*e.update);
        return;
    }
    // A bracket's leg: its update first, so the order service names the exit (by its ref, or by its entry and role)
    // before its fill arrives; a fill first would find no order and become an outside one.
    if (e.exec && e.update->app_owned && !e.update->handle.order_ref.isEmpty()) e.exec->order_ref = e.update->handle.order_ref;
    if (!known) return hold_leg(e.order, *e.update, e.exec);
    publish_update(*e.update);
    if (e.exec) emit_leg_fill(*e.exec);
}

void AlpacaOrderRouter::emit_leg_fill(market::Execution x) {
    // The hub keeps order within a topic, not across: a fill queued behind a delivery of executions already waiting would
    // reach the order service before the leg's update. Published on a later turn, it comes after.
    QMetaObject::invokeMethod(
        this, [this, alive = std::weak_ptr<int>(alive_), x = std::move(x)] {
            if (!alive.expired()) emit_fill(x);
        },
        Qt::QueuedConnection);
}

void AlpacaOrderRouter::emit_fill(market::Execution x) {
    if (!new_fill(x)) return;
    account_.expect_fill(x.symbol, x.side == market::Side::Sell ? -x.qty : x.qty);
    publish_execution(x);
    account_.reload();  // the position moved with the fill (A1 items 3 and 8)
}

// ---------------------------------------------------------------- reads and publishing
void AlpacaOrderRouter::read(const QString& path_and_query, market::RequestPriority priority,
                             std::function<void(const market::HttpResponse&)> done) {
    market::RequestScheduler::Request r;
    r.dedupe = "alpaca-order-read:" + path_and_query;
    r.priority = priority;
    r.label = path_and_query.section('?', 0, 0);
    AlpacaRest* rest = &rest_;
    r.build = [rest, path_and_query](const market::RequestScheduler::Request&) {
        market::HttpRequest h;
        h.url = QUrl(rest->config().trading_host() + path_and_query);
        h.headers = rest->config().auth_headers();
        return h;
    };
    rest_.scheduler().submit(std::move(r), std::move(done));
}

void AlpacaOrderRouter::publish_update(market::OrderUpdate u) {
    // The app's orders not yet ended, as last published: a reconcile looks up any that its reads don't return.
    if (u.app_owned && !u.warning_only && !u.handle.order_ref.isEmpty()) {
        if (market::order_state_terminal(u.state)) open_refs_.remove(u.handle.order_ref);
        else {
            // An update the router makes itself names no role or id: the exit's are kept.
            const Watched was = open_refs_.value(u.handle.order_ref);
            const bool exit = (u.details && market::is_exit(u.details->bracket_role)) || was.exit;
            const QString id = u.handle.broker_order_id.isEmpty() ? was.broker_id : u.handle.broker_order_id;
            open_refs_.insert(u.handle.order_ref, Watched{u.account, u.state == market::OrderState::Unknown, now_ms(), id, exit});
        }
    }
    // An entry published: the legs held for it follow, now and in order (before any later record of them).
    const QString release = u.details && u.details->bracket_role == market::BracketRole::Entry ? u.details->oca_group : QString();
    hub_.publish(market::OrdersTopic{kId}, std::move(u));
    if (!release.isEmpty() && held_legs_.contains(release)) flush_legs(release);
}

void AlpacaOrderRouter::watch_orders(const QVector<WatchedOrder>& orders) {
    open_refs_.clear();
    for (const auto& o : orders) {
        const bool exit = market::is_exit(o.bracket_role);
        open_refs_.insert(o.order_ref, Watched{o.account, o.unknown, 0, o.broker_order_id, exit});
        if (exit && !o.broker_order_id.isEmpty()) exit_refs_.insert(o.broker_order_id, o.order_ref);  // after a restart
        if (exit && !o.parent_ref.isEmpty()) {
            // The bracket's refs by its entry's: its legs are the app's by role, even those whose ids the app never learnt.
            auto& refs = bracket_refs_[o.parent_ref];
            (o.bracket_role == market::BracketRole::TakeProfit ? refs.first : refs.second) = o.order_ref;
        }
    }
}

void AlpacaOrderRouter::publish_execution(market::Execution x) { hub_.publish(market::ExecutionsTopic{kId}, std::move(x)); }

void AlpacaOrderRouter::publish_record(const TradeOrder& o, market::OrderState state, const QString& source, const QString& message) {
    market::OrderUpdate u = update_from(o, state, account_.account_number(), source, message);
    if (annotate(o, u)) publish_update(u);
    else hold_leg(o, u);
}

void AlpacaOrderRouter::publish_tree(const TradeOrder& o, const QString& source) {
    publish_record(o, state_for_status(o.status), source);  // the entry first: its legs then find their group
    for (const auto& leg : o.legs) publish_record(leg, state_for_status(leg.status), source);
}

bool AlpacaOrderRouter::annotate(const TradeOrder& o, market::OrderUpdate& u) {
    if (o.group_id.isEmpty() || !u.details) return true;  // not a bracket's order
    const market::BracketRole role = bracket_role_from_alpaca(o.group_role);
    u.details->oca_group = o.group_id;
    u.details->bracket_role = role;
    Group& g = groups_[o.group_id];
    if (role == market::BracketRole::Entry) {
        g.entry_id = o.id;
        if (is_app_order_ref(o.client_order_id)) {
            g.app = true;
            g.entry_ref = ref_from_client_id(o.client_order_id);
            if (const auto it = bracket_refs_.constFind(g.entry_ref); it != bracket_refs_.cend()) {
                g.take_profit_ref = it->first;
                g.stop_loss_ref = it->second;
            }
        }
        return true;  // its held legs follow it (publish_update)
    }
    if (!market::is_exit(role)) return true;
    if (!g.entry_id.isEmpty()) u.details->parent_broker_id = g.entry_id;
    // Its ref: a replacement leg carries the app's client id; otherwise the id the app learned, or the group's.
    QString ref = is_app_order_ref(o.client_order_id) ? ref_from_client_id(o.client_order_id) : exit_refs_.value(o.id);
    if (ref.isEmpty() && g.app) ref = role == market::BracketRole::TakeProfit ? g.take_profit_ref : g.stop_loss_ref;
    if (!ref.isEmpty()) exit_refs_.insert(o.id, ref);
    if (!ref.isEmpty() || g.app) {
        // The app's: by its ref, or (the app stopped before Alpaca's reply named the legs) by its parent and role.
        u.app_owned = true;
        u.handle.order_ref = ref;
        if (o.status == "held" && u.message.isEmpty()) u.message = tr("Held by Alpaca until the entry fills.");
        return true;
    }
    return !g.entry_id.isEmpty();  // a known group that isn't the app's: an outside order; an unknown one waits for its entry
}

void AlpacaOrderRouter::hold_leg(const TradeOrder& o, market::OrderUpdate u, std::optional<market::Execution> exec) {
    held_legs_[o.group_id].push_back({o, std::move(u), std::move(exec), now_ms()});
    if (!held_flush_.isActive()) held_flush_.start();
}

void AlpacaOrderRouter::flush_legs(const QString& group_id) {
    auto it = held_legs_.find(group_id);
    if (it == held_legs_.end()) return;
    std::vector<HeldLeg> legs = std::move(it.value());
    held_legs_.erase(it);
    for (auto& h : legs) {
        annotate(h.order, h.update);  // with what is known now; an unknown group's leg goes out as it is (an outside order)
        if (h.exec && h.update.app_owned && !h.update.handle.order_ref.isEmpty()) h.exec->order_ref = h.update.handle.order_ref;
        publish_update(h.update);
        if (h.exec) emit_leg_fill(*h.exec);
    }
    if (held_legs_.isEmpty()) held_flush_.stop();
}

void AlpacaOrderRouter::release_stale(Millis before) {
    if (busy_ > 0) return;  // an answer that may name their entry is still to come
    QStringList stale;
    for (auto it = held_legs_.cbegin(); it != held_legs_.cend(); ++it)
        if (!it->empty() && it->front().since <= before) stale << it.key();
    for (const auto& g : stale) flush_legs(g);
}

void AlpacaOrderRouter::read_nested(const QString& entry_id) {
    if (entry_id.isEmpty()) return;
    ++busy_;
    read("/v2/orders/" + QUrl::toPercentEncoding(entry_id) + "?nested=true", market::Interactive,
         [this, alive = std::weak_ptr<int>(alive_)](const market::HttpResponse& resp) {
             if (alive.expired()) return;
             --busy_;
             if (resp.status != 200) return;  // the legs are found by the stream or the next reconcile
             const TradeOrder o = parse_trade_order(QJsonDocument::fromJson(resp.body).object());
             if (!o.id.isEmpty()) publish_tree(o, "order_status");
         });
}

void AlpacaOrderRouter::lookup(const QString& ref, std::function<void(bool found, int status)> done) {
    // A bracket's exit has no client order id of the app's: it is looked up by its Alpaca id (B4).
    const Watched w = open_refs_.value(ref);
    const bool by_id = w.exit && !w.broker_id.isEmpty();
    const QString path = by_id ? "/v2/orders/" + QUrl::toPercentEncoding(w.broker_id)
                               : "/v2/orders:by_client_order_id?client_order_id=" + QUrl::toPercentEncoding(wire_client_id(ref));
    read(path, market::Interactive,
         [this, alive = std::weak_ptr<int>(alive_), ref, by_id, done = std::move(done)](const market::HttpResponse& resp) {
             if (alive.expired()) return;  // the router closed while the reply was in flight
             if (resp.status == 200) {
                 const TradeOrder o = parse_trade_order(QJsonDocument::fromJson(resp.body).object());
                 if (!o.id.isEmpty()) {
                     publish_tree(o, "order_status");
                     return done(true, resp.status);
                 }
             }
             // Not at Alpaca (404) or the look failed: Unknown, shown with the check made. Nothing is resent.
             market::OrderUpdate u;
             u.handle.broker = kId;
             u.handle.order_ref = ref;
             u.state = market::OrderState::Unknown;
             u.account = account_.account_number();
             u.app_owned = true;
             u.source = "local";
             u.time = now_ms();
             u.message = resp.status != 404 ? tr("Checking the order with Alpaca failed (HTTP %1). Still unknown; not resent.").arg(resp.status)
                         : by_id            ? tr("Alpaca has no order with this id. Not resent.")
                                            : tr("Alpaca has no order with this client order id. Checked by client order id; not resent.");
             publish_update(u);
             done(false, resp.status);
         });
}

// ---------------------------------------------------------------- dispatch
void AlpacaOrderRouter::dispatch(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) {
    switch (op.kind) {
    case market::OrderOp::Place: place(op, std::move(done)); return;
    case market::OrderOp::Amend: amend(op, std::move(done)); return;
    case market::OrderOp::Cancel: cancel(op, std::move(done)); return;
    }
}

// The checks an op gets at its write: connection generation, the trading block (never for a cancel, decision 0011), its
// deadline, then the order service's own view. "" = it may be written.
static QString write_problem(const market::OrderOp& op, quint64 generation, const QString& blocked) {
    return market::op_problem(op, generation, op.kind == market::OrderOp::Cancel ? QString() : blocked, now_ms(), op.deadline,
                              QObject::tr("The order waited too long and was not sent."));
}

void AlpacaOrderRouter::place(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) {
    market::HttpRequest h;
    h.method = "POST";
    h.url = QUrl(rest_.config().trading_host() + "/v2/orders");
    h.headers = rest_.config().auth_headers();
    h.body = QJsonDocument(place_body(op.request)).toJson(QJsonDocument::Compact);
    h.timeout_ms = 10000;  // an unclear answer is looked up after this, not after the 60 s default
    const QString ref = op.request.order_ref;
    lane_.send(
        h, op.deadline,
        [this, op]() -> QString {
            const bool option = op.request.instrument.is_option();
            // The app decides open or close for every option (plan A4, item 2); none would leave Alpaca to guess.
            if (option && position_intent(op.request).isEmpty())
                return tr("The order doesn't say whether it opens or closes a position. Not sent.");
            if (const QString f = live_feed_problem(op); !f.isEmpty()) return f;
            return write_problem(op, generation_, write_gate());
        },
        [done](bool sent, QString message) { done({sent, {}, message}); },
        [this, alive = std::weak_ptr<int>(alive_), ref](const market::HttpResponse& resp) {
            if (alive.expired()) return;  // the router closed while the reply was in flight
            if (resp.status == 200) {
                TradeOrder o = parse_trade_order(QJsonDocument::fromJson(resp.body).object());
                if (!o.id.isEmpty()) {
                    if (o.client_order_id.isEmpty()) o.client_order_id = wire_client_id(ref);  // the reply should carry it; the ref is what we sent
                    publish_tree(o, "order_status");
                    return;
                }
            }
            const ApiError e = parse_error(resp.status, resp.body);
            if (e.definite()) {
                // Alpaca refused the order itself. Nothing is open at Alpaca, so this is final.
                TradeOrder none;
                none.client_order_id = wire_client_id(ref);
                publish_update(update_from(none, market::OrderState::Rejected, account_.account_number(), "error",
                                           e.message.isEmpty() ? tr("Alpaca rejected the order.") : e.message));
                return;
            }
            // No answer, a 5xx, a 429 or an unreadable reply: the order may exist at Alpaca. Unknown, looked up, never resent.
            TradeOrder none;
            none.client_order_id = wire_client_id(ref);
            publish_update(update_from(none, market::OrderState::Unknown, account_.account_number(), "local",
                                       tr("Alpaca's answer to the order is unclear (HTTP %1). Checking it by client order id; not resent.")
                                           .arg(resp.status)));
            lookup(ref, [](bool, int) {});
        });
}

void AlpacaOrderRouter::dispatch_bracket(const market::OrderOp& entry, const market::OrderOp& take_profit, const market::OrderOp& stop_loss,
                                         std::function<void(QVector<market::DispatchResult>)> done) {
    const std::array<market::OrderOp, 3> ops{entry, take_profit, stop_loss};
    auto all = [](bool sent, const QString& message) {
        const market::DispatchResult r{sent, {}, message};
        return QVector<market::DispatchResult>{r, r, r};
    };
    // What Alpaca takes as a bracket: a stock entry (market or limit), a limit take profit, a stop or stop-limit stop loss,
    // one symbol, one quantity, the exits on the other side.
    bool shape = entry.request.bracket_role == market::BracketRole::Entry && take_profit.request.bracket_role == market::BracketRole::TakeProfit &&
                 stop_loss.request.bracket_role == market::BracketRole::StopLoss && !entry.request.bracket_id.isEmpty() &&
                 !entry.request.instrument.is_option() &&
                 (entry.request.type == market::OrderType::Limit || entry.request.type == market::OrderType::Market) &&
                 take_profit.request.type == market::OrderType::Limit && market::has_stop(stop_loss.request.type);
    for (const auto& op : ops) {
        shape = shape && op.kind == market::OrderOp::Place && op.request.instrument.code == entry.request.instrument.code &&
                op.request.bracket_id == entry.request.bracket_id && op.request.account == entry.request.account &&
                std::abs(op.request.quantity - entry.request.quantity) < 1e-9;
        if (&op != &ops[0]) shape = shape && op.request.side != entry.request.side;
    }
    if (!shape) {
        done(all(false, tr("Not a bracket Alpaca takes: a stock entry (market or limit) and its two exits, for one symbol and quantity.")));
        return;
    }
    Millis deadline = 0;
    for (const auto& op : ops)
        if (op.deadline > 0) deadline = deadline == 0 ? op.deadline : std::min(deadline, op.deadline);
    market::HttpRequest h;
    h.method = "POST";
    h.url = QUrl(rest_.config().trading_host() + "/v2/orders");
    h.headers = rest_.config().auth_headers();
    h.body = QJsonDocument(bracket_body(entry.request, take_profit.request, stop_loss.request)).toJson(QJsonDocument::Compact);
    h.timeout_ms = 10000;
    const std::array<QString, 3> refs{entry.request.order_ref, take_profit.request.order_ref, stop_loss.request.order_ref};
    // The legs are named in the reply, or in the stream before it: either finds the app's refs by the entry's. Until
    // Alpaca answers, held legs aren't published as outside orders (busy_).
    lane_.send(
        h, deadline,
        [this, ops]() -> QString {
            // Every leg's checks at the write: one that fails refuses the bracket (it is one request).
            for (const auto& op : ops) {
                if (const QString f = live_feed_problem(op); !f.isEmpty()) return f;
                if (const QString w = write_problem(op, generation_, write_gate()); !w.isEmpty()) return w;
            }
            return {};
        },
        [this, alive = std::weak_ptr<int>(alive_), refs, done, all](bool sent, QString message) {
            if (sent && !alive.expired()) {
                bracket_refs_.insert(refs[0], {refs[1], refs[2]});
                ++busy_;  // until the answer
            }
            done(all(sent, message));
        },
        [this, alive = std::weak_ptr<int>(alive_), refs](const market::HttpResponse& resp) {
            if (alive.expired()) return;
            --busy_;
            if (resp.status == 200) {
                TradeOrder o = parse_trade_order(QJsonDocument::fromJson(resp.body).object());
                if (!o.id.isEmpty()) {
                    if (o.client_order_id.isEmpty()) o.client_order_id = wire_client_id(refs[0]);
                    publish_tree(o, "order_status");
                    if (o.legs.empty()) read_nested(o.id);  // a reply without its legs: ask for them
                    return;
                }
            }
            const ApiError e = parse_error(resp.status, resp.body);
            const QString account = account_.account_number();
            for (const auto& ref : refs) {
                // One request: Alpaca took all three or none. A refusal ends the three; an unclear answer leaves them Unknown.
                TradeOrder none;
                none.client_order_id = wire_client_id(ref);
                market::OrderUpdate u = e.definite()
                    ? update_from(none, market::OrderState::Rejected, account, "error", e.message.isEmpty() ? tr("Alpaca rejected the bracket.") : e.message)
                    : update_from(none, market::OrderState::Unknown, account, "local",
                                  tr("Alpaca's answer to the bracket is unclear (HTTP %1). Checking it; not resent.").arg(resp.status));
                u.handle.order_ref = ref;  // an exit has no client id at Alpaca: its update names the app's ref
                u.app_owned = true;
                publish_update(u);
                if (ref != refs[0] && open_refs_.contains(ref)) open_refs_[ref].exit = true;  // never looked up by a client id
            }
            if (e.definite()) return;
            // The entry by its client id; then, by its id, with its legs nested (a lookup by client id doesn't nest them).
            ++busy_;
            lookup(refs[0], [this, alive = std::weak_ptr<int>(alive_), entry_ref = refs[0]](bool found, int) {
                if (alive.expired()) return;
                --busy_;
                if (!found) return;
                for (auto it = groups_.cbegin(); it != groups_.cend(); ++it)
                    if (it->entry_ref == entry_ref) return read_nested(it->entry_id);
            });
        });
}

// A live market order needs a real-time feed (plan A2, item 4; A4, item 3): SIP for a stock, OPRA for an option. So does
// a live stop, which becomes a market order when touched (B1), on a place and on an amend. A stop-limit becomes a limit
// order. Empty when the feed is fine.
QString AlpacaOrderRouter::live_feed_problem(const market::OrderOp& op) const {
    const auto type = op.request.type;
    if (op.paper != market::PaperFlag::Live || (type != market::OrderType::Market && type != market::OrderType::Stop)) return {};
    const bool option = op.request.instrument.is_option();
    const QString feed = option ? rest_.config().option_feed() : rest_.config().effective_feed();
    if (market_order_feed_ok(feed, false, option)) return {};
    return tr("A live %1 order needs the %2 feed; this account reads %3. Not sent.")
        .arg(type == market::OrderType::Stop ? tr("stop") : tr("market"), option ? "OPRA" : "SIP", feed);
}

void AlpacaOrderRouter::amend(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) {
    market::HttpRequest h;
    h.method = "PATCH";
    h.url = QUrl(rest_.config().trading_host() + "/v2/orders/" + op.broker_order_id);
    h.headers = rest_.config().auth_headers();
    h.body = QJsonDocument(amend_body(op.request)).toJson(QJsonDocument::Compact);
    h.timeout_ms = 10000;
    const QString old_ref = op.replaces_ref;
    const QString old_id = op.broker_order_id;
    const QString new_ref = op.request.order_ref;
    lane_.send(
        h, op.deadline,
        [this, op]() -> QString {
            // Alpaca names the order in its reply: until then an empty id would make the PATCH go to /v2/orders/.
            if (op.broker_order_id.isEmpty()) return tr("Alpaca hasn't confirmed this order yet, so it can't be changed. Not sent.");
            // An amend is a replace: Alpaca makes a new order, so a live stop's new price needs the same feed as a new one.
            if (const QString f = live_feed_problem(op); !f.isEmpty()) return f;
            return write_problem(op, generation_, write_gate());
        },
        [done](bool sent, QString message) { done({sent, {}, message}); },
        [this, alive = std::weak_ptr<int>(alive_), old_ref, old_id, new_ref](const market::HttpResponse& resp) {
            if (alive.expired()) return;  // the router closed while the reply was in flight
            if (resp.status == 200) {
                TradeOrder n = parse_trade_order(QJsonDocument::fromJson(resp.body).object());
                if (!n.id.isEmpty()) {
                    if (n.client_order_id.isEmpty()) n.client_order_id = wire_client_id(new_ref);
                    // A 200 is not a replacement: the old order is PendingReplace until Alpaca's replaced event (the stream)
                    // or a reconcile read says so. Replaced is final in the journal, so it must not come from here.
                    publish_update(update_from(TradeOrder{old_id, wire_client_id(old_ref)}, market::OrderState::PendingReplace, account_.account_number(),
                                               "order_status", tr("Replace sent to Alpaca.")));
                    publish_record(n, state_for_status(n.status), "order_status");
                    return;
                }
            }
            if (resp.status == 404) {
                // Alpaca has no such order: it isn't Working, and a warning would undo the change to Working (review M2).
                publish_update(update_from(TradeOrder{old_id, wire_client_id(old_ref)}, market::OrderState::Unknown, account_.account_number(),
                                           "error", tr("Alpaca has no order with this id. The change is not made; checking.")));
                TradeOrder none;
                none.client_order_id = wire_client_id(new_ref);
                publish_update(update_from(none, market::OrderState::Rejected, account_.account_number(), "error",
                                           tr("Alpaca has no order to change, so the change did not take effect.")));
                return;
            }
            const ApiError e = parse_error(resp.status, resp.body);
            if (e.definite()) {
                // The change is refused and the order stands as it was.
                market::OrderUpdate u = update_from(TradeOrder{old_id, wire_client_id(old_ref)}, market::OrderState::Unknown, account_.account_number(),
                                                    "error", e.message.isEmpty() ? tr("Alpaca refused the change.") : e.message);
                u.warning_only = true;
                u.change_refused = true;
                u.refusal_certain = true;  // a definite answer: the change is refused
                publish_update(u);
                // The replacement order was created for this change; Alpaca never took it, so it is rejected too.
                TradeOrder none;
                none.client_order_id = wire_client_id(new_ref);
                publish_update(update_from(none, market::OrderState::Rejected, account_.account_number(), "error",
                                           e.message.isEmpty() ? tr("Alpaca refused the change.") : e.message));
                return;
            }
            // Unclear: the replacement may exist. Looked up by its client order id; nothing is resent. A replacement Alpaca
            // doesn't have never took effect: it is Rejected, and that undoes the pending change on the order it replaces.
            lookup(new_ref, [this, alive = std::weak_ptr<int>(alive_), new_ref](bool found, int status) {
                if (found || status != 404 || alive.expired()) return;
                TradeOrder none;
                none.client_order_id = wire_client_id(new_ref);
                publish_update(update_from(none, market::OrderState::Rejected, account_.account_number(), "lookup",
                                           tr("Alpaca has no order for this change; it did not take effect.")));
            });
        });
}

void AlpacaOrderRouter::cancel(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) {
    market::HttpRequest h;
    h.method = "DELETE";
    h.timeout_ms = 10000;
    h.url = QUrl(rest_.config().trading_host() + "/v2/orders/" + op.broker_order_id);
    h.headers = rest_.config().auth_headers();
    const QString ref = op.request.order_ref;
    const QString id = op.broker_order_id;
    lane_.send(
        h, op.deadline,
        [this, op]() -> QString {
            if (op.broker_order_id.isEmpty()) return tr("Alpaca hasn't confirmed this order yet, so it can't be cancelled. Not sent.");
            return write_problem(op, generation_, QString());
        },
        [done, id](bool sent, QString message) { done({sent, id, message}); },
        [this, alive = std::weak_ptr<int>(alive_), ref, id](const market::HttpResponse& resp) {
            if (alive.expired()) return;  // the router closed while the reply was in flight
            if (resp.status == 200 || resp.status == 204) {
                // The cancel is on its way; Cancelled comes from Alpaca's canceled event or a reconcile read.
                market::OrderUpdate u = update_from(TradeOrder{id, wire_client_id(ref)}, market::OrderState::PendingCancel, account_.account_number(),
                                                    "order_status", tr("Cancel sent to Alpaca."));
                publish_update(u);
                return;
            }
            if (resp.status == 404) {
                // Alpaca has no such order: it isn't Working, so a warning (which restores Working) would be wrong (review M2).
                publish_update(update_from(TradeOrder{id, wire_client_id(ref)}, market::OrderState::Unknown, account_.account_number(),
                                           "error", tr("Alpaca has no order with this id. Not cancelled; checking it again.")));
                lookup(ref, [](bool, int) {});
                return;
            }
            const ApiError e = parse_error(resp.status, resp.body);
            if (e.definite()) {
                market::OrderUpdate u = update_from(TradeOrder{id, wire_client_id(ref)}, market::OrderState::Unknown, account_.account_number(), "error",
                                                    e.message.isEmpty() ? tr("Alpaca refused the cancel.") : e.message);
                u.warning_only = true;
                u.change_refused = true;
                u.refusal_certain = true;  // a definite answer: the change is refused
                u.refused = market::OrderUpdate::Refused::Cancel;
                publish_update(u);
            }
            // Unclear: the order service's 10 s wait ends in Unknown and reconciles. Not resent.
        });
}

// ---------------------------------------------------------------- reconcile
void AlpacaOrderRouter::reconcile(std::function<void(market::ReconcileResult)> done) {
    start_stream();
    reconcile_reads(std::move(done));
}

void AlpacaOrderRouter::reconcile_reads(std::function<void(market::ReconcileResult)> done) {
    // Since the last good reconcile (a minute of overlap), or three days back for the first one.
    const Millis since = last_reconcile_ > 0 ? last_reconcile_ - 60000 : now_ms() - 3LL * 86400000LL;
    const QString after = QDateTime::fromMSecsSinceEpoch(since, QTimeZone::utc()).toString(Qt::ISODate);
    const Millis started = now_ms();
    struct Pass {
        int left{3};
        bool ok{true};
        QString message;
        QStringList sources;
        // The fills wait for both order reads (DEF-07): an activity names no client order id, so a fill published first
        // could not be matched to an app order that has no Alpaca id yet, and would become an outside order. The records
        // give each fill its order's ref, and they reach the order service before the fills do.
        int order_reads_left{2};
        bool fills_read{false};
        std::vector<market::Execution> fills;
        QHash<QString, QString> app_refs;  // Alpaca order id -> the app's order ref, from the order records
        int lookups_left{0};
        int lookups_failed{0};
    };
    auto pass = std::make_shared<Pass>();
    QPointer<AlpacaOrderRouter> self(this);
    ++busy_;  // held legs wait for this pass: its reads may name their entry
    auto note_ref = [this, pass](const TradeOrder& o) {
        if (is_app_order_ref(o.client_order_id)) pass->app_refs.insert(o.id, ref_from_client_id(o.client_order_id));
        else if (const auto it = exit_refs_.constFind(o.id); it != exit_refs_.cend()) pass->app_refs.insert(o.id, it.value());  // a leg (B4)
        for (const auto& leg : o.legs)
            if (const auto it = exit_refs_.constFind(leg.id); it != exit_refs_.cend()) pass->app_refs.insert(leg.id, it.value());
    };
    // A bracket's legs are listed on their own (nested=false): its entries go first, so the legs find their group; the
    // legs of an entry the other read returns wait for it (held back), and both reads flush what is left.
    auto take_list = [this, note_ref](const QByteArray& body, const QString& source) {
        std::vector<TradeOrder> list;
        for (const auto& v : QJsonDocument::fromJson(body).array()) {
            TradeOrder o = parse_trade_order(v.toObject());
            if (!o.id.isEmpty()) list.push_back(std::move(o));
        }
        std::stable_partition(list.begin(), list.end(), [](const TradeOrder& o) { return o.group_role == "entry"; });
        for (const auto& o : list) {
            publish_tree(o, source);
            note_ref(o);
        }
    };
    auto flush_fills = [this, pass] {
        if (!pass->fills_read || pass->order_reads_left > 0 || pass->lookups_left > 0) return;
        for (auto x : pass->fills) {
            if (const auto it = pass->app_refs.constFind(x.broker_order_id); it != pass->app_refs.constEnd()) x.order_ref = it.value();
            if (new_fill(x)) publish_execution(x);
        }
        pass->fills.clear();
    };
    // The app's orders not yet ended that neither order read returned: the closed read goes by submit time, so an order
    // placed before the last reconcile and ended while the stream was down is in neither (A3 safety review, item 1; fixed
    // in A4). Each is looked up by its client order id, within this pass. Run once, after both order reads succeed.
    std::function<void()> lookup_missing;
    auto finish = [self, pass, started, done](const QString& source, bool ok, const QString& message) {
        if (!ok) {
            pass->ok = false;
            pass->message = message;
        } else {
            pass->sources << source;
        }
        if (--pass->left > 0) return;
        if (self) {
            self->reconciling_ = !pass->ok;  // writes wait for a read that succeeds (review M5)
            if (pass->ok) self->last_reconcile_ = started;
            // The pass is over: a leg held since before it started, whose entry neither read nor lookup named, is not
            // the app's (or its entry is past the reads): published as it is.
            --self->busy_;
            self->release_stale(started);
        }
        done({pass->ok, pass->sources, pass->message});
    };
    lookup_missing = [this, pass, finish, note_ref, started, flush_fills] {
        if (pass->order_reads_left > 0) return;
        if (!pass->ok) return;
        QStringList missing;
        const QString account = account_.account_number();
        const auto seen = pass->app_refs.values();
        for (auto it = open_refs_.cbegin(); it != open_refs_.cend(); ++it)
            // This login's account only: after a switch of keys, the other account's orders aren't here to find. A
            // bracket's exit is looked up by its Alpaca id (it has no client id of the app's); one without an id is left.
            if (!seen.contains(it.key()) && (it->account.isEmpty() || it->account == account) && (!it->exit || !it->broker_id.isEmpty()))
                missing << it.key();
        if (missing.isEmpty()) return;
        ++pass->left;  // one more source: the lookups, finished when the last answers
        pass->lookups_left = int(missing.size());
        auto one_done = [pass, finish, flush_fills] {
            if (--pass->lookups_left > 0) return;
            flush_fills();
            // A failed lookup doesn't fail the pass: the order keeps its state (still counted as open), and the next
            // reconcile looks again. Writes don't wait on one order's lookup.
            finish(pass->lookups_failed == 0 ? QStringLiteral("order lookups")
                                             : QStringLiteral("order lookups (%1 failed)").arg(pass->lookups_failed),
                   true, {});
        };
        for (const auto& ref : missing) {
            const Watched w = open_refs_.value(ref);
            const QString path = w.exit ? "/v2/orders/" + QUrl::toPercentEncoding(w.broker_id)
                                        : "/v2/orders:by_client_order_id?client_order_id=" + QUrl::toPercentEncoding(wire_client_id(ref));
            read(path, market::Background,
                 [this, alive = std::weak_ptr<int>(alive_), ref, pass, note_ref, started, one_done](const market::HttpResponse& resp) {
                     if (alive.expired()) return;
                     if (resp.status == 200) {
                         const TradeOrder o = parse_trade_order(QJsonDocument::fromJson(resp.body).object());
                         if (!o.id.isEmpty()) {
                             publish_tree(o, "order_status");
                             note_ref(o);  // its fills in this pass take its ref
                             return one_done();
                         }
                     }
                     if (resp.status == 404) {
                         // Not at Alpaca. Shown as Unknown, unless it already is, or the router has heard of the order since
                         // this pass began (its send was answered meanwhile): then the 404 is older than what is known.
                         const auto it = open_refs_.constFind(ref);
                         if (it != open_refs_.constEnd() && !it->unknown && it->touched < started) {
                             market::OrderUpdate u;
                             u.handle.broker = kId;
                             u.handle.order_ref = ref;
                             u.state = market::OrderState::Unknown;
                             u.account = account_.account_number();
                             u.app_owned = true;
                             u.source = "local";
                             u.time = now_ms();
                             u.message = open_refs_.value(ref).exit ? tr("Alpaca has no order with this id. Not resent.")
                                                                    : tr("Alpaca has no order with this client order id. Checked by client order id; not resent.");
                             publish_update(u);
                         }
                     } else {
                         ++pass->lookups_failed;
                         qWarning().noquote() << "Alpaca: reconcile order lookup failed, HTTP" << resp.status << "- the order keeps its state";
                     }
                     one_done();
                 });
        }
    };
    read("/v2/orders?status=open&limit=500&nested=false", market::Background,
         [this, alive = std::weak_ptr<int>(alive_), finish, pass, take_list, flush_fills, lookup_missing](const market::HttpResponse& resp) {
             if (alive.expired()) return;  // the router closed while the reply was in flight
             --pass->order_reads_left;
             if (resp.status != 200) {
                 flush_fills();
                 return finish("open orders", false, tr("Open orders read failed (HTTP %1).").arg(resp.status));
             }
             take_list(resp.body, "open_order");
             lookup_missing();  // first: the fills wait for its records
             flush_fills();
             finish("open orders", true, {});
         });
    read("/v2/orders?status=closed&limit=500&nested=false&after=" + QUrl::toPercentEncoding(after), market::Background,
         [this, alive = std::weak_ptr<int>(alive_), finish, pass, take_list, flush_fills, lookup_missing](const market::HttpResponse& resp) {
             if (alive.expired()) return;  // the router closed while the reply was in flight
             --pass->order_reads_left;
             if (resp.status != 200) {
                 flush_fills();
                 return finish("completed orders", false, tr("Closed orders read failed (HTTP %1).").arg(resp.status));
             }
             take_list(resp.body, "completed_order");
             lookup_missing();
             flush_fills();
             finish("completed orders", true, {});
         });
    // Fills from the activities, every page (0013 minor 8, fixed in A4). Executions the stream already published are
    // skipped (new_fill). The activity id is taken as the execution id: unmeasured (plan Still open 3), see 0013.
    auto acc = std::make_shared<std::vector<market::Execution>>();
    read_fills(after, {}, acc, 0, [pass, finish, flush_fills, acc](bool ok, const QString& message) {
        if (!ok) return finish("executions", false, message);
        // Oldest first within each order, so a partial fill is published before the fill after it.
        std::stable_sort(acc->begin(), acc->end(), [](const market::Execution& a, const market::Execution& b) {
            return a.broker_order_id != b.broker_order_id ? a.broker_order_id < b.broker_order_id : a.cum_qty < b.cum_qty;
        });
        pass->fills = std::move(*acc);
        pass->fills_read = true;
        flush_fills();  // now, or when the last order read arrives
        finish("executions", true, {});
    });
}

void AlpacaOrderRouter::read_fills(const QString& after, const QString& page_token, std::shared_ptr<std::vector<market::Execution>> acc,
                                   int pages, std::function<void(bool ok, const QString& message)> done) {
    QString path = "/v2/account/activities/FILL?direction=asc&page_size=" + QString::number(kFillsPageSize) +
                   "&after=" + QUrl::toPercentEncoding(after);
    if (!page_token.isEmpty()) path += "&page_token=" + QUrl::toPercentEncoding(page_token);
    read(path, market::Background,
         [this, alive = std::weak_ptr<int>(alive_), after, acc, pages, done = std::move(done)](const market::HttpResponse& resp) {
             if (alive.expired()) return;  // the router closed while the reply was in flight
             if (resp.status != 200) return done(false, tr("Fills read failed (HTTP %1).").arg(resp.status));
             const QString account = account_.account_number();
             const QJsonArray page = QJsonDocument::fromJson(resp.body).array();
             QString last_id;
             for (const auto& v : page) {
                 const QJsonObject a = v.toObject();
                 market::Execution x;
                 x.account = account;
                 x.exec_id = str_of(a.value("id"));
                 x.symbol = str_of(a.value("symbol"));
                 x.side = side_of(str_of(a.value("side")));
                 x.qty = or_zero(num_of(a.value("qty")));
                 x.price = or_zero(num_of(a.value("price")));
                 x.time = time_of(a.value("transaction_time"));
                 x.broker_order_id = str_of(a.value("order_id"));
                 x.perm_ref = x.broker_order_id;
                 x.cum_qty = or_zero(num_of(a.value("cum_qty")));
                 last_id = x.exec_id;
                 acc->push_back(x);
             }
             // A full page may have more after it: the next starts after its last activity's id.
             if (page.size() < kFillsPageSize) return done(true, {});
             if (last_id.isEmpty()) return done(false, tr("A page of fills ended without an id, so the next can't be read."));
             if (pages + 1 >= kFillsMaxPages)
                 return done(false, tr("At least %1 fills since the last check; read them in Alpaca's own app.").arg(kFillsPageSize * kFillsMaxPages));
             read_fills(after, last_id, acc, pages + 1, done);
         });
}

}  // namespace swa::alpaca::trading
