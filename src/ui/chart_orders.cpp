// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_orders.hpp"

#include <cmath>

#include "trading/order_service.hpp"

namespace swa::ui {

namespace {

using market::BracketRole;
using market::OrderState;
using orders::TrackedOrder;

bool open(const TrackedOrder& o) {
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

// Where the line goes: a stop's (or stop-limit's) stop, else the limit. A market order has none.
double line_price(const market::OrderRequest& r) { return market::has_stop(r.type) ? r.stop_price : r.limit_price; }

QString money(double v, const QString& currency) {
    const QString n = QString::number(std::abs(v), 'f', 2);
    const QString unit = currency.isEmpty() || currency == "USD" ? QString("$") : currency + " ";
    return (v < 0 ? QString::fromUtf8("−") : QString("+")) + unit + n;
}

QString qty(double q) { return QString::number(q, 'f', std::abs(q - std::round(q)) < 1e-9 ? 0 : 2); }

}  // namespace

chart::OrderOverlay chart_orders(const std::deque<TrackedOrder>& all, const QString& symbol, const QString& broker,
                                 const QString& account, const ChartOrdersEnv& env) {
    chart::OrderOverlay out;
    QVector<chart::OrderLine> outside, app;
    if (symbol.isEmpty() || account.isEmpty()) return out;
    for (const auto& o : all) {
        const auto& r = o.request;
        if (o.broker != broker || o.account != account || r.instrument.code.compare(symbol, Qt::CaseInsensitive) != 0 ||
            r.instrument.is_option() || !open(o))
            continue;
        const double price = line_price(r);
        if (!std::isfinite(price)) continue;  // a market order: no level to draw
        chart::OrderLine l;
        l.order_ref = o.order_ref;
        l.price = price;
        l.buy = r.side == market::Side::Buy;
        l.outside = !o.app_owned;
        // A grip where the order can be moved once B7 drags lines: the app's, working at the broker.
        l.grip = o.app_owned && (o.state == OrderState::Working || o.state == OrderState::PartiallyFilled);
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
        // The text: "TP SELL LMT 100 585.50"; a stop-limit "SL SELL STP LMT 100 582.50 / 582.30"; a part filled "60 of 100".
        const QString role = l.role == chart::OrderLineRole::Entry        ? "ENTRY "
                             : l.role == chart::OrderLineRole::TakeProfit ? "TP "
                             : l.role == chart::OrderLineRole::StopLoss   ? "SL "
                                                                          : "";
        const double filled = o.filled();
        QString amount = qty(r.quantity);
        if (filled > 1e-9 && filled < r.quantity) amount = qty(r.quantity - filled) + " of " + qty(r.quantity);
        QString at = QString::number(price, 'f', env.decimals);
        if (r.type == market::OrderType::StopLimit && std::isfinite(r.limit_price)) at += " / " + QString::number(r.limit_price, 'f', env.decimals);
        l.text = role + (l.buy ? "BUY " : "SELL ") + market::order_type_code(r.type) + " " + amount + " " + at;
        // The state: Held, Working · OCO once the entry has fills, else the order's own.
        const bool exit = market::is_exit(r.bracket_role);
        const TrackedOrder* entry = exit && env.leg ? env.leg(r.bracket_id, BracketRole::Entry) : nullptr;
        // The entry's fills over its whole chain (an amend may have replaced the order that filled), as the service counts.
        double entry_filled = 0, entry_cost = 0;
        if (exit)
            for (const auto& e : all)
                if (e.request.bracket_id == r.bracket_id && e.request.bracket_role == BracketRole::Entry && e.filled() > 1e-9) {
                    entry_filled += e.filled();
                    entry_cost += e.filled() * e.avg_fill();
                }
        if (exit && env.held && env.held(o)) l.state = "HELD";
        else if (exit && entry_filled > 1e-9 && o.state == OrderState::Working) l.state = QString::fromUtf8("WORKING · OCO");
        else l.state = market::order_state_name(o.state).toUpper();
        // An exit's P&L at its level from the entry (its average fill once it has fills, else its price), and R: the
        // distance in units of the stop's risk.
        if (exit && entry && env.leg) {
            const double from = entry_filled > 1e-9 ? entry_cost / entry_filled : line_price(entry->request);
            const TrackedOrder* sl = env.leg(r.bracket_id, BracketRole::StopLoss);
            if (std::isfinite(from)) {
                const double dir = entry->request.side == market::Side::Buy ? 1.0 : -1.0;
                const double per = (price - from) * dir;
                l.pnl = money(per * (r.quantity - filled), env.currency);
                const double risk = sl ? std::abs(from - line_price(sl->request)) : NAN;
                if (std::isfinite(risk) && risk > 1e-9) l.pnl += QString::fromUtf8(" · ") + QString::number(per / risk, 'f', 1).replace('-', QString::fromUtf8("\u2212")) + "R";
            }
        }
        // The flag once per bracket: under the stop loss's tag.
        if (r.bracket_role == BracketRole::StopLoss && env.bracket_flag) l.flag = env.bracket_flag(r.bracket_id);
        (l.outside ? outside : app).push_back(l);
    }
    out.lines = outside + app;
    return out;
}

}  // namespace swa::ui
