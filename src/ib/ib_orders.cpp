// SPDX-License-Identifier: Apache-2.0
#include "ib/ib_orders.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QTimer>
#include <QPointer>

#include <algorithm>
#include <array>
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

constexpr int kRuleWaitMs = 5000;

// Notices about an order that leave it as it was: attribute warnings and the 2100 range's status messages.
bool is_notice(int code, ibproto::ErrorClass cls) {
    return cls == ibproto::ErrorClass::Informational || cls == ibproto::ErrorClass::OrderWarning || (code >= 2100 && code < 2200);
}

// IB refusing a cancel or modify: the order is as it was (161 not cancellable, 10147 / 10148 / 10149 about the order id).
bool refuses_change(int code) { return code == 161 || code == 10147 || code == 10148 || code == 10149; }
// IB's answers that say a modify was not made: can't modify a filled order (104), the modify doesn't match the order (105),
// no such order (135), and the price and size rules (110, 111).
bool refuses_modify(int code) { return code == 104 || code == 105 || code == 135 || code == 110 || code == 111; }

// A bracket child's OCA type: reduce the other exit by each fill, with overfill protection (B3). Checked on paper.
constexpr int kBracketOcaType = 2;

// Price conditions (decision 0018, B9; the B9 paper spike): IB holds an order until another contract's price meets its
// condition, and takes them on a bracket's attached children. The router passes this to op_problem.
constexpr bool kConditionalExits = true;
// IB's trigger methods for a price condition, from its order-conditions documentation: 2 the last price, 8 the midpoint.
// The app sends only these two; a condition read back with another (0, IB's default, or a bid/ask method) isn't the app's.
constexpr int kTriggerLast = 2;
constexpr int kTriggerMidpoint = 8;
const QString kConditionExchange = QStringLiteral("SMART");

// The IB condition for an order's trigger; nothing if it can't be written (no valid conId or price).
std::optional<ibproto::PriceCondition> condition_of(const market::PriceTrigger& t) {
    bool ok = false;
    const qint64 con_id = t.contract_ref.toLongLong(&ok);
    // The ref as IB writes it back ("+5" or "05" would read back as another contract, and the order as changed outside).
    if (!ok || con_id <= 0 || QString::number(con_id) != t.contract_ref || !market::valid_price(t.price)) return std::nullopt;
    ibproto::PriceCondition c;
    c.is_more = t.at_or_above;
    c.price = t.price;
    c.con_id = con_id;
    c.exchange = kConditionExchange;
    c.trigger_method = t.method == market::TriggerMethod::Midpoint ? kTriggerMidpoint : kTriggerLast;
    return c;
}

// An order's conditions as the app reads them: exactly one price condition, watched on SMART with a method the app sends,
// that sends the order (rather than cancels it). Anything else reads as nothing: conditions the app doesn't read.
std::optional<market::PriceTrigger> trigger_of(const ibproto::OrderInfo& o) {
    if (!o.has_conditions || o.conditions_unread || o.conditions_cancel_order || o.price_conditions.size() != 1) return std::nullopt;
    const ibproto::PriceCondition& c = o.price_conditions.front();
    if ((c.trigger_method != kTriggerLast && c.trigger_method != kTriggerMidpoint) || c.exchange != kConditionExchange || c.con_id <= 0 ||
        !market::valid_price(c.price))
        return std::nullopt;
    market::PriceTrigger t;
    t.contract_ref = QString::number(c.con_id);
    t.at_or_above = c.is_more;
    t.price = c.price;
    t.method = c.trigger_method == kTriggerMidpoint ? market::TriggerMethod::Midpoint : market::TriggerMethod::Last;
    t.regular_hours_only = !o.conditions_ignore_rth;
    return t;
}

// Why an op's trigger can't be written to IB, or "". op_problem has refused an incomplete one already; this is IB's own
// form (a conId).
QString unsendable_trigger(const market::OrderOp& op) {
    if (op.kind == market::OrderOp::Cancel || !op.request.trigger || condition_of(*op.request.trigger)) return {};
    return QObject::tr("The contract this order's trigger watches has no IB contract id: it can't be sent.");
}

// The answer is definite and in time: OrderService tells the owner "not sent" (or Unknown) at its acknowledgement
// timeout, so an op that is still waiting (for a contract lookup, the feed thread, or the rate limit's queue) at its
// deadline is refused, and nothing writes it afterwards. The gate decides, exactly once, between "refused" and
// "being written": waiting -> queued (handed to the rate limit) -> writing, or -> refused from either of the first two.
struct Gate {
    std::atomic<int> state{0};  // 0 waiting, 1 queued, 2 refused, 3 writing
    std::atomic<bool> answered{false};
    bool claim_queue() { int w = 0; return state.compare_exchange_strong(w, 1); }
    bool claim_write() { int q = 1; return state.compare_exchange_strong(q, 3); }
    bool claim_refuse() {
        int s = state.load();
        while (s == 0 || s == 1)
            if (state.compare_exchange_weak(s, 2)) return true;
        return false;
    }
    bool first_answer() { return !answered.exchange(true); }
};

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
        if (!decode_exec_details(r, e) || e.order_id <= 0) return;
        // Every order id IB reports raises our next id, whichever client placed the order (the rule is for all of them).
        const int floor = e.order_id + 1;
        client_.post([floor](Connection& c) { c.raise_next_id(floor); });
        if (e.client_id != client_id_) return;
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
    client_.on_ready([this](Connection& conn) {
        read_only_ = false;  // a new connection: TWS's settings may have changed
        cancel_inert(conn.accounts());
    });
    client_.on_lost([this] {
        link_down_ = false;
        std::map<int, std::function<void(market::OrderPreview)>> previews;
        {
            std::lock_guard l(m_);
            previews.swap(previews_);
            preview_partial_.clear();
            // A bracket whose stop TWS never reported on this connection may have reached TWS only in part (the socket
            // took the entry, not the stop): TWS would hold the entry (and target) untransmitted. They are cancelled on
            // the next connection, rather than left where a later transmitting write could send them without a stop.
            for (const auto& g : std::as_const(unconfirmed_)) {
                if (acked_.contains(g.ids[2])) continue;
                for (int k = 0; k < 2; ++k) inert_.insert(g.ids[k], {g.refs[k], g.account});
            }
            unconfirmed_.clear();
            refs_.clear();  // open orders refill it when the next connection reports them
            acked_.clear();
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
    c.order_types = {market::OrderType::Limit, market::OrderType::Market, market::OrderType::Stop, market::OrderType::StopLimit};
    c.tifs = {market::Tif::Day};
    c.preview = true;
    c.fractional_shares = false;
    c.outside_rth = false;
    c.options = true;
    c.multi_leg = false;
    c.reports_commission = true;
    c.modify_keeps_id = true;
    c.brackets = true;            // B3: a parent and two attached children, only the last write transmitting
    c.bracket_leg_modify = true;  // a child is modified by re-sending it with its id, parentId and OCA group
    c.conditional_exits = kConditionalExits;  // B9: price conditions, re-sent with every modify
    // The exits are one OCA group (the entry isn't in it): TWS cancels the other exit when one is cancelled (IB paper,
    // 2026-12-22). One cancel never takes the entry.
    c.exit_cancel_cancels_other = true;
    // B10's exits on the underlying's price; decision 0020's on the option's own, once QB1 confirms them.
    c.option_bracket_modes = {market::OptionBracketMode::Underlying};
    if (premium_brackets_) c.option_bracket_modes.insert(market::OptionBracketMode::Premium);
    c.premium_option_brackets_paper_only = premium_paper_only_;
    c.option_one_side = true;
    return c;
}

quint64 IbOrderRouter::connection_generation() const {
    // A reconnect, or TWS regaining its own link to IB (1101 / 1102), starts a new generation (IbClient counts both).
    return client_.connection_generation();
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
    // Order ids are per client: another client's id 12 is not ours (the same rule the account's executions use).
    return order_id_text(order_id, client_id, client_id_);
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
    // Inactive: TWS isn't working the order (rejected, or held until something changes). Not final: it can become
    // active again, and later evidence must be able to say so.
    if (status == "Inactive") return OrderState::Unknown;
    return OrderState::Unknown;
}

market::OrderState IbOrderRouter::map_completed(const QString& status, double filled, QString* reason) {
    const auto s = map_status(status, filled);
    if (s != OrderState::Unknown) return s;
    if (filled > 0) return OrderState::Filled;
    if (!status.startsWith("Rejected", Qt::CaseInsensitive)) return OrderState::Cancelled;
    if (reason) *reason = status.mid(status.indexOf(':') + 1).simplified();
    return OrderState::Rejected;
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

std::optional<ibproto::OrderParams> IbOrderRouter::params_for(const market::OrderRequest& r) const {
    ibproto::OrderParams p;
    p.action = r.side == market::Side::Buy ? "BUY" : "SELL";
    p.quantity = r.quantity;
    // IB's order type names are the journal's codes: LMT, MKT, STP, STP LMT. The stop price goes in auxPrice.
    p.order_type = market::order_type_code(r.type);
    if (market::has_limit(r.type)) p.lmt_price = r.limit_price;
    if (market::has_stop(r.type)) p.aux_price = r.stop_price;
    p.tif = "DAY";
    p.account = r.account;
    p.order_ref = r.order_ref;
    p.transmit = true;
    p.outside_rth = false;
    // B9: the trigger as IB's price condition. A modify re-sends the whole order, so every write carries it: a modify
    // without it would remove it, and the exit would go to the market as soon as its entry fills.
    if (r.trigger) {
        const auto c = condition_of(*r.trigger);
        if (!c) return std::nullopt;  // never sent without it (every caller checks unsendable_trigger first)
        p.conditions = {*c};
        p.conditions_ignore_rth = !r.trigger->regular_hours_only;
    }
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
        if (in.is_option()) self->under_by_ref_.insert(bc.ref, rc->under_con_id);
        self->ladder_for(rc->market_rule_for("SMART"), rc->min_tick, [bc, done](market::TickLadder l) mutable {
            bc.ladder = l;
            done(bc);
        });
    });
}

QString IbOrderRouter::wrong_underlying(const market::OrderRequest& r) const {
    if (!r.trigger || !r.instrument.is_option()) return {};
    const qint64 under = under_by_ref_.value(r.contract.ref);
    if (under <= 0)
        return tr("Interactive Brokers didn't say which stock this option is on, so its exits' condition can't be checked: not sent.");
    if (r.trigger->contract_ref != QString::number(under))
        return tr("This option's exits watch %1, which isn't the stock Interactive Brokers says the option is on: not sent.")
            .arg(r.trigger->symbol.isEmpty() ? tr("another contract") : r.trigger->symbol);
    return {};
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
    if (req.trigger && !condition_of(*req.trigger)) {  // previewed without it, it would be another order
        market::OrderPreview p;
        p.message = tr("The contract this order's trigger watches has no IB contract id: it can't be previewed.");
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
        const auto made = self->params_for(req);
        if (!made) {
            market::OrderPreview p;
            p.message = tr("The contract this order's trigger watches has no IB contract id: it can't be previewed.");
            done(p);
            return;
        }
        const ibproto::OrderParams params = *made;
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
            std::optional<ibproto::FieldWriter> msg;
            if (id > 0) msg = ibproto::encode_place_order(id, c, params, true);
            if (id <= 0 || !msg) {
                QMetaObject::invokeMethod(self, [done, id] {
                    market::OrderPreview p;
                    p.message = id <= 0 ? tr("No valid order id for the preview.") : tr("The preview can't be encoded (single-leg orders only).");
                    done(p);
                }, Qt::QueuedConnection);
                return;
            }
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
                        self->preview_partial_.erase(id);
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
    // The deadline in wall-clock time; an op without one gets the router's own limit from now.
    const Millis start = now_ms();
    const Millis deadline = op.deadline > 0 ? op.deadline : start + dispatch_max_age_ms_;
    const QString too_late = op.deadline > 0 ? tr("The order waited too long for the broker and was not sent. Confirm it again.")
                                             : tr("The order waited too long for the broker (over %1 s) and was not sent. Confirm it again.")
                                                   .arg(dispatch_max_age_ms_ / 1000);
    if (const QString why = market::op_problem(op, connection_generation(), trading_blocked(), start, deadline, too_late, kConditionalExits); !why.isEmpty()) {
        done({false, {}, why});
        return;
    }
    if (const QString why = unsendable_trigger(op); !why.isEmpty()) {
        done({false, {}, why});
        return;
    }
    // The gate (above) makes the answer definite and in time.
    auto gate = std::make_shared<Gate>();
    QPointer<IbOrderRouter> self(this);
    auto answer = [self, gate, done](market::DispatchResult r) {
        if (!gate->first_answer()) return;
        QMetaObject::invokeMethod(self ? self.data() : static_cast<QObject*>(qApp), [done, r] { done(r); }, Qt::QueuedConnection);
    };
    // The deadline is enforced by a timer too, not only by the checks: a contract lookup has no timeout of its own, and
    // the rate limit's queue can hold an order.
    QTimer::singleShot(std::max<Millis>(0, deadline - start), this, [gate, done, too_late] {
        if (gate->claim_refuse() && gate->first_answer()) done({false, {}, too_late});
    });
    auto refuse = [gate, answer](const QString& why) {
        if (gate->claim_refuse()) answer({false, {}, why});
    };
    auto write = [self, op, gate, answer, deadline, too_late](const std::optional<ibproto::Contract>& c, const ibproto::OrderParams& params) {
        if (!self) return;
        self->client_.post([self, op, c, params, gate, answer, deadline, too_late](ibproto::Connection& conn) {
            if (!self) return;
            // Each refusal below answers through the same gate as the timer, so there is exactly one answer.
            auto refused = [&](const QString& why) {
                if (gate->claim_refuse()) answer({false, {}, why});
            };
            // What can have changed since the op was handed over, checked again here and again at the write: the
            // connection generation, a block (read-only API, TWS's link to IB down: 1100 doesn't change the generation),
            // the deadline.
            // The same checks as at the front, again at the write (and when a queued op is taken): the shared helper, which
            // runs the order service's still_valid too. It reads only copies and atomics, so it is safe on this thread.
            auto problem = [self, op, deadline, too_late]() -> QString {
                return market::op_problem(op, self->connection_generation(), self->trading_blocked(), now_ms(), deadline, too_late, kConditionalExits);
            };
            if (const QString why = problem(); !why.isEmpty()) {
                refused(why);
                return;
            }
            int id = 0;
            if (op.kind == market::OrderOp::Place) id = conn.next_request_id();
            else id = op.broker_order_id.toInt();
            if (id <= 0) {
                refused(tr("No valid order id."));
                return;
            }
            ibproto::OrderParams p = params;
            std::optional<Leg> leg;
            bool held_back = false;
            if (op.kind == market::OrderOp::Amend) {
                std::lock_guard l(self->m_);
                if (auto it = self->legs_.constFind(id); it != self->legs_.cend()) leg = *it;
                held_back = self->inert_.contains(id) || self->cleaning_.contains(id);
                for (const auto& g : std::as_const(self->unconfirmed_))
                    if (g.ids[0] == id || g.ids[1] == id) held_back = true;
            }
            if (op.kind == market::OrderOp::Amend) {
                // B9: a modify re-sends the order's conditions. Ones changed in TWS since the order service last looked (it
                // refuses an amend of an order whose conditions changed outside) would be undone: refused.
                std::lock_guard l(self->m_);
                if (auto it = self->conditions_.constFind(id); it != self->conditions_.cend() &&
                    (it->unread || !market::same_trigger_shape(it->trigger, op.request.trigger))) {
                    refused(tr("This order's conditions were changed in TWS: the app doesn't change it. Change it in TWS, or cancel it."));
                    return;
                }
            }
            if (held_back) {
                // A modify transmits: of an order TWS may hold untransmitted, it would send the entry without its stop.
                refused(tr("This order is part of a bracket TWS hasn't confirmed whole; it can't be changed (the app cancels it if it didn't arrive whole)."));
                return;
            }
            if (op.kind == market::OrderOp::Amend && (leg || market::is_exit(op.request.bracket_role))) {
                // A bracket child is modified with what TWS knows it by: its parent and its OCA group. Without them TWS
                // would take it as a new, unattached order. (A child is known by what TWS reported, whatever the request says.)
                if (!leg || leg->parent_id <= 0) {
                    refused(tr("TWS hasn't reported this exit's bracket yet. Try again after the orders are checked."));
                    return;
                }
                p.parent_id = leg->parent_id;
                p.oca_group = leg->oca_group;
                p.oca_type = kBracketOcaType;
            }
            std::optional<ibproto::FieldWriter> msg;
            if (op.kind == market::OrderOp::Cancel) msg = ibproto::encode_cancel_order(id);
            else if (c) msg = ibproto::encode_place_order(id, *c, p, false);
            if (!msg) {
                refused(tr("The order can't be encoded (single-leg orders only)."));
                return;
            }
            if (!gate->claim_queue()) return;  // the deadline timer refused it already
            {
                std::lock_guard l(self->m_);
                self->refs_.insert(id, op.request.order_ref);  // errors about this id are about this order
            }
            // The rate limit may hold it: the same checks run again when it is taken from the queue, the last look before
            // the write. The gate then lets the deadline timer no longer refuse it.
            self->client_.send_order(*msg, [answer, id](bool written) {
                // (A refusal answered already makes this a no-op.)
                answer({written, written ? QString::number(id) : QString(),
                        written ? QString() : tr("The connection closed before the order was written.")});
            }, [self, gate, problem, answer]() {
                if (!self) return false;
                if (const QString why = problem(); !why.isEmpty()) {
                    if (gate->claim_refuse()) answer({false, {}, why});
                    return false;
                }
                return gate->claim_write();  // false: the timer refused it while it waited
            });
        }, [gate, answer] {
            if (gate->claim_refuse()) answer({false, {}, tr("Not connected to TWS.")});
        });
    };
    if (op.kind == market::OrderOp::Cancel) {
        // A cancel needs the order id only, not the contract: no lookup to wait for (an order from the journal, after a
        // restart, has no contract cached).
        write(std::nullopt, {});
        return;
    }
    with_contract(op.request, [self, op, refuse, write, too_late, deadline](std::optional<ibproto::Contract> c) {
        if (!self) return;
        if (!c) {
            refuse(tr("The contract couldn't be identified."));
            return;
        }
        if (now_ms() > deadline) {
            refuse(too_late);
            return;
        }
        if (const QString why = self->wrong_underlying(op.request); !why.isEmpty()) {
            refuse(why);
            return;
        }
        const auto params = self->params_for(op.request);
        if (!params) {
            refuse(unsendable_trigger(op));
            return;
        }
        write(c, *params);
    });
}

void IbOrderRouter::cancel_inert(const QStringList& accounts) {
    // Orders TWS may hold untransmitted (a bracket that reached it only in part): cancelled on the next connection, before
    // anything else is sent for them. Only on a connection to the same accounts: an id names an order of this client on
    // that TWS, and another TWS on the same port would be a different one.
    QHash<int, Inert> inert;
    {
        std::lock_guard l(m_);
        for (auto it = inert_.cbegin(); it != inert_.cend(); ++it) {
            if (!accounts.contains(it.value().account)) {
                qWarning().noquote() << "IB orders: not cancelling untransmitted order" << it.key()
                                     << "on this connection: its account isn't on it";
                continue;
            }
            inert.insert(it.key(), it.value());
            refs_.insert(it.key(), it.value().ref);  // its cancel's answer is about this order
            cleaning_.insert(it.key());
        }
        inert_.clear();
    }
    for (auto it = inert.cbegin(); it != inert.cend(); ++it) {
        qInfo().noquote() << "IB orders: cancelling untransmitted bracket order" << it.key();
        client_.send_order(ibproto::encode_cancel_order(it.key()), [](bool) {});
    }
}

void IbOrderRouter::dispatch_bracket(const market::OrderOp& entry, const market::OrderOp& take_profit, const market::OrderOp& stop_loss,
                                     std::function<void(QVector<market::DispatchResult>)> done) {
    const std::array<market::OrderOp, 3> ops{entry, take_profit, stop_loss};
    const Millis start = now_ms();
    // The group's deadline is its earliest leg's: every leg was confirmed together.
    Millis deadline = 0;
    for (const auto& op : ops) {
        const Millis d = op.deadline > 0 ? op.deadline : start + dispatch_max_age_ms_;
        deadline = deadline == 0 ? d : std::min(deadline, d);
    }
    const QString too_late = tr("The bracket waited too long for the broker and was not sent. Confirm it again.");
    auto all = [](const QString& why) {
        const market::DispatchResult r{false, {}, why};
        return QVector<market::DispatchResult>{r, r, r};
    };
    // Every leg's checks, on whichever thread asks: one that fails refuses all three with its reason.
    QPointer<IbOrderRouter> self(this);
    auto problem = [self, ops, deadline, too_late]() -> QString {
        if (!self) return tr("The broker connection was closed.");
        for (const auto& op : ops)
            if (QString why = market::op_problem(op, self->connection_generation(), self->trading_blocked(), now_ms(), deadline, too_late, kConditionalExits);
                !why.isEmpty())
                return why;
        return {};
    };
    if (const QString why = problem(); !why.isEmpty()) {
        done(all(why));
        return;
    }
    // A stock's or an ETF's bracket has no conditions. An option bracket's exits either each wait for the underlying's price
    // (B10) or are on the option's own price (decision 0020), as all three legs say; its entry never waits. An option exit
    // that lost its condition would sell as soon as the entry fills: the shape rule refuses one whose basis says otherwise.
    const bool option = entry.request.instrument.is_option();
    QString why_not = market::bracket_shape_problem(entry.request, take_profit.request, stop_loss.request);
    bool shape = why_not.isEmpty() && !entry.request.bracket_id.isEmpty();
    for (const auto& op : ops)
        shape = shape && op.kind == market::OrderOp::Place && op.request.contract.ref == entry.request.contract.ref &&
                op.request.bracket_id == entry.request.bracket_id && op.request.account == entry.request.account &&
                std::abs(op.request.quantity - entry.request.quantity) < 1e-9;
    if (shape && option && entry.request.exit_basis == market::ExitBasis::Premium && !premium_brackets_)
        why_not = tr("this router doesn't send an option's exits on its own price yet");
    if (!shape || !why_not.isEmpty()) {
        done(all(tr("Not a bracket this router can send: an entry and its two exits for one contract and quantity, an option's "
                    "exits each waiting for the underlying's price or all on the option's own price%1.")
                     .arg(why_not.isEmpty() ? QString() : " (" + why_not + ")")));
        return;
    }
    for (const auto& op : ops)
        if (const QString why = unsendable_trigger(op); !why.isEmpty()) {
            done(all(why));
            return;
        }
    auto gate = std::make_shared<Gate>();
    auto answer = [self, gate, done](QVector<market::DispatchResult> rs) {
        if (!gate->first_answer()) return;
        QMetaObject::invokeMethod(self ? self.data() : static_cast<QObject*>(qApp), [done, rs] { done(rs); }, Qt::QueuedConnection);
    };
    auto refuse = [gate, answer, all](const QString& why) {
        if (gate->claim_refuse()) answer(all(why));
    };
    QTimer::singleShot(std::max<Millis>(0, deadline - start), this, [gate, done, too_late, all] {
        if (gate->claim_refuse() && gate->first_answer()) done(all(too_late));
    });
    with_contract(entry.request, [self, ops, refuse, answer, gate, problem, deadline, too_late, option](std::optional<ibproto::Contract> c) {
        if (!self) return;
        if (!c) {
            refuse(tr("The contract couldn't be identified."));
            return;
        }
        // The contract TWS knows is the kind the request names: a stock's (an ETF's too) or an option's (B10).
        if (c->sec_type != (option ? QStringLiteral("OPT") : QStringLiteral("STK"))) {
            refuse(tr("Brackets on IB are for stocks, ETFs and options, and this contract isn't the kind the order names."));
            return;
        }
        // Each exit's condition watches the stock IB says the option is on (B10): another conId would sell on another
        // stock's price. The three are refused together.
        for (const auto& op : ops)
            if (const QString why = self->wrong_underlying(op.request); !why.isEmpty()) {
                refuse(why);
                return;
            }
        if (now_ms() > deadline) {
            refuse(too_late);
            return;
        }
        std::array<ibproto::OrderParams, 3> params;
        for (int k = 0; k < 3; ++k) {
            const auto made = self->params_for(ops[k].request);
            if (!made) {
                refuse(unsendable_trigger(ops[k]));
                return;
            }
            params[k] = *made;
        }
        const QString oca = ops[0].request.bracket_id;
        for (int k = 0; k < 3; ++k) {
            params[k].transmit = k == 2;  // only the last write transmits: TWS sends nothing to IB before the whole group is in
            if (k > 0) {
                params[k].oca_group = oca;
                params[k].oca_type = kBracketOcaType;
            }
        }
        self->client_.post([self, ops, c = *c, params, gate, answer, refuse, problem, oca](ibproto::Connection& conn) mutable {
            if (!self) return;
            if (const QString why = problem(); !why.isEmpty()) {
                refuse(why);
                return;
            }
            std::array<int, 3> ids{};
            for (auto& id : ids) id = conn.next_request_id();
            if (ids[0] <= 0 || ids[1] <= 0 || ids[2] <= 0) {
                refuse(tr("No valid order id."));
                return;
            }
            params[1].parent_id = params[2].parent_id = ids[0];
            std::vector<ibproto::FieldWriter> msgs;
            for (int k = 0; k < 3; ++k) {
                auto m = ibproto::encode_place_order(ids[k], c, params[k], false);
                if (!m) {
                    refuse(tr("The order can't be encoded (single-leg orders only)."));
                    return;
                }
                msgs.push_back(*m);
            }
            if (!gate->claim_queue()) return;  // the deadline timer refused it already
            {
                std::lock_guard l(self->m_);
                for (int k = 0; k < 3; ++k) self->refs_.insert(ids[k], ops[k].request.order_ref);
            }
            self->client_.send_order_block(msgs, [self, ids, ops, answer, oca](int n) {
                QVector<market::DispatchResult> rs;
                if (self && n > 0) {
                    std::lock_guard l(self->m_);
                    for (int k = 1; k < n; ++k) self->legs_.insert(ids[k], {ids[0], oca});
                    if (n == 3) {
                        // Until TWS reports the stop, the bracket may have reached it only in part (on_lost).
                        Group g;
                        g.ids = ids;
                        for (int k = 0; k < 3; ++k) g.refs[k] = ops[k].request.order_ref;
                        g.account = ops[0].request.account;
                        self->unconfirmed_.insert(ids[2], g);
                    } else {
                        // The connection closed part way: TWS holds what it got untransmitted (it can't fill). Cancelled
                        // on the next connection; the order service cancels them too.
                        for (int k = 0; k < n; ++k) self->inert_.insert(ids[k], {ops[k].request.order_ref, ops[k].request.account});
                    }
                }
                for (int k = 0; k < 3; ++k) {
                    if (k < n)
                        rs.push_back({true, QString::number(ids[k]),
                                      n < 3 ? tr("Written to TWS untransmitted: the connection closed before the bracket's last order. "
                                                 "The app cancels it when TWS reconnects.")
                                            : QString()});
                    else
                        rs.push_back({false, {}, n == 0 ? tr("The connection closed before the bracket was written.")
                                                        : tr("The connection closed before this order was written.")});
                }
                answer(rs);
            }, [self, gate, problem, answer, refuse]() {
                if (!self) return false;
                // The last look, at the write of the block: every leg's still_valid, the generation, the deadline.
                if (const QString why = problem(); !why.isEmpty()) {
                    refuse(why);
                    return false;
                }
                return gate->claim_write();
            });
        }, [refuse] { refuse(tr("Not connected to TWS.")); });
    });
}

// ================================================================ incoming (feed thread)
void IbOrderRouter::on_order_status(const ibproto::OrderStatus& s) {
    // Every order id IB reports raises our next id, whichever client placed the order.
    if (s.order_id > 0) {
        const int floor = s.order_id + 1;
        client_.post([floor](ibproto::Connection& c) { c.raise_next_id(floor); });
    }
    if (s.order_id > 0 && own(s.client_id)) {
        std::lock_guard l(m_);
        acked_.insert(s.order_id);  // IB knows this order: an error about it later is not a rejection
        unconfirmed_.remove(s.order_id);  // a bracket's stop reported: TWS has the whole bracket
        cleaning_.remove(s.order_id);     // TWS answered the cleanup (an error about the id later is about the order again)
        if (s.status == "Filled" || s.status == "Cancelled" || s.status == "ApiCancelled") {
            legs_.remove(s.order_id);
            conditions_.remove(s.order_id);
        }
    }
    market::OrderUpdate u;
    u.handle = {kId, own(s.client_id) ? ref_of(s.order_id) : QString(), id_text(s.order_id, s.client_id)};
    if (s.order_id > 0) u.client_id = QString::number(s.client_id);
    u.state = map_status(s.status, s.filled);
    u.filled = s.filled;
    u.remaining = s.remaining;
    u.avg_fill = s.avg_fill_price;
    u.broker_status = s.status;
    if (s.perm_id > 0) u.perm_ref = QString::number(s.perm_id);
    u.app_owned = own(s.client_id);
    u.source = "order_status";
    if (!s.why_held.isEmpty()) u.message = tr("Held: %1").arg(s.why_held);
    else if (s.status == "Inactive") u.message = tr("Inactive: TWS isn't working this order. Check it in TWS.");
    u.time = now_ms();
    QMetaObject::invokeMethod(this, [this, u] { publish(u); }, Qt::QueuedConnection);
}

void IbOrderRouter::on_open_order(const ibproto::OpenOrder& oo, bool completed) {
    const auto& o = oo.order;
    if (!completed && o.what_if) {
        market::OrderPreview p;
        p.ok = true;
        p.init_margin_change = oo.state.init_margin_change;
        p.maint_margin_change = oo.state.maint_margin_change;
        p.equity_with_loan = oo.state.equity_with_loan_after;
        p.commission_min = oo.state.min_commission ? oo.state.min_commission : oo.state.commission;
        p.commission_max = oo.state.max_commission ? oo.state.max_commission : oo.state.commission;
        p.currency = oo.state.commission_currency;
        p.warning = oo.state.warning_text;
        // IB can answer a whatIf in two frames: the first with the status and any warning, the second, 0 to 80 ms later,
        // with the margins and the commission currency. The first alone is not the answer: wait for the second, briefly.
        const bool answered = p.init_margin_change || p.maint_margin_change || p.equity_with_loan || !p.currency.isEmpty();
        std::function<void(market::OrderPreview)> cb;
        bool first_frame = false;
        {
            std::lock_guard l(m_);
            auto it = previews_.find(o.order_id);
            if (it == previews_.end()) return;
            if (answered) {
                cb = it->second;
                previews_.erase(it);
                preview_partial_.erase(o.order_id);
            } else {
                first_frame = !preview_partial_.contains(o.order_id);
                preview_partial_[o.order_id] = p;
            }
        }
        if (!answered) {
            if (first_frame) {
                QPointer<IbOrderRouter> self(this);
                QMetaObject::invokeMethod(this, [self, id = o.order_id] {
                    if (!self) return;
                    QTimer::singleShot(self->preview_margin_wait_ms_, self.data(), [self, id] {
                        if (self) self->finish_partial_preview(id);
                    });
                }, Qt::QueuedConnection);
            }
            return;
        }
        QMetaObject::invokeMethod(this, [cb, p] { cb(p); }, Qt::QueuedConnection);
        return;
    }
    // Every order id IB reports raises our next id, whichever client placed the order (reqAllOpenOrders returns others').
    if (o.order_id > 0) {
        const int floor = o.order_id + 1;
        client_.post([floor](ibproto::Connection& c) { c.raise_next_id(floor); });
    }
    if (o.order_id > 0 && own(o.client_id)) {
        std::lock_guard l(m_);
        acked_.insert(o.order_id);
        unconfirmed_.remove(o.order_id);
        if (!o.order_ref.isEmpty()) refs_.insert(o.order_id, o.order_ref);
        if (o.parent_id > 0) legs_.insert(o.order_id, {o.parent_id, o.oca_group});  // as TWS has it, for a modify
    }
    market::OrderUpdate u;
    const bool mine = own(o.client_id) && !o.order_ref.isEmpty();
    u.handle = {kId, mine ? o.order_ref : QString(), o.order_id > 0 ? id_text(o.order_id, o.client_id) : QString()};
    if (o.order_id > 0) u.client_id = QString::number(o.client_id);
    const QString status = completed && !oo.state.completed_status.isEmpty() ? oo.state.completed_status : oo.state.status;
    u.state = completed ? map_completed(status, o.filled_quantity, &u.message) : map_status(status, o.filled_quantity);
    u.filled = o.filled_quantity;
    u.broker_status = status;
    u.account = o.account;
    if (o.perm_id > 0) u.perm_ref = QString::number(o.perm_id);
    u.app_owned = mine;
    market::OrderDetails d;
    d.symbol = IbAccount::symbol_of(o.contract).symbol;
    d.side = o.action == "SELL" ? market::Side::Sell : market::Side::Buy;
    d.quantity = o.quantity;
    // Other IB types (trailing, pegged, ...) read as a limit order, as before B1: shown, never changed by the app.
    d.type = market::order_type_from_code(o.order_type).value_or(market::OrderType::Limit);
    // A limit only where the type has one: TWS can put anything (0) in lmtPrice for a STP or a MKT order.
    d.limit_price = d.type == market::OrderType::Stop || d.type == market::OrderType::Market ? kNaN : o.lmt_price.value_or(kNaN);
    if (market::has_stop(d.type)) d.stop_price = o.aux_price.value_or(kNaN);
    if (o.parent_id > 0) d.parent_broker_id = id_text(o.parent_id, o.client_id);
    d.oca_group = o.oca_group;
    if (o.has_conditions) {
        d.trigger = trigger_of(o);  // B9: the app's own kind of condition, read back
        d.conditions_unread = !d.trigger;
    }
    if (o.order_id > 0 && own(o.client_id)) {
        std::lock_guard l(m_);
        if (completed) conditions_.remove(o.order_id);
        else conditions_.insert(o.order_id, {d.trigger, d.conditions_unread});
    }
    u.details = d;
    if (d.conditions_unread && u.message.isEmpty()) u.message = tr("Has conditions the app doesn't read: change it in TWS.");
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
            // IbClient counted the new generation: confirmations from before don't carry over.
            client_.republish();
        }
        return;
    }
    const auto cls = ibproto::classify_error(e.code, e.text);
    bool preview = false, acked = false;
    std::function<void(market::OrderPreview)> cb;
    QString ref;
    {
        std::lock_guard l(m_);
        if (auto it = previews_.find(e.id); it != previews_.end()) {
            if (is_notice(e.code, cls) || refuses_change(e.code)) return;  // a notice about the preview
            preview = true;
            cb = it->second;
            previews_.erase(it);
            preview_partial_.erase(e.id);
        } else if (cleaning_.contains(e.id)) {
            // The router's own cancel of an untransmitted order (B3): TWS may no longer have it (logged out, or cancelled
            // already). Only its cancel says something about the order.
            cleaning_.remove(e.id);
            ref = refs_.value(e.id);
            if (ibproto::classify_error(e.code, e.text) != ibproto::ErrorClass::OrderCancelled || ref.isEmpty()) return;
            acked = true;
        } else if (refs_.contains(e.id)) {
            ref = refs_.value(e.id);
            acked = acked_.contains(e.id);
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
    u.client_id = QString::number(client_id_);  // an error names an order id of this client's
    u.message = QString("%1 (%2)").arg(e.text).arg(e.code);
    u.source = "error";
    u.time = now_ms();
    // An error never ends an order IB has acknowledged: 201 is also how IB refuses a modify (or a later check), so after
    // the acknowledgement it only refuses the change, and the order's own status (or the completed orders) says whether
    // the order ended. Only an error before IB reported on the order means it didn't get in. 202 says cancelled.
    if (cls == ibproto::ErrorClass::OrderCancelled) {
        u.state = OrderState::Cancelled;
    } else if (is_notice(e.code, cls)) {
        u.warning_only = true;
    } else if (refuses_change(e.code) || acked) {
        u.warning_only = true;
        u.change_refused = true;
        if (refuses_change(e.code)) u.refused = market::OrderUpdate::Refused::Cancel;
        // What says the change failed: IB's cancel refusals and its modify refusals. Anything else, a 201 included (it can
        // come from a later check, not the modify), only says something is wrong with the order, and an amend may still land.
        u.refusal_certain = refuses_change(e.code) || refuses_modify(e.code);
    } else if (cls == ibproto::ErrorClass::OrderRejected) {
        u.state = OrderState::Rejected;  // 201 before IB acknowledged the order: it didn't get in
    } else {
        // Any other error before the acknowledgement doesn't say the order is not at IB (held, queued, working): Unknown,
        // and the order service asks. Not final, so the owner can't resubmit it by mistake.
        u.state = OrderState::Unknown;
        u.message += " " + tr("(The order may still be working: checking.)");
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
    if (rec_) {
        // One at a time. This caller gets the next one, not this one's answer: this one's requests went out before it asked.
        rec_next_.push_back(std::move(done));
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
    // Those that asked while it ran: a new reconcile (the first starts it, the rest join it before it sends anything).
    auto next = std::move(rec_next_);
    rec_next_.clear();
    if (next.empty()) return;
    reconcile(std::move(next.front()));
    for (size_t i = 1; i < next.size(); ++i) {
        if (rec_) rec_->waiting.push_back(std::move(next[i]));  // asked before this one went out: it covers them
        else reconcile(std::move(next[i]));                      // it couldn't start (not connected): each is answered
    }
}

void IbOrderRouter::finish_partial_preview(int order_id) {
    std::function<void(market::OrderPreview)> cb;
    market::OrderPreview p;
    {
        std::lock_guard l(m_);
        auto it = previews_.find(order_id);
        auto part = preview_partial_.find(order_id);
        if (it == previews_.end() || part == preview_partial_.end()) return;  // answered already (the margins came, or an error)
        cb = it->second;
        p = part->second;
        previews_.erase(it);
        preview_partial_.erase(part);
    }
    cb(p);  // no margins: the ticket shows none, as for an outside-hours answer
}

}  // namespace swa::ib
