// SPDX-License-Identifier: Apache-2.0
// swa_ui: what a chart's order lines draw (docs/bracket-orders-plan.md B5, decision 0018 D1 and D2). A pure builder: the
// order service's orders, the chart's symbol and its trading account in, a plain chart::OrderOverlay out. It reads the
// orders; it never changes them.
#pragma once

#include <QString>

#include <deque>
#include <functional>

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
};

// The lines for one chart: every open order on `symbol` (a stock, not its options) in `broker`'s `account` with a price,
// the app's and those placed outside it (D1, D2). Outside orders come first, so the app's are drawn on top.
chart::OrderOverlay chart_orders(const std::deque<orders::TrackedOrder>& all, const QString& symbol, const QString& broker,
                                 const QString& account, const ChartOrdersEnv& env);

}  // namespace swa::ui
