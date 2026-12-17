// SPDX-License-Identifier: Apache-2.0
#include "demo/demo_broker.hpp"

#include <QDateTime>
#include <QPointer>

#include <cmath>

#include "demo/demo.hpp"
#include "market/symbology.hpp"

namespace swa::demo {

using market::OrderState;
using market::Side;

namespace {
}  // namespace

DemoBroker::DemoBroker(hub::DataHub& hub, Options opts, QObject* parent)
    : QObject(parent), hub_(hub), opts_(std::move(opts)), cash_(opts_.cash) {
    fill_timer_.setInterval(std::max(50, opts_.fill_interval_ms));
    connect(&fill_timer_, &QTimer::timeout, this, &DemoBroker::tick);
}

DemoBroker::~DemoBroker() = default;

void DemoBroker::start() {
    running_ = true;
    publish_status();
    publish_positions();
    if (opts_.fill_interval_ms > 0) fill_timer_.start();
}

void DemoBroker::stop() {
    if (!running_) return;
    running_ = false;
    fill_timer_.stop();
    publish_status();
}

void DemoBroker::set_paper_flag(market::PaperFlag p) {
    paper_ = p;
    if (running_) publish_status();
}

void DemoBroker::publish_status() {
    hub::BrokerStatus st;
    st.broker = opts_.id;
    st.state = running_ ? "connected" : "disconnected";
    st.accounts.push_back({opts_.account, paper_});
    st.feed = "demo";
    st.lines_capacity = 100;
    st.message = "synthetic data and paper fills";
    hub_.publish(hub::BrokerStatusTopic{opts_.id}, st);
}

market::BrokerCapabilities DemoBroker::capabilities() const {
    market::BrokerCapabilities c;
    c.order_types = {market::OrderType::Limit, market::OrderType::Market, market::OrderType::Stop, market::OrderType::StopLimit};
    c.tifs = {market::Tif::Day};
    c.preview = !opts_.replace_mode;
    c.fractional_shares = false;
    c.options = true;
    c.position_intent = opts_.position_intent;
    c.reports_commission = !opts_.replace_mode;
    c.modify_keeps_id = !opts_.replace_mode;
    return c;
}

market::BrokerContract DemoBroker::contract_for(const Instrument& in) const {
    market::BrokerContract c;
    c.ref = "demo:" + in.code;
    c.tradable = !in.code.isEmpty();
    if (in.is_option()) {
        const auto occ = market::symbology::parse_occ(in.code);
        c.standard = occ && occ->root != "DEMO21";  // the demo's adjusted option class (Phase 3)
        c.multiplier = in.multiplier > 1 ? in.multiplier : 100;
        c.ladder.tiers = {{0, 0.01}, {3, 0.05}};
        if (!occ) {
            c.tradable = false;
            c.message = "Not a valid option symbol";
        }
    } else {
        c.multiplier = 1;
        c.ladder.tiers = {{0, 0.0001}, {1, 0.01}};
    }
    return c;
}

void DemoBroker::resolve(const Instrument& in, std::function<void(market::BrokerContract)> done) { done(contract_for(in)); }

void DemoBroker::preview(const market::OrderRequest& req, std::function<void(market::OrderPreview)> done) {
    market::OrderPreview p;
    if (opts_.replace_mode) {
        p.message = "No preview";
        done(p);
        return;
    }
    const double mult = req.contract.multiplier > 0 ? req.contract.multiplier : 1;
    double price = req.limit_price;
    if (!std::isfinite(price)) price = req.stop_price;
    if (!std::isfinite(price))
        if (auto q = quote(req.instrument)) price = req.side == Side::Buy ? q->second : q->first;
    p.ok = true;
    p.currency = "USD";
    const double comm = req.instrument.is_option() ? 0.65 * req.quantity : std::max(1.0, 0.005 * req.quantity);
    p.commission_min = p.commission_max = comm;
    if (std::isfinite(price)) p.init_margin_change = p.maint_margin_change = req.quantity * price * mult;
    p.equity_with_loan = cash_;
    done(p);
}

QString DemoBroker::trading_blocked() const {
    if (!running_) return tr("The demo broker is not connected.");
    return blocked_;
}

void DemoBroker::later(std::function<void()> fn) {
    if (faults_.delay_ms > 0) QTimer::singleShot(faults_.delay_ms, this, std::move(fn));
    else fn();
}

void DemoBroker::dispatch(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) {
    if (faults_.refuse_dispatch) {
        done({false, {}, "refused by the demo broker (test)"});
        return;
    }
    if (faults_.hold_dispatch) return;  // no answer, nothing sent
    if (faults_.delay_dispatch_ms > 0) {
        QTimer::singleShot(faults_.delay_dispatch_ms, this, [this, op, done] { dispatch_now(op, done); });
        return;
    }
    dispatch_now(op, done);
}

void DemoBroker::dispatch_now(const market::OrderOp& op, std::function<void(market::DispatchResult)> done) {
    if (!running_) {
        done({false, {}, "not connected"});
        return;
    }
    if (const QString why = market::op_problem(op, generation_, {}, now_ms(), op.deadline,
                                               QObject::tr("The order waited too long and was not sent."));
        !why.isEmpty()) {
        done({false, {}, why});
        return;
    }
    ++dispatched_;
    const bool ack = !faults_.drop_acks;
    switch (op.kind) {
    case market::OrderOp::Place: {
        Order o;
        o.id = QString::number(next_id_++);
        o.order_ref = op.request.order_ref;
        o.account = op.account;
        o.client_id = opts_.client_id;
        o.request = op.request;
        orders_[o.id] = o;
        last_id_ = o.id;
        done({true, o.id, {}});
        if (ack) {
            const QString id = o.id;
            later([this, id] {
                if (auto it = orders_.find(id); it != orders_.end()) publish_order(it->second);
            });
        }
        if (op.request.type == market::OrderType::Market) tick();
        return;
    }
    case market::OrderOp::Amend: {
        auto it = orders_.find(op.broker_order_id);
        if (it == orders_.end()) {
            done({false, {}, "unknown order"});
            return;
        }
        if (!opts_.replace_mode) {
            it->second.request.quantity = op.request.quantity;
            it->second.request.limit_price = op.request.limit_price;
            it->second.request.stop_price = op.request.stop_price;
            done({true, it->first, {}});
            if (ack) {
                const QString id = it->first;
                later([this, id] {
                    if (auto o = orders_.find(id); o != orders_.end()) publish_order(o->second);
                });
            }
        } else {
            Order n;
            n.id = QString::number(next_id_++);
            n.order_ref = op.request.order_ref;
            n.account = op.account;
            n.client_id = opts_.client_id;
            n.request = op.request;
            it->second.state = OrderState::Replaced;
            it->second.replaced_by = n.id;
            const QString old_id = it->first;
            orders_[n.id] = n;
            last_id_ = n.id;
            done({true, n.id, {}});
            if (ack) {
                const QString nid = n.id;
                later([this, old_id, nid] {
                    publish_order(orders_[old_id]);
                    publish_order(orders_[nid]);
                });
            }
        }
        tick();
        return;
    }
    case market::OrderOp::Cancel: {
        auto it = orders_.find(op.broker_order_id);
        if (it == orders_.end()) {
            done({false, {}, "unknown order"});
            return;
        }
        done({true, it->first, {}});
        const bool live = it->second.state == OrderState::Working || it->second.state == OrderState::PartiallyFilled;
        if (live) it->second.state = OrderState::Cancelled;
        if (ack) {
            const QString id = it->first;
            later([this, id, live] {
                auto o = orders_.find(id);
                if (o == orders_.end()) return;
                if (live) {
                    publish_order(o->second);
                } else {
                    market::OrderUpdate u;  // too late: the order is already final
                    u.handle = {opts_.id, o->second.order_ref, o->first};
                    u.state = o->second.state;
                    u.account = o->second.account;
                    u.warning_only = true;
                    u.message = "The order is already " + market::order_state_name(o->second.state).toLower();
                    u.source = "error";
                    u.time = now_ms();
                    hub_.publish(market::OrdersTopic{opts_.id}, u);
                }
            });
        }
        return;
    }
    }
}

void DemoBroker::reconcile(std::function<void(market::ReconcileResult)> done) {
    if (!running_) {
        done({false, {}, "not connected"});
        return;
    }
    for (const auto& [id, o] : orders_) publish_order(o, market::order_state_terminal(o.state) ? "completed_order" : "open_order");
    for (const auto& [id, x] : execs_) publish_exec(x);
    publish_positions();
    done({true, {"open orders", "completed orders", "executions"}, {}});
}

std::optional<std::pair<double, double>> DemoBroker::quote(const Instrument& in) const {
    if (quote_fn_) return quote_fn_(in);
    if (market_) return market_->bid_ask(in, now_ms());
    return std::nullopt;
}

void DemoBroker::tick() {
    if (!running_) return;
    std::vector<QString> ids;
    for (const auto& [id, o] : orders_)
        if (o.state == OrderState::Working || o.state == OrderState::PartiallyFilled) ids.push_back(id);
    for (const auto& id : ids) {
        auto& o = orders_[id];
        const auto q = quote(o.request.instrument);
        if (!q) continue;
        const auto [bid, ask] = *q;
        const double remaining = o.request.quantity - o.filled;
        if (remaining <= kEps) continue;
        const bool buy = o.request.side == Side::Buy;
        const double exec = buy ? ask : bid;
        if (!(std::isfinite(exec) && exec > 0)) continue;
        // A stop triggers when the side it would trade on reaches its stop: a buy stop when the ask is at or above it, a sell
        // stop when the bid is at or below it. Then a stop trades as a market order and a stop-limit as a limit order.
        if (market::has_stop(o.request.type) && !o.triggered) {
            if (!(buy ? exec >= o.request.stop_price - kEps : exec <= o.request.stop_price + kEps)) continue;
            o.triggered = true;
        }
        const auto type = o.request.type;
        if (type == market::OrderType::Market || type == market::OrderType::Stop) execute(o, remaining, exec);
        else if (buy ? exec <= o.request.limit_price + kEps : exec >= o.request.limit_price - kEps) execute(o, remaining, exec);
    }
}

void DemoBroker::fill(const QString& broker_order_id, double qty, double price) {
    auto it = orders_.find(broker_order_id);
    if (it != orders_.end()) execute(it->second, qty, price);
}

void DemoBroker::change_outside(const QString& broker_order_id, market::OrderType type, double limit, double stop) {
    auto it = orders_.find(broker_order_id);
    if (it == orders_.end()) return;
    auto& r = it->second.request;
    r.type = type;
    r.limit_price = market::has_limit(type) ? limit : kNaN;
    r.stop_price = market::has_stop(type) ? stop : kNaN;
    it->second.triggered = false;
    publish_order(it->second);
}

void DemoBroker::execute(Order& o, double qty, double price) {
    o.filled += qty;
    o.value += qty * price;
    o.state = o.filled + kEps >= o.request.quantity ? OrderState::Filled : OrderState::PartiallyFilled;
    const bool option = o.request.instrument.is_option();
    const double mult = o.request.contract.multiplier > 0 ? o.request.contract.multiplier : 1;
    market::Execution x;
    x.account = o.account;
    x.order_ref = o.order_ref;
    x.exec_id = QString("demo.%1.01").arg(exec_seq_++, 6, 10, QChar('0'));
    x.symbol = o.request.instrument.code;
    x.side = o.request.side;
    x.qty = qty;
    x.price = price;
    x.time = now_ms();
    x.received = x.time;
    x.broker_order_id = o.id;
    x.perm_ref = "p" + o.id;
    x.client_id = o.client_id;
    x.cum_qty = o.filled;
    if (!opts_.replace_mode) x.commission = option ? 0.65 * qty : std::max(1.0, 0.005 * qty);
    execs_[x.exec_id] = x;
    // The holding, with the average cost per unit of price.
    auto& h = holdings_[x.symbol];
    h.symbol = x.symbol;
    h.option = option;
    h.multiplier = mult;
    const double signed_qty = x.side == Side::Buy ? qty : -qty;
    if (std::abs(h.qty) < kEps || (h.qty > 0) == (signed_qty > 0)) {
        h.avg_cost = (std::abs(h.qty) * h.avg_cost + qty * price) / (std::abs(h.qty) + qty);
    } else if (std::abs(signed_qty) > std::abs(h.qty) + kEps) {
        h.avg_cost = price;  // through zero: the rest opens at this price
    }
    h.qty += signed_qty;
    if (std::abs(h.qty) < kEps) holdings_.erase(x.symbol);
    cash_ -= signed_qty * price * mult + x.commission.value_or(0);
    const market::Execution copy = x;
    const Order snapshot = o;
    later([this, copy, snapshot] {
        publish_exec(copy);
        publish_order(snapshot);
        publish_positions();
    });
}

void DemoBroker::correct_execution(const QString& exec_id, double qty) {
    auto it = execs_.find(exec_id);
    if (it == execs_.end()) return;
    market::Execution x = it->second;
    const double delta = qty - x.qty;
    x.corrects = exec_id;
    x.exec_id = exec_id.left(exec_id.lastIndexOf('.') + 1) + "02";
    x.qty = qty;
    execs_.erase(it);
    execs_[x.exec_id] = x;
    if (auto o = orders_.find(x.broker_order_id); o != orders_.end()) {
        o->second.filled += delta;
        o->second.value += delta * x.price;
        x.cum_qty = o->second.filled;
    }
    if (auto h = holdings_.find(x.symbol); h != holdings_.end()) h->second.qty += x.side == Side::Buy ? delta : -delta;
    publish_exec(x);
    publish_positions();
}

void DemoBroker::reconnect() {
    ++generation_;
    publish_positions_incomplete();
    running_ = false;
    publish_status();
    running_ = true;
    publish_status();
    publish_positions();
}

void DemoBroker::set_position(const QString& symbol, double qty, double avg_cost, double multiplier, bool option) {
    if (std::abs(qty) < kEps) holdings_.erase(symbol);
    else holdings_[symbol] = Holding{qty, avg_cost, multiplier, option, symbol};
    publish_positions();
}

void DemoBroker::publish_positions_incomplete() { hub_.publish(market::PositionsTopic{opts_.id}, market::PositionList{{}, false, generation_, 0}); }

int DemoBroker::open_orders() const {
    int n = 0;
    for (const auto& [id, o] : orders_) n += o.state == OrderState::Working || o.state == OrderState::PartiallyFilled;
    return n;
}

void DemoBroker::publish_order(const Order& o, const QString& source) {
    market::OrderUpdate u;
    u.handle = {opts_.id, o.order_ref, o.id};
    u.state = o.state;
    u.filled = o.filled;
    u.avg_fill = o.filled > 0 ? o.value / o.filled : 0;
    if (!o.replaced_by.isEmpty()) {
        const auto n = orders_.find(o.replaced_by);
        u.replaced_by = market::OrderHandle{opts_.id, n != orders_.end() ? n->second.order_ref : QString(), o.replaced_by};
    }
    u.broker_status = market::order_state_name(o.state);
    u.account = o.account;
    u.perm_ref = "p" + o.id;
    u.client_id = o.client_id;
    u.remaining = std::max(0.0, o.request.quantity - o.filled);
    u.app_owned = true;
    market::OrderDetails d;
    d.symbol = o.request.instrument.code;
    d.side = o.request.side;
    d.quantity = o.request.quantity;
    d.type = o.request.type;
    d.limit_price = o.request.limit_price;
    d.stop_price = o.request.stop_price;
    u.details = d;
    u.source = source;
    u.time = now_ms();
    hub_.publish(market::OrdersTopic{opts_.id}, u);
    if (faults_.duplicate_events) hub_.publish(market::OrdersTopic{opts_.id}, u);
}

void DemoBroker::publish_exec(const market::Execution& x) {
    hub_.publish(market::ExecutionsTopic{opts_.id}, x);
    if (faults_.duplicate_events) hub_.publish(market::ExecutionsTopic{opts_.id}, x);
}

void DemoBroker::publish_positions() {
    market::PositionList list;
    list.complete = running_;
    list.generation = generation_;
    list.time = now_ms();
    double value = 0;
    for (const auto& [sym, h] : holdings_) {
        market::Position p;
        p.account = opts_.account;
        p.symbol = sym;
        p.kind = h.option ? InstrumentKind::Option : InstrumentKind::Stock;
        p.qty = h.qty;
        p.avg_cost = h.avg_cost;
        p.multiplier = h.multiplier;
        p.currency = "USD";
        p.time = list.time;
        list.positions.push_back(p);
        value += h.qty * h.avg_cost * h.multiplier;
    }
    hub_.publish(market::PositionsTopic{opts_.id}, list);
    market::AccountSummary s;
    s.broker = opts_.id;
    s.account = opts_.account;
    s.currency = "USD";
    s.cash = cash_;
    s.net_liquidation = cash_ + value;
    s.buying_power = std::max(0.0, cash_) * 2;
    s.maintenance_margin = 0;
    s.time = list.time;
    hub_.publish(market::AccountSummaryTopic{opts_.id, opts_.account}, s);
}

}  // namespace swa::demo
