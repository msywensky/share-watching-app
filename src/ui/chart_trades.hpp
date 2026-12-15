// SPDX-License-Identifier: Apache-2.0
// swa_ui: what a chart's Trades layer draws (docs/chart-trade-overlays-plan.md C3, decision 0016). A pure builder: one
// account's trades on one underlying (trades::for_underlying, C2), the layer's config and the Portfolio panel's rows in, a
// plain chart::TradeOverlay out. The figures are the trade history's own (H2): nothing is computed again here but the
// average of what is still open. An open trade's mark and unrealised P&L are the Portfolio panel's (D5).
#pragma once

#include <QDate>
#include <QString>

#include <functional>

#include "base/types.hpp"
#include "chart/chart_types.hpp"
#include "trades/chart_trades.hpp"

namespace swa::portfolio {
struct PositionRow;
}

namespace swa::ui {

struct ChartTradesEnv {
    // A UTC time as New York wall-clock milliseconds since the epoch (the calendar's zone, as the trade history page).
    // Unset: Eastern Standard Time.
    std::function<qint64(Millis)> to_ny;
    // A New York wall-clock time (minutes after midnight) on a date, as UTC (trades::Env::ny_time).
    std::function<Millis(const QDate&, int minute)> ny_time;
    // The chart's interval is intraday. Else each fill goes at noon New York on its trading day (D16), which every daily,
    // weekly and monthly bar's span holds.
    bool intraday{true};
    // The Portfolio panel's row for a broker, account and symbol (an OCC symbol for an option), if any.
    std::function<const portfolio::PositionRow*(const QString& broker, const QString& account, const QString& symbol)> position;
    std::function<QString(const QString& broker)> broker_name;  // "Interactive Brokers"; unset: the broker's id
    std::function<Millis()> now;                                // for an open trade's time held; unset: not shown
};

// The day C1 merged (0016): the journal can't tell an option fill recorded before the app recorded the underlying's price
// from one recorded without a fresh quote, so a fill dated before this day says "recorded before this version".
inline const QDate kUnderlyingRecordedFrom{2026, 12, 15};

// The overlay for one chart. Stock and option trades follow cfg.stocks and cfg.options, and the lines cfg.lines; the mode
// (Today or All) is the selection's. Marks are in time order.
chart::TradeOverlay chart_trades(const trades::ChartTrades& sel, const chart::TradesConfig& cfg, const ChartTradesEnv& env);

}  // namespace swa::ui
