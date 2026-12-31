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
    c.brackets = true;
    if (opts_.no_stop_bracket_entry) c.bracket_entry_types = {market::OrderType::Limit, market::OrderType::Market};
    c.bracket_leg_modify = !opts_.replace_mode;  // a replacing broker may not replace a bracket's legs (D8)
    c.cancel_cancels_bracket = opts_.replace_mode;  // the Alpaca-like demo says so (the demo itself cancels only the one order)
    c.exit_cancel_cancels_other = opts_.exit_cancel_cancels_other;  // tests: the IB-like demo says so, and does it
    c.conditional_exits = opts_.conditional_exits;  // tests only (B10)
    if (opts_.conditional_exits) c.option_bracket_modes.insert(market::OptionBracketMode::Underlying);
    if (opts_.premium_option_brackets) c.option_bracket_modes.insert(market::OptionBracketMode::Premium);
    c.exit_pairs = opts_.exit_pairs;  // 0024: the same ways for a position already held
    if (opts_.exit_pairs) c.option_exit_modes = c.option_bracket_modes;
    c.min_oco_stop_distance = opts_.min_oco_stop_distance;
    c.option_one_side = opts_.option_one_side;
    c.premium_option_brackets_paper_only = opts_.premium_paper_only;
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
                                               QObject::tr("The order waited too long and was not sent."), opts_.conditional_exits);
        !why.isEmpty()) {
        done({false, {}, why});
        return;
    }
    ++dispatched_;
    const bool ack = !faults_.drop_acks;
    switch (op.kind) {
    case market::OrderOp::Place: {
        const Order o = place_order(op);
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
            it->second.request.trigger = op.request.trigger;  // a modify re-sends the condition, as IB's does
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
            n.parent_id = it->second.parent_id;
            n.oca = it->second.oca;
            // A replaced bracket entry: its exits wait for the replacement now.
            for (auto& [cid, c] : orders_)
                if (c.parent_id == it->first) c.parent_id = n.id;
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
        if (live) parent_ended(it->second);
        // IB-like (tests): an exit's cancel takes the other exit of its OCA group, reported before the one cancelled.
        if (live && opts_.exit_cancel_cancels_other && !it->second.oca.isEmpty())
            for (auto& [sid, y] : orders_)
                if (sid != it->first && y.oca == it->second.oca && (y.state == OrderState::Working || y.state == OrderState::PartiallyFilled)) {
                    y.state = OrderState::Cancelled;
                    const Order snapshot = y;
                    later([this, snapshot] { publish_order(snapshot); });
                }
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
    if (faults_.reconcile_incomplete) {
        done({false, {"open orders"}, "the broker didn't finish answering (test)"});
        return;
    }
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
        // The other exit of its group may have filled earlier in this round, and ended this one.
        if (!(o.state == OrderState::Working || o.state == OrderState::PartiallyFilled)) continue;
        const auto q = quote(o.request.instrument);
        if (!q) continue;
        const auto [bid, ask] = *q;
        const double remaining = o.request.quantity - o.filled;
        if (remaining <= kEps) continue;
        if (held(o)) continue;  // a bracket exit waits for its entry
        const double can = std::min(remaining, exit_capacity(o));
        if (can <= kEps) continue;
        // An order that waits for another contract's price (tests, B10): until it is met, it isn't at the market at all.
        if (o.request.trigger && !o.condition_met) {
            const auto& t = *o.request.trigger;
            Instrument watched;
            watched.id = t.instrument;
            watched.code = t.symbol;
            const auto w = quote(watched);
            if (!w || !(std::isfinite(w->first) && std::isfinite(w->second))) continue;
            const double px = (w->first + w->second) / 2;
            if (!(t.at_or_above ? px >= t.price - kEps : px <= t.price + kEps)) continue;
            o.condition_met = true;
        }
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
        if (type == market::OrderType::Market || type == market::OrderType::Stop) execute(o, can, exec);
        else if (buy ? exec <= o.request.limit_price + kEps : exec >= o.request.limit_price - kEps) execute(o, can, exec);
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

DemoBroker::Order DemoBroker::place_order(const market::OrderOp& op) {
    Order o;
    o.id = QString::number(next_id_++);
    o.order_ref = op.request.order_ref;
    o.account = op.account;
    o.client_id = opts_.client_id;
    o.request = op.request;
    orders_[o.id] = o;
    last_id_ = o.id;
    return o;
}

void DemoBroker::dispatch_bracket(const market::OrderOp& entry, const market::OrderOp& take_profit, const market::OrderOp& stop_loss,
                                  std::function<void(QVector<market::DispatchResult>)> done) {
    const QVector<market::OrderOp> ops{entry, take_profit, stop_loss};
    group_dispatch(ops, [this, ops, done] { dispatch_bracket_now(ops, done); }, done);
}

void DemoBroker::dispatch_exits(const market::OrderOp& take_profit, const market::OrderOp& stop_loss,
                                std::function<void(QVector<market::DispatchResult>)> done) {
    const QVector<market::OrderOp> ops{take_profit, stop_loss};
    group_dispatch(ops, [this, ops, done] { dispatch_exits_now(ops, done); }, done);
}

namespace {
QVector<market::DispatchResult> none_sent(qsizetype n, const QString& why) {
    return QVector<market::DispatchResult>(n, market::DispatchResult{false, {}, why});
}
}  // namespace

void DemoBroker::group_dispatch(const QVector<market::OrderOp>& ops, std::function<void()> now,
                                const std::function<void(QVector<market::DispatchResult>)>& done) {
    if (faults_.refuse_dispatch) return done(none_sent(ops.size(), "refused by the demo broker (test)"));
    if (faults_.hold_dispatch) return;
    if (faults_.delay_dispatch_ms > 0) QTimer::singleShot(faults_.delay_dispatch_ms, this, std::move(now));
    else now();
}

QString DemoBroker::group_problem(const QVector<market::OrderOp>& ops) const {
    // All of a group or none: the first order that can't be written refuses them all, with its reason.
    for (const auto& op : ops)
        if (const QString why = market::op_problem(op, generation_, {}, now_ms(), op.deadline,
                                                   QObject::tr("The order waited too long and was not sent."), opts_.conditional_exits);
            !why.isEmpty())
            return why;
    return {};
}

void DemoBroker::dispatch_exits_now(QVector<market::OrderOp> ops, std::function<void(QVector<market::DispatchResult>)> done) {
    if (!running_) return done(none_sent(2, "not connected"));
    QString shape = market::exits_shape_problem(ops[0].request, ops[1].request);
    if (shape.isEmpty() && ops[0].request.bracket_id.isEmpty()) shape = QStringLiteral("nothing links the two");
    if (shape.isEmpty()) {
        const auto caps = capabilities();
        const auto basis = ops[0].request.exit_basis;
        const bool held = !ops[0].request.instrument.is_option() ? caps.exit_pairs
                          : basis == market::ExitBasis::Underlying ? caps.option_exit_modes.contains(market::OptionBracketMode::Underlying)
                                                                   : caps.option_exit_modes.contains(market::OptionBracketMode::Premium);
        if (!held) shape = QStringLiteral("the demo broker doesn't hold this kind of exits");
    }
    if (!shape.isEmpty()) return done(none_sent(2, "not exits the demo broker takes: " + shape));
    if (const QString why = group_problem(ops); !why.isEmpty()) return done(none_sent(2, why));
    if (faults_.bracket_refuse_leg == 2) return done(none_sent(2, "refused by the demo broker (test)"));  // no stop, so no target
    // The stop loss first, so that whatever happens between the two leaves the stop.
    QVector<market::DispatchResult> rs(2);
    QStringList ids;
    for (const int k : {1, 0}) {
        ++dispatched_;
        if (faults_.bracket_refuse_leg == 1 && k == 0) {
            --dispatched_;
            rs[k] = {false, {}, "refused by the demo broker (test)"};
            continue;
        }
        const Order x = place_order(ops[k]);
        orders_[x.id].oca = ops[k].request.bracket_id;
        if (faults_.reject_exit == k + 1) orders_[x.id].state = OrderState::Rejected;
        rs[k] = {true, x.id, {}};
        ids << x.id;
    }
    if (faults_.bracket_short_results) rs.resize(1);
    done(rs);
    if (!faults_.drop_acks)
        later([this, ids] {
            for (const auto& id : ids)
                if (auto it = orders_.find(id); it != orders_.end()) publish_order(it->second);
        });
}

void DemoBroker::dispatch_bracket_now(QVector<market::OrderOp> ops, std::function<void(QVector<market::DispatchResult>)> done) {
    if (!running_) return done(none_sent(3, "not connected"));
    // Decision 0020: only the shapes the app places, and an option's exits only in a mode this broker offers.
    QString shape = market::bracket_shape_problem(ops[0].request, ops[1].request, ops[2].request);
    if (shape.isEmpty() && ops[0].request.instrument.is_option()) {
        const auto modes = capabilities().option_bracket_modes;
        const auto basis = ops[0].request.exit_basis;
        if ((basis == market::ExitBasis::Underlying && !modes.contains(market::OptionBracketMode::Underlying)) ||
            (basis == market::ExitBasis::Premium && !modes.contains(market::OptionBracketMode::Premium)))
            shape = QStringLiteral("the demo broker doesn't hold this kind of option exit");
    }
    if (!shape.isEmpty()) return done(none_sent(3, "not a bracket the demo broker takes: " + shape));
    if (const QString why = group_problem(ops); !why.isEmpty()) return done(none_sent(3, why));
    dispatched_ += 3;
    Order e = place_order(ops[0]);
    QVector<market::DispatchResult> rs{{true, e.id, {}}};
    QStringList ids{e.id};
    if (faults_.bracket_refuse_leg == 0) {
        orders_.erase(e.id);
        rs[0] = {false, {}, "refused by the demo broker (test)"};
        ids.clear();
    }
    for (int k = 1; k < 3; ++k) {
        if (faults_.bracket_refuse_leg == k) {
            rs.push_back({false, {}, "refused by the demo broker (test)"});
            continue;
        }
        if (faults_.bracket_lose_leg == k) {
            rs.push_back({true, QStringLiteral("lost-%1").arg(++dispatched_), {}});
            continue;
        }
        Order x = place_order(ops[k]);
        auto& stored = orders_[x.id];
        stored.parent_id = e.id;
        stored.oca = ops[k].request.bracket_id;
        rs.push_back({true, x.id, {}});
        ids << x.id;
    }
    if (faults_.bracket_short_results) rs.resize(2);
    done(rs);
    if (!faults_.drop_acks)
        later([this, ids] {
            for (const auto& id : ids)
                if (auto it = orders_.find(id); it != orders_.end()) publish_order(it->second);
        });
    if (ops[0].request.type == market::OrderType::Market) tick();
}

bool DemoBroker::held(const Order& o) const {
    if (o.parent_id.isEmpty()) return false;
    const auto p = orders_.find(o.parent_id);
    return p == orders_.end() || p->second.filled < kEps;
}

double DemoBroker::exit_capacity(const Order& o) const {
    if (o.request.exits_only) {
        // The exits of a position held (0024) sell or buy back what is held, and no more: they never open the other side.
        const auto h = holdings_.find(o.request.instrument.code);
        const double held = h == holdings_.end() ? 0 : o.request.side == Side::Sell ? h->second.qty : -h->second.qty;
        return std::clamp(held, 0.0, std::max(0.0, o.request.quantity - o.filled));
    }
    if (o.parent_id.isEmpty()) return o.request.quantity - o.filled;
    const auto p = orders_.find(o.parent_id);
    if (p == orders_.end()) return 0;
    double exits_filled = 0;
    for (const auto& [id, x] : orders_)
        if (x.parent_id == o.parent_id) exits_filled += x.filled;
    return std::max(0.0, p->second.filled - exits_filled);
}

void DemoBroker::parent_ended(const Order& parent) {
    // A bracket entry ended. Unfilled: its held exits are cancelled with it (as IB and Alpaca are expected to), unless a test
    // asks for the broker that leaves them. Partly filled: the exits shrink to what it filled (D4).
    for (auto& [id, x] : orders_) {
        if (x.parent_id != parent.id) continue;
        if (!(x.state == OrderState::Working || x.state == OrderState::PartiallyFilled)) continue;
        if (parent.filled < kEps) {
            if (faults_.keep_orphan_exits) continue;
            x.state = OrderState::Cancelled;
        } else {
            x.request.quantity = std::max(x.filled, parent.filled);
            if (x.filled + kEps >= x.request.quantity) x.state = OrderState::Filled;
        }
        const Order snapshot = x;
        later([this, snapshot] { publish_order(snapshot); });
    }
    // An exit the shrink filled cancels its sibling (OCO), as a fill would.
    for (auto& [id, x] : orders_) {
        if (x.parent_id != parent.id || x.state != OrderState::Filled) continue;
        for (auto& [sid, y] : orders_)
            if (sid != id && y.oca == x.oca && !y.oca.isEmpty() && (y.state == OrderState::Working || y.state == OrderState::PartiallyFilled)) {
                y.state = OrderState::Cancelled;
                const Order snapshot = y;
                later([this, snapshot] { publish_order(snapshot); });
            }
    }
}

void DemoBroker::cancel_outside(const QString& broker_order_id) {
    auto it = orders_.find(broker_order_id);
    if (it == orders_.end()) return;
    if (!(it->second.state == OrderState::Working || it->second.state == OrderState::PartiallyFilled)) return;
    it->second.state = OrderState::Cancelled;
    publish_order(it->second);
    parent_ended(it->second);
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
    // Exits with no entry (0024): what one fills in part comes off the other, as IB's OCA type 2 does.
    if (o.request.exits_only && o.state == OrderState::PartiallyFilled)
        for (auto& [id, x] : orders_)
            if (x.id != o.id && x.oca == o.oca && (x.state == OrderState::Working || x.state == OrderState::PartiallyFilled)) {
                x.request.quantity = std::max(x.filled, x.request.quantity - qty);
                const Order snapshot = x;
                later([this, snapshot] { publish_order(snapshot); });
            }
    // One exit filled cancels the other (OCO), reported after the fill.
    if (o.state == OrderState::Filled && !o.oca.isEmpty())
        for (auto& [id, x] : orders_)
            if (x.id != o.id && x.oca == o.oca && (x.state == OrderState::Working || x.state == OrderState::PartiallyFilled)) {
                x.state = OrderState::Cancelled;
                const Order snapshot = x;
                later([this, snapshot] { publish_order(snapshot); });
            }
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
    u.broker_status = held(o) && o.state == OrderState::Working ? QStringLiteral("Held") : market::order_state_name(o.state);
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
    d.trigger = o.request.trigger;  // read back as sent, as IB's openOrder does (B9)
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
