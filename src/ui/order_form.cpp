// SPDX-License-Identifier: Apache-2.0
#include "ui/order_form.hpp"

#include <QDateTime>
#include <QDialog>
#include <QLocale>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <limits>

#include "base/base.hpp"
#include "market/registry.hpp"
#include "ui/order_ticket.hpp"

namespace swa::ui {

using market::OrderType;
using market::Side;
using orders::Issue;

namespace {
}  // namespace

// ================================================================ text and colours
QColor mix_colour(const QColor& a, const QColor& b, qreal t) {
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
                            a.blueF() + (b.blueF() - a.blueF()) * t);
}

OrderTones order_tones(const QPalette& p) {
    OrderTones t;
    t.dark = p.color(QPalette::Window).lightness() < 128;
    if (t.dark) {
        t.buy = "#1fa457";
        t.sell = "#d6453f";
        t.warn = "#e3a008";
        t.ok = "#3fb86f";
        t.orange = "#e8590c";
    } else {
        t.buy = "#1e8e3e";
        t.sell = "#c5221f";
        t.warn = "#b06000";
        t.ok = "#1e8e3e";
        t.orange = "#d9480f";
    }
    return t;
}

QString action_button_style(const QColor& c, const QPalette& pal) {
    const QColor win = pal.color(QPalette::Window);
    return QString("QPushButton { background: %1; color: white; border: none; border-radius: 6px; font-weight: bold; padding: 8px 20px; }"
                   "QPushButton:hover { background: %2; }"
                   "QPushButton:disabled { background: %3; color: %4; }")
        // The disabled label is muted from the palette (WindowText towards Window), so it reads in both themes.
        .arg(c.name(), c.lighter(112).name(), mix_colour(c, win, 0.75).name(),
             mix_colour(win, pal.color(QPalette::WindowText), 0.6).name());
}

// ================================================================ the followed price
double followed_price(const market::MarketQuote& q, Follow which, Side side, const market::TickLadder& ladder, MidRounding rounding) {
    double p = kNaN;
    if (which == Follow::Bid) p = q.bid;
    else if (which == Follow::Ask) p = q.ask;
    else if (which == Follow::Mid && std::isfinite(q.bid) && std::isfinite(q.ask)) p = (q.bid + q.ask) / 2;
    if (!std::isfinite(p) || p <= 0) return kNaN;
    // The mid usually sits between ticks: put it on the ladder.
    if (which == Follow::Mid && !ladder.tiers.isEmpty() && !ladder.on_ladder(p)) {
        const double inc = ladder.increment_at(p);
        if (inc > 0) {
            const double down = std::floor(p / inc + 1e-9) * inc, up = std::ceil(p / inc - 1e-9) * inc;
            if (rounding == MidRounding::Passive) p = side == Side::Buy ? down : up;
            else p = (up - p) < (p - down) - 1e-9 ? up : down;  // a tie rounds down
        }
    }
    return p;
}

QString follow_problem(const std::optional<market::MarketQuote>& q, Follow which, Millis now, Millis fresh_ms) {
    if (which == Follow::None) return {};
    if (!q) return "No quote yet";
    const bool need_bid = which != Follow::Ask, need_ask = which != Follow::Bid;
    const bool has_bid = std::isfinite(q->bid) && q->bid > 0, has_ask = std::isfinite(q->ask) && q->ask > 0;
    if (need_bid && need_ask && !has_bid && !has_ask) return "No bid or ask";
    if (need_bid && !has_bid) return "No bid";
    if (need_ask && !has_ask) return "No ask";
    if (has_bid && has_ask && q->bid > q->ask) return "Quote is crossed";
    // A delayed quote can look fresh (IB stamps delayed data with the local clock), and a snapshot isn't the market now:
    // as the strict rule for a live market order (market::price_for, Strictness::Strict).
    if (q->delayed) return "Quote is delayed, not live";
    if (!q->stream) return "Quote is a snapshot, not live";
    Millis oldest = std::numeric_limits<Millis>::max();
    if (need_bid) oldest = std::min(oldest, q->bid_time);
    if (need_ask) oldest = std::min(oldest, q->ask_time);
    if (oldest <= 0) return "Quote has no time";
    if (now - oldest > fresh_ms) return QString("Quote %1 old, not live").arg(fmt::age(now - oldest));
    return {};
}

Millis confirm_deadline(const orders::OrderService& svc, Millis expires_at) {
    return now_ms() + std::clamp<Millis>(expires_at - svc.clock_now(), 0, orders::OrderService::kConfirmationMs);
}

// ================================================================ the account choice
AccountList list_accounts(const AppContext& ctx, const QString& broker, const QString& account, bool keep_choice, bool lost_before,
                          bool modifying) {
    AccountList out;
    if (!ctx.orders) return out;
    int first_enabled = -1;
    for (const auto& a : ctx.orders->accounts()) {
        if (!a.on_login) continue;
        AccountList::Item it;
        it.text = QString("%1 · %2").arg(base::mask_account(a.account), paper_text(a.paper));
        if (!a.enabled) it.text += " (trading off)";
        it.key = a.key();
        if (const auto* e = ctx.brokers ? ctx.brokers->entry(a.broker) : nullptr) it.tooltip = e->name + " · " + it.text;
        else it.tooltip = a.broker + " · " + it.text;  // the broker's name for the drop-down entry
        out.items.push_back(it);
        const int i = int(out.items.size()) - 1;
        if (a.enabled && first_enabled < 0) first_enabled = i;
        if (a.broker == broker && a.account == account) out.pick = i;
    }
    if (out.pick < 0 && modifying && !account.isEmpty()) {
        // Modifying: the order's own account is always the entry, never another one, even when it isn't on a login now.
        const auto paper = ctx.orders->paper_of(broker, account);
        AccountList::Item it;
        it.text = QString("%1 · %2 (not connected)").arg(base::mask_account(account), paper_text(paper));
        it.key = broker + "/" + account;
        out.items.push_back(it);
        out.pick = int(out.items.size()) - 1;
    }
    const bool was_lost = keep_choice && lost_before;
    if (out.pick >= 0) {
        out.lost = false;
    } else if (!account.isEmpty() || was_lost) {
        out.lost = true;  // falling back to another account could move a close or a draft from paper to live
    } else {
        out.pick = first_enabled >= 0 ? first_enabled : 0;
    }
    if (out.items.isEmpty()) out.pick = -1;
    return out;
}

// ================================================================ OrderFormCore
OrderFormCore::OrderFormCore(AppContext& ctx, QObject* parent) : QObject(parent), ctx_(ctx), svc_(ctx.orders) {}

OrderFormCore::~OrderFormCore() = default;

void OrderFormCore::resolve_contract(const QString& broker) {
    auto* r = svc_ ? svc_->router(broker) : nullptr;
    const quint64 seq = ++resolve_seq_;
    contract_broker_ = broker;  // also when there is none, so choosing the old broker again resolves again
    contract_msg_.clear();
    finding_ = false;
    if (!r || !in_.valid()) {
        if (!in_.valid()) contract_msg_ = "This instrument isn't in the symbol list, so it can't be traded here.";
        else if (!broker.isEmpty()) contract_msg_ = "No broker can trade from this account.";
        Q_EMIT contract_status_changed();
        return;
    }
    finding_ = true;
    Q_EMIT contract_status_changed();
    QPointer<OrderFormCore> self(this);
    r->resolve(in_, [self, seq](market::BrokerContract bc) {
        if (!self || seq != self->resolve_seq_) return;
        self->contract_ = bc;
        self->finding_ = false;
        if (!bc.tradable || !bc.standard)
            self->contract_msg_ = "This contract can't be traded here: " + (bc.message.isEmpty() ? QString("the broker refused it.") : bc.message);
        else self->contract_msg_.clear();
        Q_EMIT self->contract_resolved();
    });
}

void OrderFormCore::set_contract(const market::BrokerContract& c, const QString& broker) {
    ++resolve_seq_;  // an answer still on its way is for the old contract
    contract_ = c;
    contract_broker_ = broker;
}

void OrderFormCore::reset_contract() {
    ++resolve_seq_;
    contract_.reset();
    contract_broker_.clear();
}

double OrderFormCore::multiplier() const {
    if (contract_ && contract_->multiplier > 0) return contract_->multiplier;
    if (in_.is_option() && in_.multiplier > 0) return in_.multiplier;
    return 1;
}

void OrderFormCore::watch_quote() {
    quote_sub_.reset();
    feed_sub_.reset();
    if (!ctx_.hub || !in_.id) return;
    // The price (a stock's or an option's) is QuoteService's, held while the form shows it.
    quote_hold_ = ctx_.quotes ? ctx_.quotes->hold(in_) : history::QuoteWatch{};
    const int channels = hub::QuotesChannel | hub::TradesChannel;
    QPointer<OrderFormCore> self(this);
    auto on_quote = [self] {
        if (self) Q_EMIT self->quote_changed();
    };
    quote_sub_ = ctx_.hub->subscribe(hub::SnapshotTopic{in_.id}, this, [on_quote](const hub::QuoteSnapshot&) { on_quote(); },
                                     hub::Throttle::latest(250), hub::TicketDemand, channels);
    feed_sub_ = ctx_.hub->subscribe(hub::FeedStatusTopic{in_.id}, this, [on_quote](const hub::FeedStatus&) { on_quote(); },
                                    hub::Throttle::latest(250));
}

void OrderFormCore::release_quote() {
    quote_sub_.reset();  // a closed form holds no demand
    feed_sub_.reset();
    quote_hold_.release();
}

std::optional<market::MarketQuote> OrderFormCore::quote() const { return svc_ ? svc_->quote(in_) : std::nullopt; }

QString sent_problem(const orders::OrderService& svc, const QStringList& refs) {
    const orders::TrackedOrder* worst = nullptr;
    auto rank = [](const orders::TrackedOrder& o) {
        const bool exit = market::is_exit(o.request.bracket_role);
        if (o.state == market::OrderState::Rejected) return exit ? 3 : 4;
        return exit ? 1 : 2;
    };
    for (const auto& ref : refs) {
        const auto* o = svc.order(ref);
        if (!o || !o->dispatched) continue;
        if (o->state != market::OrderState::Rejected && !(o->state == market::OrderState::Unknown && !o->warning.isEmpty())) continue;
        if (!worst || rank(*o) > rank(*worst)) worst = o;
    }
    if (!worst) return {};
    const auto& r = worst->request;
    const bool rejected = worst->state == market::OrderState::Rejected;
    QString why = !rejected || worst->message.isEmpty() ? worst->warning : worst->message;
    if (why.isEmpty()) why = worst->broker_status;
    static const QRegularExpression lead("^Order rejected\\s*-\\s*reason:\\s*", QRegularExpression::CaseInsensitiveOption);  // IB's
    why = why.simplified().remove(lead);
    const QString what = QString("%1 %2 %3").arg(r.side == market::Side::Sell ? "SELL" : "BUY", fmt::quantity(r.quantity, fmt::kShareDecimals),
                                                 r.instrument.display_name());
    if (rejected) return QString("Rejected by the broker: %1.").arg(what) + (why.isEmpty() ? QString() : " " + why);
    return QString("The broker reported a problem with %1: %2 Check it in the Orders panel.").arg(what, why);
}

QString OrderFormCore::not_ready_text(const QVector<Issue>& issues, const QSet<QString>& acks) {
    QString why;
    for (const auto& i : issues)
        if (i.level == Issue::Refusal || (i.level == Issue::Warning && !acks.contains(i.code))) {
            why = i.text;
            break;
        }
    return why.isEmpty() ? QString("Not ready to send.") : "Not ready to send: " + why;
}

void OrderFormCore::abandon(const QString& why) {
    if (!dialog_) return;
    abandoned_ = why.isEmpty() ? QString("Nothing was transmitted.") : why;
    dialog_->reject();
}

OrderFormCore::SendResult OrderFormCore::send(const orders::Draft& d, const QSet<QString>& acks, QWidget* dialog_parent,
                                              const std::function<QString(const orders::Confirmation&)>& ready,
                                              const std::function<QString()>& last_check) {
    SendResult res;
    res.draft = d;
    if (!svc_ || dialog_) return res;
    auto c = svc_->confirm(d, acks, &res.issues);
    if (!c) return res;
    res.draft = c->draft;
    if (ready)
        if (const QString why = ready(*c); !why.isEmpty()) {
            res.message = why;
            return res;
        }
    // OrderService checks its own expiry again at submit.
    orders::Confirmation shown = *c;
    shown.expires_at = confirm_deadline(*svc_, c->expires_at);
    const QString broker_id = c->draft.request.broker;
    const auto* entry = ctx_.brokers ? ctx_.brokers->entry(broker_id) : nullptr;
    ConfirmDetails details;
    details.broker_name = entry ? entry->name : broker_id;
    {
        const auto& r = c->draft.request;
        // The value the size limit was checked with: a stop's at its stop.
        double price = r.type == OrderType::Stop ? r.stop_price : r.limit_price;
        if (!std::isfinite(price)) price = svc_->estimate_price(in_, r.side).value_or(kNaN);
        const double mult = r.contract.multiplier > 0 ? r.contract.multiplier : 1;
        if (std::isfinite(price)) details.notional = fmt::money(r.quantity * price * mult);
        if (const auto q = svc_->quote(r.instrument); q && (std::isfinite(q->bid) || std::isfinite(q->ask))) {
            const Millis now = now_ms();
            const Millis t = std::max(q->bid_time, q->ask_time);
            details.quote_now = QString("bid %1 · ask %2%3")
                                    .arg(fmt::price(q->bid), fmt::price(q->ask), t > 0 ? " (" + fmt::age(now - t) + ")" : QString());
        }
    }
    // From the checks confirm() just ran: a limit far through the market, and a wide option spread (decision 0014).
    for (const auto& i : res.issues)
        if (i.level == Issue::Notice && (i.code == "price.through" || i.code == "stop.quote" || (i.code == "spread" && i.highlight)))
            details.cautions << i.text;
    // What a stop can do that its price doesn't say, as the bracket's confirmation has it.
    if (const auto& r = c->draft.request; r.type == OrderType::Stop)
        details.cautions << QString("A stop becomes a market order when touched and can fill %1 %2 in a fast or thin market.")
                                .arg(r.side == Side::Sell ? "below" : "above", fmt::price(r.stop_price));
    else if (r.type == OrderType::StopLimit)
        details.cautions << QString("A stop-limit may not fill if the price gaps %1 its limit of %2.")
                                .arg(r.side == Side::Sell ? "below" : "above", fmt::price(r.limit_price));
    // The market may have touched the old stop and come back, which the service can't see (its "amend.triggered").
    if (const auto& r = c->draft.request; r.type == OrderType::StopLimit && c->draft.kind == market::OrderOp::Amend)
        if (const auto* o = svc_->order(c->draft.target_ref); o && std::abs(o->request.stop_price - r.stop_price) > 1e-9)
            details.cautions << QString("If the market already touched the old stop (%1), this is a working limit order and can fill at once.")
                                    .arg(fmt::price(o->request.stop_price));
    // On the heap, watched: the form or the dialog's parent may be deleted inside exec()'s event loop (the dialog with it).
    QPointer<OrderFormCore> self(this);
    QPointer<QWidget> parent_alive(dialog_parent);
    QPointer<OrderConfirmDialog> dlg(new OrderConfirmDialog(shown, details, now_ms, dialog_parent));
    dialog_ = dlg;
    abandoned_.clear();
    if (on_confirm_dialog) on_confirm_dialog(dlg);
    // A hook (a test, or the form reacting to a change) may have abandoned it already: exec() would still show it.
    const int answer = abandoned_.isEmpty() && dlg ? dlg->exec() : int(QDialog::Rejected);
    if (!self || (dialog_parent && !parent_alive)) {
        // The form went away while the dialog was open: nothing of it may be read or sent. (`this` is gone: touch nothing.)
        if (dlg) dlg->deleteLater();
        res.outcome = Outcome::Abandoned;
        res.message = "The order form closed while the confirmation was open. Nothing was transmitted.";
        return res;
    }
    const bool expired = dlg && dlg->expired();
    delete dlg.data();  // exec() has returned: as the dialog on the stack it replaces, gone before send() returns
    dialog_ = nullptr;
    if (!abandoned_.isEmpty()) {
        res.outcome = Outcome::Abandoned;
        res.message = abandoned_;
        abandoned_.clear();
        return res;
    }
    if (answer != QDialog::Accepted) {
        res.outcome = expired ? Outcome::Expired : Outcome::Cancelled;
        return res;
    }
    if (last_check)
        if (const QString why = last_check(); !why.isEmpty()) {
            res.outcome = Outcome::Refused;
            res.message = why;
            return res;
        }
    const auto sub = svc_->submit(*c);
    res.issues = sub.issues;
    if (!sub.sent) {
        res.outcome = Outcome::Refused;
        res.message = sub.message.isEmpty() ? QString("Nothing was transmitted.") : sub.message;
        return res;
    }
    res.outcome = Outcome::Sent;
    res.order_ref = sub.order_ref;
    return res;
}

}  // namespace swa::ui
