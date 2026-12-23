// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_orders.hpp"

#include <QSet>

#include <algorithm>
#include <cmath>

#include "trading/order_service.hpp"

namespace swa::ui {

namespace {

using market::BracketRole;
using market::OrderState;
using orders::TrackedOrder;

// Where the line goes: the level an order waits for on another contract (B10), else a stop's (or stop-limit's) stop, else the
// limit. A market order has none.
double line_price(const market::OrderRequest& r) {
    if (drawn_at_trigger(r)) return r.trigger->price;
    return market::has_stop(r.type) ? r.stop_price : r.limit_price;
}

// An option's short name on its underlying's chart: "585C".
QString short_option(const Instrument& in) {
    if (!in.is_option() || !std::isfinite(in.strike)) return in.code;
    return QString::number(in.strike, 'f', std::abs(in.strike - std::round(in.strike)) < 1e-9 ? 0 : 2) + in.right;
}

QString money(double v, const QString& currency) {
    const QString n = QString::number(std::abs(v), 'f', 2);
    const QString unit = currency.isEmpty() || currency == "USD" ? QString("$") : currency + " ";
    return (v < 0 ? QString::fromUtf8("−") : QString("+")) + unit + n;
}

QString qty(double q) { return QString::number(q, 'f', std::abs(q - std::round(q)) < 1e-9 ? 0 : 2); }

QString was_label(BracketRole role, double price, int decimals) {
    const QString what = role == BracketRole::Entry ? "entry" : role == BracketRole::TakeProfit ? "target" : role == BracketRole::StopLoss ? "stop" : "price";
    return "old " + what + " " + QString::number(price, 'f', decimals);
}

}  // namespace

bool order_open(const TrackedOrder& o) {
    switch (o.state) {
        case OrderState::Submitting:
        case OrderState::Working:
        case OrderState::PartiallyFilled:
        case OrderState::PendingCancel:
        case OrderState::PendingReplace: return true;
        case OrderState::Unknown: return !o.resolved;
        default: return false;
    }
}

bool may_fill(const TrackedOrder& o) { return order_open(o) || o.state == OrderState::Unknown; }

bool drawn_at_trigger(const market::OrderRequest& r) { return r.trigger && !r.trigger->symbol.isEmpty(); }

QString bracket_chart_symbol(const market::OrderRequest& entry) {
    if (entry.instrument.is_option() && !entry.instrument.option_root.isEmpty()) return entry.instrument.option_root;
    return entry.instrument.symbol();
}

chart::OrderOverlay chart_orders(const std::deque<TrackedOrder>& all, const QString& symbol, const QString& broker,
                                 const QString& account, const ChartOrdersEnv& env) {
    chart::OrderOverlay out;
    QVector<chart::OrderLine> outside, app, positions;
    QVector<QString> app_bracket;  // each app line's bracket (empty for a single order), for the bracket's flag
    if (symbol.isEmpty() || account.isEmpty()) return out;
    auto on_chart = [&](const TrackedOrder& o) {
        if (o.broker != broker || o.account != account) return false;
        // B10: an order that waits for this chart's price is drawn here, at its level, whatever it trades.
        if (drawn_at_trigger(o.request)) return o.request.trigger->symbol.compare(symbol, Qt::CaseInsensitive) == 0;
        return o.request.instrument.code.compare(symbol, Qt::CaseInsensitive) == 0 && !o.request.instrument.is_option();
    };
    // A replace (Alpaca, B7): the order being replaced is drawn as its new order only, with the old price as a ghost while
    // the broker hasn't confirmed it. A refused replace ends the new order, and the old one is drawn again.
    QSet<QString> open_refs;
    for (const auto& o : all)
        if (order_open(o)) open_refs.insert(o.order_ref);
    QHash<QString, double> replaced_from;  // the new order's ref -> the old order's line price
    auto replaced = [&](const TrackedOrder& o) { return !o.replaced_by.isEmpty() && o.state == OrderState::PendingReplace && open_refs.contains(o.replaced_by); };
    for (const auto& o : all)
        if (replaced(o)) replaced_from.insert(o.replaced_by, line_price(o.request));
    // Where a line is drawn: a dragged line where it was dragged, an amend sent at its new price, else the order's own.
    auto moving = [&](const TrackedOrder& o) { return !env.moving_ref.isEmpty() && o.order_ref == env.moving_ref && std::isfinite(env.moving_to); };
    auto level = [&](const TrackedOrder& o) {
        if (moving(o)) return env.moving_to;
        return line_price(o.pending_amend ? *o.pending_amend : o.request);
    };
    // Each bracket's fills over its whole chains (an amend may have replaced the order that filled), as the service counts.
    struct Fills {
        double entry_filled{0}, entry_cost{0}, exits_filled{0};
        bool exit_open{false}, entry_buy{true}, here{false};
    };
    QHash<QString, Fills> brackets;
    for (const auto& e : all) {
        const auto& r = e.request;
        if (r.bracket_id.isEmpty()) continue;
        auto& f = brackets[r.bracket_id];
        if (r.bracket_role == BracketRole::Entry) {
            f.entry_buy = r.side == market::Side::Buy;
            f.here = f.here || (on_chart(e) && e.app_owned);
            if (e.filled() > 1e-9) {
                f.entry_filled += e.filled();
                f.entry_cost += e.filled() * e.avg_fill();
            }
        } else if (market::is_exit(r.bracket_role)) {
            f.exits_filled += e.filled();
            if (order_open(e)) f.exit_open = true;
        }
    }
    for (const auto& o : all) {
        if (!on_chart(o) || !order_open(o) || replaced(o)) continue;
        // The order as drawn: an amend sent and not confirmed at its new price (it may be either until the broker says).
        const auto& r = o.pending_amend ? *o.pending_amend : o.request;
        const double price = level(o);
        if (!std::isfinite(price)) continue;  // a market order: no level to draw
        chart::OrderLine l;
        l.order_ref = o.order_ref;
        l.price = price;
        l.buy = r.side == market::Side::Buy;
        l.outside = !o.app_owned;
        // A grip where a modify can be sent now (B7): the app's order, working at the broker, not changed outside the app,
        // no change of its own pending; a bracket's leg only where the broker modifies legs.
        l.grip = env.can_modify && o.app_owned && (o.state == OrderState::Working || o.state == OrderState::PartiallyFilled) && !o.changed_outside &&
                 !o.pending_amend && !o.pending_cancel && o.replaced_by.isEmpty() && (r.bracket_id.isEmpty() || env.leg_modify);
        l.cancellable = o.cancellable();
        switch (r.bracket_role) {
            case BracketRole::Entry: l.role = chart::OrderLineRole::Entry; break;
            case BracketRole::TakeProfit: l.role = chart::OrderLineRole::TakeProfit; break;
            case BracketRole::StopLoss: l.role = chart::OrderLineRole::StopLoss; break;
            default: l.role = chart::OrderLineRole::Single; break;
        }
        l.colour = l.role == chart::OrderLineRole::TakeProfit ? chart::TradeColourRole::Win
                   : l.role == chart::OrderLineRole::StopLoss ? chart::TradeColourRole::Loss
                   : l.buy                                    ? chart::TradeColourRole::Buy
                                                              : chart::TradeColourRole::Sell;
        // Where it was: the price a drag left, an amend's or a replace's old price.
        double was = kNaN;
        if (moving(o)) was = line_price(r);
        else if (o.pending_amend) was = line_price(o.request);
        else if (replaced_from.contains(o.order_ref)) was = replaced_from.value(o.order_ref);
        if (std::isfinite(was) && std::abs(was - price) > 1e-12) {
            l.was = was;
            l.was_text = was_label(r.bracket_role, was, env.decimals);
        }
        // The text: "TP SELL LMT 100 585.50"; a stop-limit "SL SELL STP LMT 100 582.50 / 582.30"; a part filled "60 of 100".
        const QString role = l.role == chart::OrderLineRole::Entry        ? "ENTRY "
                             : l.role == chart::OrderLineRole::TakeProfit ? "TP "
                             : l.role == chart::OrderLineRole::StopLoss   ? "SL "
                                                                          : "";
        const double filled = o.filled();
        QString amount = qty(r.quantity);
        if (filled > 1e-9 && filled < r.quantity) amount = qty(r.quantity - filled) + " of " + qty(r.quantity);
        QString at = QString::number(price, 'f', env.decimals);
        if (drawn_at_trigger(r)) {
            // B10: "TP SPY ≥ 585.50 → SELL 2 585C MKT": the level it waits for, then the order it becomes.
            market::PriceTrigger t = *r.trigger;
            t.price = price;
            l.text = role + market::trigger_text(t, env.decimals) + QString::fromUtf8(" → ") + (l.buy ? "BUY " : "SELL ") + amount + " " +
                     short_option(r.instrument) + " " + market::order_type_code(r.type) +
                     (market::has_limit(r.type) && std::isfinite(r.limit_price) ? " " + QString::number(r.limit_price, 'f', 2) : QString());
        } else if (r.type == market::OrderType::StopLimit && std::isfinite(r.limit_price)) {
            // A dragged stop-limit's limit moves with its stop.
            const double limit = !moving(o)                          ? r.limit_price
                                 : std::isfinite(env.moving_limit)     ? env.moving_limit
                                 : std::isfinite(line_price(r))        ? r.limit_price + (price - line_price(r))
                                                                       : r.limit_price;
            at += " / " + QString::number(limit, 'f', env.decimals);
        }
        if (!drawn_at_trigger(r)) l.text = role + (l.buy ? "BUY " : "SELL ") + market::order_type_code(r.type) + " " + amount + " " + at;
        // The state: HELD, none for an exit working once the entry has fills (the normal case), else the order's own; a
        // dragged line NOT SENT.
        const bool exit = market::is_exit(r.bracket_role);
        const TrackedOrder* entry = exit && env.leg ? env.leg(r.bracket_id, BracketRole::Entry) : nullptr;
        const Fills f = exit ? brackets.value(r.bracket_id) : Fills{};
        if (moving(o)) l.state = "NOT SENT";
        else if (exit && env.held && env.held(o)) l.state = "HELD";
        else if (exit && f.entry_filled > 1e-9 && o.state == OrderState::Working) l.state.clear();
        else l.state = market::order_state_name(o.state).toUpper();
        // An exit's P&L at its level from the entry (its average fill once it has fills, else its price), and R: the
        // distance in units of the stop's risk.
        if (exit && entry && env.leg && r.instrument.is_option()) {
            // B10: an option's exit at its level: ≈ the option's price there, and the P&L from the entry's fill (else its limit).
            const double est = env.option_estimate ? env.option_estimate(r.instrument, price) : kNaN;
            const auto& er = entry->pending_amend ? *entry->pending_amend : entry->request;
            const double from = f.entry_filled > 1e-9 ? f.entry_cost / f.entry_filled : er.limit_price;
            const double mult = r.contract.multiplier > 0 ? r.contract.multiplier : r.instrument.multiplier > 0 ? r.instrument.multiplier : 100;
            if (std::isfinite(est)) {
                l.pnl = QString::fromUtf8("≈ ") + QString::number(est, 'f', 2);
                if (std::isfinite(from)) l.pnl += QString::fromUtf8(" · ≈ ") + money((est - from) * (r.quantity - filled) * mult, env.currency);
            }
        } else if (exit && entry && env.leg) {
            const double from = f.entry_filled > 1e-9 ? f.entry_cost / f.entry_filled : level(*entry);
            const TrackedOrder* sl = env.leg(r.bracket_id, BracketRole::StopLoss);
            if (std::isfinite(from)) {
                const double dir = entry->request.side == market::Side::Buy ? 1.0 : -1.0;
                const double per = (price - from) * dir;
                l.pnl = money(per * (r.quantity - filled), env.currency);
                const double risk = sl ? std::abs(from - level(*sl)) : NAN;
                if (std::isfinite(risk) && risk > 1e-9) l.pnl += QString::fromUtf8(" · ") + QString::number(per / risk, 'f', 1).replace('-', QString::fromUtf8("−")) + "R";
            }
        }
        if (l.outside) {
            outside.push_back(l);
        } else {
            app.push_back(l);
            app_bracket.push_back(r.bracket_id);
        }
    }
    // The flag once per bracket (the service's: the exits against the position, or an exit gone while the entry works; then
    // the close warning): under the stop loss's tag, else the take profit's, else the entry's. A stop cancelled in TWS
    // leaves no stop line to carry the flag that says so (B8).
    auto rank = [](chart::OrderLineRole role) {
        return role == chart::OrderLineRole::StopLoss ? 0 : role == chart::OrderLineRole::TakeProfit ? 1 : 2;
    };
    QHash<QString, int> carrier;
    for (int i = 0; i < app.size(); ++i) {
        const QString& id = app_bracket[i];
        if (id.isEmpty()) continue;
        const auto it = carrier.constFind(id);
        if (it == carrier.cend() || rank(app[i].role) < rank(app[it.value()].role)) carrier.insert(id, i);
    }
    for (auto it = carrier.cbegin(); it != carrier.cend(); ++it) {
        QStringList flags;
        if (env.bracket_flag)
            if (const QString fl = env.bracket_flag(it.key()); !fl.isEmpty()) flags << fl;
        if (const QString n = env.notices.value(it.key()); !n.isEmpty()) flags << n;
        app[it.value()].flag = flags.join(QString::fromUtf8(" · "));
    }
    // The open-position line (B7): a bracket on this chart whose entry has filled, while an exit is open, at the entry's
    // average fill. It is a label, not an order: no grip, no ×; a click on its tag opens the bracket's card.
    for (auto it = brackets.cbegin(); it != brackets.cend(); ++it) {
        const Fills& f = it.value();
        if (!f.here || !(f.entry_filled > 1e-9) || !f.exit_open) continue;
        chart::OrderLine l;
        l.order_ref = "position:" + it.key();
        l.role = chart::OrderLineRole::Position;
        l.colour = chart::TradeColourRole::Open;
        l.buy = f.entry_buy;
        l.price = f.entry_cost / f.entry_filled;
        const double held = std::max(0.0, f.entry_filled - f.exits_filled);
        l.text = QString(f.entry_buy ? "BOUGHT " : "SOLD ") + qty(held) + " @ " + QString::number(l.price, 'f', env.decimals);
        l.state = "OPEN";
        positions.push_back(l);
    }
    std::sort(positions.begin(), positions.end(), [](const chart::OrderLine& a, const chart::OrderLine& b) { return a.order_ref < b.order_ref; });
    out.lines = outside + positions + app;
    return out;
}

}  // namespace swa::ui
