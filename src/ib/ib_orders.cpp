// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_orders.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QPointer>

#include <cmath>

#include "base/base.hpp"
#include "ib/ib.hpp"
#include "ib/ib_account.hpp"
#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "ibproto/ib_errors.hpp"
#include "market/symbology.hpp"

namespace swa::ib {

using market::OrderState;

namespace {

Millis now_ms() { return QDateTime::currentMSecsSinceEpoch(); }
constexpr int kRuleWaitMs = 5000;

// Errors about an order that leave it as it was: a cancel or modify IB refused, notices about attributes.
bool leaves_order_alive(int code) {
    return code == 161 || code == 10147 || code == 10148 || code == 10149 || (code >= 2100 && code < 2200) || code == 399 ||
           code == 10349;
}

}  // namespace

IbOrderRouter::IbOrderRouter(IbClient& client, IbContracts& contracts, hub::DataHub& hub, QObject* parent)
    : QObject(parent), client_(client), contracts_(contracts), hub_(hub), client_id_(client.config().client_id) {
    using namespace ibproto;
    client_.on_message(msg_in::OrderStatus, [this](FieldReader& r) {
        OrderStatus s;
        if (decode_order_status(r, s)) on_order_status(s);
    });
    client_.on_message(msg_in::OpenOrder, [this](FieldReader& r) {
        OpenOrder o;
        if (decode_open_order(r, o)) on_open_order(o, false);
    });
    client_.on_message(msg_in::CompletedOrder, [this](FieldReader& r) {
        OpenOrder o;
        if (decode_completed_order(r, o)) on_open_order(o, true);
    });
    client_.on_message(msg_in::OpenOrderEnd, [this](FieldReader& r) {
        if (!decode_open_order_end(r)) return;
        QMetaObject::invokeMethod(this, [this] {
            if (!rec_) return;
            rec_->open = true;
            if (rec_->completed && rec_->execs) finish_reconcile(true, {});
        }, Qt::QueuedConnection);
    });
    client_.on_message(msg_in::CompletedOrdersEnd, [this](FieldReader& r) {
        if (!decode_completed_orders_end(r)) return;
        QMetaObject::invokeMethod(this, [this] {
            if (!rec_) return;
            rec_->completed = true;
            if (rec_->open && rec_->execs) finish_reconcile(true, {});
        }, Qt::QueuedConnection);
    });
    client_.on_message(msg_in::ExecDetails, [this](FieldReader& r) {
        Execution e;
        if (!decode_exec_details(r, e) || e.order_id <= 0 || e.client_id != client_id_) return;
        const int floor = e.order_id + 1;
        client_.post([floor](Connection& c) { c.raise_next_id(floor); });
    });
    client_.on_message(msg_in::ExecDetailsEnd, [this](FieldReader& r) {
        int req = 0;
        if (!decode_exec_details_end(r, req)) return;
        QMetaObject::invokeMethod(this, [this, req] {
            if (!rec_ || rec_->exec_req != req) return;
            rec_->execs = true;
            if (rec_->open && rec_->completed) finish_reconcile(true, {});
        }, Qt::QueuedConnection);
    });
    client_.on_message(msg_in::MarketRule, [this](FieldReader& r) {
        MarketRule rule;
        if (decode_market_rule(r, rule)) on_market_rule(rule);
    });
    client_.on_error([this](const ErrorMsg& e) { on_error(e); });
    client_.on_ready([this](Connection&) { read_only_ = false; });  // a new connection: TWS's settings may have changed
    client_.on_lost([this] {
        link_down_ = false;
        std::map<int, std::function<void(market::OrderPreview)>> previews;
        {
            std::lock_guard l(m_);
            previews.swap(previews_);
        }
        QMetaObject::invokeMethod(this, [this, previews] {
            for (const auto& [id, done] : previews) {
                market::OrderPreview p;
                p.message = tr("The connection to TWS was lost.");
                done(p);
            }
            if (rec_) finish_reconcile(false, tr("The connection to TWS was lost during the check."));
        }, Qt::QueuedConnection);
    });
}

IbOrderRouter::~IbOrderRouter() = default;

QString IbOrderRouter::broker_id() const { return kId; }

market::BrokerCapabilities IbOrderRouter::capabilities() const {
    market::BrokerCapabilities c;
    c.order_types = {market::OrderType::Limit, market::OrderType::Market};
    c.tifs = {market::Tif::Day};
    c.preview = true;
    c.fractional_shares = false;
    c.outside_rth = false;
    c.options = true;
    c.multi_leg = false;
    c.reports_commission = true;
    c.modify_keeps_id = true;
    return c;
}

quint64 IbOrderRouter::connection_generation() const {
    // A reconnect, or TWS losing and regaining its own link to IB (1100 / 1101 / 1102), starts a new generation.
    return (client_.connections() << 16) + link_epoch_.load();
}

QString IbOrderRouter::trading_blocked() const {
    if (!client_.connected()) return tr("Not connected to TWS or IB Gateway.");
    if (!client_.trading_allowed()) return tr("This is a remote connection to TWS: data only, trading is disabled.");
    if (read_only_)
        return tr("TWS is set to Read-Only API. Untick it in TWS (Global Configuration → API → Settings), then reconnect.");
    if (link_down_) return tr("TWS has lost its connection to IB's servers. Orders can be sent once it is restored.");
    return {};
}

bool IbOrderRouter::own(int client_id) const { return client_id == client_id_; }

QString IbOrderRouter::id_text(int order_id, int client_id) const {
    // Order ids are per client: another client's id 12 is not ours.
    return own(client_id) ? QString::number(order_id) : QString("c%1:%2").arg(client_id).arg(order_id);
}

QString IbOrderRouter::ref_of(int order_id) const {
    std::lock_guard l(m_);
    return refs_.value(order_id);
}

market::OrderState IbOrderRouter::map_status(const QString& status, double filled) {
    if (status == "PendingSubmit" || status == "ApiPending") return OrderState::Submitting;
    if (status == "PreSubmitted" || status == "Submitted") return filled > 0 ? OrderState::PartiallyFilled : OrderState::Working;
    if (status == "PendingCancel") return OrderState::PendingCancel;
    if (status == "Cancelled" || status == "ApiCancelled") return OrderState::Cancelled;
    if (status == "Filled") return OrderState::Filled;
    if (status == "Inactive") return OrderState::Rejected;
    return OrderState::Unknown;
}

bool IbOrderRouter::standard_option(const ibproto::Contract& c, const QString& occ_symbol) {
    const auto occ = market::symbology::parse_occ(occ_symbol);
    if (!occ) return false;
    const bool hundred = std::abs(c.multiplier.toDouble() - 100) < 1e-9;
    return hundred && occ->root.compare(c.symbol, Qt::CaseInsensitive) == 0;
}

market::TickLadder IbOrderRouter::ladder_from(const ibproto::MarketRule& rule) {
    market::TickLadder l;
    for (const auto& inc : rule.increments)
        if (inc.increment > 0) l.tiers.push_back({inc.low_edge, inc.increment});
    std::sort(l.tiers.begin(), l.tiers.end());
    return l;
}

ibproto::OrderParams IbOrderRouter::params_for(const market::OrderRequest& r) const {
    ibproto::OrderParams p;
    p.action = r.side == market::Side::Buy ? "BUY" : "SELL";
    p.quantity = r.quantity;
    p.order_type = r.type == market::OrderType::Market ? "MKT" : "LMT";
    if (r.type == market::OrderType::Limit) p.lmt_price = r.limit_price;
    p.tif = "DAY";
    p.account = r.account;
    p.order_ref = r.order_ref;
    p.transmit = true;
    p.outside_rth = false;
    return p;
}

// ================================================================ contracts and tick ladders
void IbOrderRouter::ladder_for(int rule, double min_tick, std::function<void(market::TickLadder)> fn) {
    auto fallback = [min_tick] {
        market::TickLadder l;
        if (min_tick > 0) l.tiers.push_back({0, min_tick});
        return l;
    };
    if (rule <= 0) {
        fn(fallback());
        return;
    }
    if (auto it = rules_.constFind(rule); it != rules_.cend()) {
        fn(*it);
        return;
    }
    auto& waiting = rule_waiting_[rule];
    waiting.push_back(std::move(fn));
    if (waiting.size() > 1) return;
    client_.post([rule](ibproto::Connection& c) { c.send(ibproto::encode_req_market_rule(rule)); });
    QPointer<IbOrderRouter> self(this);
    QTimer::singleShot(kRuleWaitMs, this, [self, rule, fallback] {
        if (!self) return;
        auto list = self->rule_waiting_.take(rule);
        for (auto& f : list) f(fallback());  // IB didn't answer: the contract's minimum tick
    });
}

void IbOrderRouter::on_market_rule(const ibproto::MarketRule& r) {
    const auto ladder = ladder_from(r);
    QMetaObject::invokeMethod(this, [this, id = r.rule_id, ladder] {
        if (!ladder.tiers.isEmpty()) rules_.insert(id, ladder);
        auto list = rule_waiting_.take(id);
        for (auto& f : list) f(ladder);
    }, Qt::QueuedConnection);
}

void IbOrderRouter::resolve(const Instrument& in, std::function<void(market::BrokerContract)> done) {
    QPointer<IbOrderRouter> self(this);
    contracts_.resolve(in, [self, in, done](std::optional<ResolvedContract> rc) {
        market::BrokerContract bc;
        if (!self) return;
        if (!rc) {
            bc.message = tr("Interactive Brokers doesn't know this contract, or the answer was ambiguous.");
            done(bc);
            return;
        }
        ibproto::Contract c = rc->contract;
        c.exchange = "SMART";
        bc.ref = QString::number(c.con_id);
        bc.tradable = true;
        bc.multiplier = c.multiplier.toDouble() > 0 ? c.multiplier.toDouble() : 1;
        if (in.is_option()) {
            bc.standard = standard_option(c, in.code);
            if (!bc.standard) bc.message = tr("An adjusted or non-standard option (deliverable not 100 shares of %1).").arg(c.symbol);
        }
        self->contracts_by_ref_.insert(bc.ref, c);
        self->ladder_for(rc->market_rule_for("SMART"), rc->min_tick, [bc, done](market::TickLadder l) mutable {
            bc.ladder = l;
            done(bc);
        });
    });
}

void IbOrderRouter::with_contract(const market::OrderRequest& r, std::function<void(std::optional<ibproto::Contract>)> fn) {
    if (auto it = contracts_by_ref_.constFind(r.contract.ref); it != contracts_by_ref_.cend()) {
        fn(*it);
        return;
    }
    // An order from the journal (after a restart): resolve its contract again, and only use it if it is the same one.
    QPointer<IbOrderRouter> self(this);
    const QString ref = r.contract.ref;
    resolve(r.instrument, [self, ref, fn](market::BrokerContract bc) {
        if (!self || bc.ref != ref || !bc.tradable) {
            fn(std::nullopt);
            return;
        }
        fn(self->contracts_by_ref_.value(ref));
    });
}

// ================================================================ preview and dispatch
void IbOrderRouter::preview(const market::OrderRequest& req, std::function<void(market::OrderPreview)> done) {
    if (const QString why = trading_blocked(); !why.isEmpty()) {
        market::OrderPreview p;
        p.message = why;
        done(p);
        return;
    }
    QPointer<IbOrderRouter> self(this);
    with_contract(req, [self, req, done](std::optional<ibproto::Contract> c) {
        if (!self) return;
        if (!c) {
            market::OrderPreview p;
            p.message = tr("The contract couldn't be identified for a preview.");
            done(p);
            return;
        }
        const auto params = self->params_for(req);
        auto fail = [self, done] {
            QMetaObject::invokeMethod(self, [done] {
                market::OrderPreview p;
                p.message = tr("Not connected to TWS.");
                done(p);
            }, Qt::QueuedConnection);
        };
        self->client_.post([self, c = *c, params, done](ibproto::Connection& conn) {
            // A preview uses up an order id too.
            const int id = conn.next_request_id();
            const auto msg = ibproto::encode_place_order(id, c, params, true);
            if (id <= 0 || !msg) return;
            {
                std::lock_guard l(self->m_);
                self->previews_[id] = done;
            }
            self->client_.send_order(*msg, [](bool) {});
            QMetaObject::invokeMethod(self, [self, id] {
                QTimer::singleShot(self->preview_timeout_ms_, self, [self, id] {
                    std::function<void(market::OrderPreview)> cb;
                    {
                        std::lock_guard l(self->m_);
                        auto it = self->previews_.find(id);
                        if (it == self->previews_.end()) return;
                        cb = it->second;
                        self->previews_.erase(it);
                    }
                    market::OrderPreview p;
                    p.message = tr("TWS didn't answer the preview.");
                    cb(p);
                });
            }, Qt::QueuedConnection);
        }, fail);
    });
}

void IbOrderRouter::dispatch(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) {
    if (op.connection_generation != connection_generation()) {
        done({false, {}, tr("The connection changed since the order was confirmed.")});
        return;
    }
    if (const QString why = trading_blocked(); !why.isEmpty()) {
        done({false, {}, why});
        return;
    }
    QPointer<IbOrderRouter> self(this);
    with_contract(op.request, [self, op, done](std::optional<ibproto::Contract> c) {
        if (!self) return;
        if (!c && op.kind != market::OrderOp::Cancel) {
            done({false, {}, tr("The contract couldn't be identified.")});
            return;
        }
        const auto params = self->params_for(op.request);
        const quint64 gen = op.connection_generation;
        auto answer = [self, done](market::DispatchResult r) {
            QMetaObject::invokeMethod(self ? self.data() : static_cast<QObject*>(qApp), [done, r] { done(r); }, Qt::QueuedConnection);
        };
        self->client_.post([self, op, c, params, gen, answer](ibproto::Connection& conn) {
            if (!self) return;
            if (gen != self->connection_generation()) {
                answer({false, {}, tr("The connection changed since the order was confirmed.")});
                return;
            }
            int id = 0;
            if (op.kind == market::OrderOp::Place) id = conn.next_request_id();
            else id = op.broker_order_id.toInt();
            if (id <= 0) {
                answer({false, {}, tr("No valid order id.")});
                return;
            }
            std::optional<ibproto::FieldWriter> msg;
            if (op.kind == market::OrderOp::Cancel) msg = ibproto::encode_cancel_order(id);
            else msg = ibproto::encode_place_order(id, *c, params, false);
            if (!msg) {
                answer({false, {}, tr("The order can't be encoded (single-leg orders only).")});
                return;
            }
            {
                std::lock_guard l(self->m_);
                self->refs_.insert(id, op.request.order_ref);  // errors about this id are about this order
            }
            self->client_.send_order(*msg, [answer, id](bool written) {
                answer({written, QString::number(id), written ? QString() : tr("The connection closed before the order was written.")});
            });
        }, [answer] { answer({false, {}, tr("Not connected to TWS.")}); });
    });
}

// ================================================================ incoming (feed thread)
void IbOrderRouter::on_order_status(const ibproto::OrderStatus& s) {
    if (s.order_id > 0 && own(s.client_id)) {
        const int floor = s.order_id + 1;
        client_.post([floor](ibproto::Connection& c) { c.raise_next_id(floor); });
    }
    market::OrderUpdate u;
    u.handle = {kId, own(s.client_id) ? ref_of(s.order_id) : QString(), id_text(s.order_id, s.client_id)};
    u.state = map_status(s.status, s.filled);
    u.filled = s.filled;
    u.avg_fill = s.avg_fill_price;
    u.broker_status = s.status;
    if (s.perm_id > 0) u.perm_ref = QString::number(s.perm_id);
    u.app_owned = own(s.client_id);
    u.source = "order_status";
    if (!s.why_held.isEmpty()) u.message = tr("Held: %1").arg(s.why_held);
    u.time = now_ms();
    QMetaObject::invokeMethod(this, [this, u] { publish(u); }, Qt::QueuedConnection);
}

void IbOrderRouter::on_open_order(const ibproto::OpenOrder& oo, bool completed) {
    const auto& o = oo.order;
    if (!completed && o.what_if) {
        std::function<void(market::OrderPreview)> cb;
        {
            std::lock_guard l(m_);
            auto it = previews_.find(o.order_id);
            if (it == previews_.end()) return;
            cb = it->second;
            previews_.erase(it);
        }
        market::OrderPreview p;
        p.ok = true;
        p.init_margin_change = oo.state.init_margin_change;
        p.maint_margin_change = oo.state.maint_margin_change;
        p.equity_with_loan = oo.state.equity_with_loan_after;
        p.commission_min = oo.state.min_commission ? oo.state.min_commission : oo.state.commission;
        p.commission_max = oo.state.max_commission ? oo.state.max_commission : oo.state.commission;
        p.currency = oo.state.commission_currency;
        p.warning = oo.state.warning_text;
        QMetaObject::invokeMethod(this, [cb, p] { cb(p); }, Qt::QueuedConnection);
        return;
    }
    if (o.order_id > 0 && own(o.client_id)) {
        const int floor = o.order_id + 1;
        client_.post([floor](ibproto::Connection& c) { c.raise_next_id(floor); });
        if (!o.order_ref.isEmpty()) {
            std::lock_guard l(m_);
            refs_.insert(o.order_id, o.order_ref);
        }
    }
    market::OrderUpdate u;
    const bool mine = own(o.client_id) && !o.order_ref.isEmpty();
    u.handle = {kId, mine ? o.order_ref : QString(), o.order_id > 0 ? id_text(o.order_id, o.client_id) : QString()};
    const QString status = completed && !oo.state.completed_status.isEmpty() ? oo.state.completed_status : oo.state.status;
    u.state = map_status(status, o.filled_quantity);
    if (completed && u.state == OrderState::Unknown) u.state = o.filled_quantity > 0 ? OrderState::Filled : OrderState::Cancelled;
    u.filled = o.filled_quantity;
    u.broker_status = status;
    u.account = o.account;
    if (o.perm_id > 0) u.perm_ref = QString::number(o.perm_id);
    u.app_owned = mine;
    market::OrderDetails d;
    d.symbol = IbAccount::symbol_of(o.contract).symbol;
    d.side = o.action == "SELL" ? market::Side::Sell : market::Side::Buy;
    d.quantity = o.quantity;
    d.type = o.order_type == "MKT" ? market::OrderType::Market : market::OrderType::Limit;
    d.limit_price = o.lmt_price.value_or(kNaN);
    u.details = d;
    if (o.has_conditions) u.message = tr("Has conditions the app doesn't read: change it in TWS.");
    u.source = completed ? "completed_order" : "open_order";
    u.time = now_ms();
    QMetaObject::invokeMethod(this, [this, u] { publish(u); }, Qt::QueuedConnection);
}

void IbOrderRouter::on_error(const ibproto::ErrorMsg& e) {
    if (e.id < 0) {
        if (e.code == 1100) {
            link_down_ = true;
            qWarning().noquote() << "IB orders: TWS lost its connection to IB; no order is sent until it is restored";
            client_.republish();
        } else if (e.code == 1101 || e.code == 1102) {
            link_down_ = false;
            ++link_epoch_;  // a new generation: confirmations from before don't carry over, and the orders are reconciled
            client_.republish();
        }
        return;
    }
    bool preview = false;
    std::function<void(market::OrderPreview)> cb;
    QString ref;
    {
        std::lock_guard l(m_);
        if (auto it = previews_.find(e.id); it != previews_.end()) {
            if (leaves_order_alive(e.code)) return;  // a notice about the preview
            preview = true;
            cb = it->second;
            previews_.erase(it);
        } else if (refs_.contains(e.id)) {
            ref = refs_.value(e.id);
        } else {
            return;  // not an order of ours (a market data or contract request)
        }
    }
    const bool read_only = e.code == 321 && e.text.contains("read-only", Qt::CaseInsensitive);
    if (read_only || (e.code == 321 && e.text.contains("read only", Qt::CaseInsensitive))) {
        read_only_ = true;
        qWarning().noquote() << "IB orders: TWS is set to Read-Only API";
    }
    if (preview) {
        market::OrderPreview p;
        p.message = QString("%1 (%2)").arg(e.text).arg(e.code);
        QMetaObject::invokeMethod(this, [cb, p] { cb(p); }, Qt::QueuedConnection);
        return;
    }
    market::OrderUpdate u;
    u.handle = {kId, ref, QString::number(e.id)};
    u.message = QString("%1 (%2)").arg(e.text).arg(e.code);
    u.source = "error";
    u.time = now_ms();
    if (e.code == 202) {
        u.state = OrderState::Cancelled;
    } else if (leaves_order_alive(e.code)) {
        u.warning_only = true;
    } else {
        u.state = OrderState::Rejected;
    }
    QMetaObject::invokeMethod(this, [this, u] { publish(u); }, Qt::QueuedConnection);
}

void IbOrderRouter::publish(market::OrderUpdate u) { hub_.publish(market::OrdersTopic{kId}, std::move(u)); }

// ================================================================ reconcile
void IbOrderRouter::reconcile(std::function<void(market::ReconcileResult)> done) {
    if (!client_.connected()) {
        done({false, {}, tr("Not connected to TWS.")});
        return;
    }
    if (rec_) {  // one at a time; this caller gets the same answer
        rec_->waiting.push_back(std::move(done));
        return;
    }
    rec_ = std::make_unique<Rec>();
    rec_->waiting.push_back(std::move(done));
    rec_->timer = std::make_shared<QTimer>();
    rec_->timer->setSingleShot(true);
    QPointer<IbOrderRouter> self(this);
    connect(rec_->timer.get(), &QTimer::timeout, this, [self] {
        if (self) self->finish_reconcile(false, tr("TWS didn't finish answering within 15 s."));
    });
    rec_->timer->start(reconcile_timeout_ms_);
    client_.post([self](ibproto::Connection& c) {
        if (!self) return;
        c.send(ibproto::encode_req_all_open_orders());
        c.send(ibproto::encode_req_completed_orders(false));
        const int req = c.next_request_id();
        c.send(ibproto::encode_req_executions(req, {}));
        QMetaObject::invokeMethod(self, [self, req] {
            if (self && self->rec_) self->rec_->exec_req = req;
        }, Qt::QueuedConnection);
    }, [self] {
        QMetaObject::invokeMethod(self, [self] {
            if (self) self->finish_reconcile(false, tr("Not connected to TWS."));
        }, Qt::QueuedConnection);
    });
}

void IbOrderRouter::finish_reconcile(bool ok, const QString& message) {
    if (!rec_) return;
    auto rec = std::move(rec_);
    if (rec->timer) rec->timer->stop();
    market::ReconcileResult r;
    r.ok = ok;
    r.message = message;
    if (rec->open) r.sources << tr("open orders");
    if (rec->completed) r.sources << tr("completed orders (as far back as TWS keeps)");
    if (rec->execs) r.sources << tr("executions (today's, or as many days as TWS keeps)");
    for (auto& w : rec->waiting) w(r);
}

}  // namespace swa::ib
