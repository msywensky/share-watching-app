// SPDX-License-Identifier: Apache-2.0
// swa_trades: the trades a chart shows (docs/chart-trade-overlays-plan.md C2, decision 0016). A pure selection over the
// trade history's trades and fills: one account's trades on one underlying, each with what the chart draws (its legs,
// their roles and parts, its FIFO matches) and what the hover card adds (each fill's recorded underlying). The figures
// are the trade history's own (H2): nothing is computed again here. Safe on any thread; read-only.
#pragma once

#include <QDate>
#include <QString>
#include <QVector>

#include <cstdint>
#include <optional>

#include "trades/round_trips.hpp"

namespace swa::trades {

// The Trades layer's modes (O5). Off is the layer hidden, not a mode.
enum class ChartMode : std::uint8_t { Today, All };

// One leg of a chart trade, in the order of Trade::legs (Trade::matches name legs by that index). Its role is the leg's
// side and whether it opens or closes (Leg::side, Leg::opening).
struct ChartLeg {
    Leg leg;                    // the trade history's: fill id (0 for the expiry close), time, side, quantity, price, fee
    int index{0};               // in Trade::legs
    QDate date;                 // the trading day it counts on (D16); an expiry close's is the trade's close date
    bool expiry_close{false};   // the estimated close at expiry (D3, D17): no fill behind it
    bool part{false};           // part of a fill through zero: the fill's other part is a leg of the account's next or
                                // previous trade on the symbol (V3)
    // The underlying's price recorded with the fill (0016 C1). Empty for a stock, an expiry close, and a fill recorded
    // without one (before C1, or with no fresh quote).
    std::optional<double> underlying_px;
    QString underlying_basis;   // "mid" or "last"
    Millis underlying_at{0};
};

struct ChartTrade {
    Trade trade;              // net, gross, fees and their state, hold, expired, check, matches: the trade history's
    QVector<ChartLeg> legs;   // one per Trade::legs entry, in the same order
};

struct ChartTrades {
    QVector<ChartTrade> trades;  // by first opening time
    int on_symbol{0};            // the account's trades on the symbol in All, whatever the mode ("No SPY trades in …")
};

// Today's first day (0016 "Today"): `today` when it is a trading day, else the trading day before it (weekends and
// env.holiday).
QDate last_trading_date(const QDate& today, const Env& env);

// The trades of one account (`account_key`: Trade::account_key(), "<broker>/<account>") on one underlying (`symbol`:
// Trade::underlying, a stock's own symbol or an option's underlying), closed, expired and open. `fills` are the trade
// history's normalised fills in id order (TradeHistoryService::fills()), for each leg's date, recorded underlying and part.
// Today keeps the trades with a leg dated `from` to `through` (last_trading_date and TradeHistoryService::through()) and
// every open trade; All keeps every one.
ChartTrades for_underlying(const Trades& trades, const QVector<Fill>& fills, const QString& symbol, const QString& account_key,
                           ChartMode mode, const QDate& from, const QDate& through);

}  // namespace swa::trades
