// SPDX-License-Identifier: Apache-2.0
// swa_ui: what a chart's order lines draw (docs/bracket-orders-plan.md B5, decision 0018 D1 and D2). A pure builder: the
// order service's orders, the chart's symbol and its trading account in, a plain chart::OrderOverlay out. It reads the
// orders; it never changes them.
#pragma once

#include <QHash>
#include <QString>

#include <deque>
#include <functional>

#include "base/types.hpp"
#include "chart/chart_types.hpp"
#include "market/broker.hpp"

namespace swa::orders {
struct TrackedOrder;
}

namespace swa::ui {

struct ChartOrdersEnv {
    // The order service's own rules: an exit waiting for its entry (Held), a bracket's flag ("Position 40, exits for 100")
    // and a bracket's leg by role. Unset: not shown.
    std::function<bool(const orders::TrackedOrder&)> held;
    std::function<QString(const QString& bracket_id)> bracket_flag;
    std::function<const orders::TrackedOrder*(const QString& bracket_id, market::BracketRole)> leg;
    int decimals{2};   // the chart's price decimals
    QString currency;  // the instrument's; P&L is written "$" for USD (or none), else with the code
    // B7. Whether the broker lets a bracket's legs be modified (BrokerCapabilities::bracket_leg_modify): without it a leg has
    // no grip. A single order of the app's can always be dragged.
    bool leg_modify{false};
    // Whether a modify could be sent from this account now: trading on for it, on a login, and a live account signed off.
    // Without it no line has a grip (a drag would only be refused at the release).
    bool can_modify{true};
    // A line dragged and not sent yet: the order's ref and where its line is now (the prompt is open, or the pointer is
    // still down). Drawn there, with the old price as a ghost and the state NOT SENT.
    QString moving_ref;
    double moving_to{kNaN};
    double moving_limit{kNaN};  // a moved stop-limit's limit, on its ladder, as the modify would send it
    // The close warning (D6) by bracket id: shown under the stop loss's tag with the bracket's flag.
    QHash<QString, QString> notices;
    // B10: ≈ an option's price with its underlying at `level` (the chart window's Black-Scholes estimate at the option's
    // implied volatility now); NaN when unknown. Unset: an option exit's line shows no P&L.
    std::function<double(const Instrument& option, double level)> option_estimate;
};

// An order that may still be working at the broker: Submitting through PendingReplace, or Unknown and not resolved.
bool order_open(const orders::TrackedOrder& o);
// A bracket order that may still fill, for the bracket's safeguards (× on an exit, Cancel exits, Flatten; B8): open, or
// Unknown even when marked resolved. Marking says the owner looked, not that the broker ended it.
bool may_fill(const orders::TrackedOrder& o);
// B10: an order drawn at the level it waits for, on the chart of the stock it watches: one whose condition names that stock.
// A condition the app can't name (changed in TWS to another contract, an outside order's) is drawn as before B10: at the
// order's own price, on its own chart.
bool drawn_at_trigger(const market::OrderRequest& r);
// The chart an option bracket belongs on: its underlying's, by the option's root (a standard contract's is the stock's
// symbol). The entry's own symbol for anything else.
QString bracket_chart_symbol(const market::OrderRequest& entry);

// The lines for one chart: every open order on `symbol` (a stock, not its options) in `broker`'s `account` with a price,
// the app's and those placed outside it (D1, D2). Outside orders come first, so the app's are drawn on top. An order that
// waits for `symbol`'s price (an option bracket's exit, B10) is drawn at the level it waits for, whatever it trades.
// B7: a grip on each app order that a modify can be sent for now (Working or PartiallyFilled, not changed outside the app,
// no change pending, a leg only where the broker modifies legs); an amend sent and not confirmed is drawn at its new price
// with the old one as a ghost (a refusal puts it back); a replace (Alpaca) is drawn as its new order only; and a bracket
// whose entry has filled draws the open-position line (role Position, ref "position:<bracket id>") at the entry's average
// fill while an exit is open.
chart::OrderOverlay chart_orders(const std::deque<orders::TrackedOrder>& all, const QString& symbol, const QString& broker,
                                 const QString& account, const ChartOrdersEnv& env);

}  // namespace swa::ui
