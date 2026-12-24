// SPDX-License-Identifier: Apache-2.0
#include "trades/chart_trades.hpp"

#include <algorithm>

namespace swa::trades {

namespace {

constexpr double kQtyEps = 1e-9;

// The fill of that id: the fills are in id order.
const Fill* find(const QVector<Fill>& fills, qint64 id) {
    const auto it = std::lower_bound(fills.cbegin(), fills.cend(), id, [](const Fill& f, qint64 v) { return f.id < v; });
    return it != fills.cend() && it->id == id ? &*it : nullptr;
}

ChartTrade chart_trade(const Trade& t, const QVector<Fill>& fills) {
    ChartTrade c;
    c.trade = t;
    c.legs.reserve(t.legs.size());
    for (int i = 0; i < t.legs.size(); ++i) {
        ChartLeg l;
        l.leg = t.legs[i];
        l.index = i;
        if (l.leg.fill_id == 0) {
            l.expiry_close = true;
            l.date = t.close_date;
        } else if (const Fill* f = find(fills, l.leg.fill_id)) {
            l.date = f->date;
            l.part = l.leg.qty + kQtyEps < f->qty;
            l.underlying_px = f->underlying_px;
            l.underlying_basis = f->underlying_basis;
            l.underlying_at = f->underlying_at;
        }
        c.legs.push_back(std::move(l));
    }
    return c;
}

bool in_today(const ChartTrade& c, const QDate& from, const QDate& through) {
    if (!c.trade.closed) return true;
    return std::any_of(c.legs.cbegin(), c.legs.cend(),
                       [&](const ChartLeg& l) { return l.date.isValid() && l.date >= from && l.date <= through; });
}

}  // namespace

QDate last_trading_date(const QDate& today, const Env& env) {
    QDate d = today;
    // At most a long weekend plus a holiday; the bound only guards against a calendar that names every day a holiday.
    for (int i = 0; i < 14 && d.isValid(); ++i) {
        if (d.dayOfWeek() <= 5 && !(env.holiday && env.holiday(d))) return d;
        d = d.addDays(-1);
    }
    return today;
}

ChartTrades for_underlying(const Trades& trades, const QVector<Fill>& fills, const QString& symbol, const QString& account_key,
                           ChartMode mode, const QDate& from, const QDate& through) {
    ChartTrades out;
    if (symbol.isEmpty() || account_key.isEmpty()) return out;
    auto take = [&](const QVector<Trade>& list) {
        for (const auto& t : list) {
            if (t.underlying.compare(symbol, Qt::CaseInsensitive) != 0 || t.account_key() != account_key) continue;
            ++out.on_symbol;
            ChartTrade c = chart_trade(t, fills);
            if (mode == ChartMode::Today && !in_today(c, from, through)) continue;
            out.trades.push_back(std::move(c));
        }
    };
    take(trades.closed);
    take(trades.open);
    std::stable_sort(out.trades.begin(), out.trades.end(),
                     [](const ChartTrade& a, const ChartTrade& b) { return a.trade.open_time < b.trade.open_time; });
    return out;
}

}  // namespace swa::trades
