// SPDX-License-Identifier: Apache-2.0
// Shared by the trade history tests (docs/trade-history-plan.md): an engine Env over the bundled tzdata and the US
// calendar rules, a small instrument master, fee rates and cached closes the test sets, and a builder of journal fill rows.
// Synthetic only.
#pragma once

#include "test_support.hpp"

#include "trades/round_trips.hpp"
#include "trades/trade_history.hpp"
#include "trading/journal.hpp"

namespace swa_test {

using swa::orders::FillRow;

// A service's source over rows the test holds.
struct RowsSource final : trades::FillSource {
    const QVector<FillRow>* rows;
    explicit RowsSource(const QVector<FillRow>* r) : rows(r) {}
    QVector<FillRow> read(qint64 after_id, int limit) override {
        QVector<FillRow> out;
        for (const auto& r : *rows)
            if (r.id > after_id && out.size() < limit) out.push_back(r);
        return out;
    }
};

struct TradesRig {
    TempStores stores;
    market::MarketCalendar cal{*stores.market, SWA_TEST_TZDATA};
    QHash<QString, trades::InstrumentInfo> master;
    QHash<QString, trades::FeeRate> rates;
    QHash<QString, bool> reports{{"ib", true}, {"alpaca", false}, {"demo", true}};
    QHash<QString, market::PaperFlag> login;  // broker/account -> paper flag of the current login
    QHash<QString, double> closes;            // "SYMBOL yyyy-MM-dd" -> close
    Millis now{0};
    QVector<FillRow> rows;
    qint64 next_id{1};

    TradesRig() {
        for (const char* s : {"AAPL", "TSLA", "SPY", "QQQ", "MSFT", "NVDA"}) master.insert(s, {InstrumentKind::Stock, 1, {}});
        master.insert("SPY", {InstrumentKind::Etf, 1, {}});
        master.insert("QQQ", {InstrumentKind::Etf, 1, {}});
        now = ny(2026, 10, 19, 12, 0);
    }

    // A New York wall-clock time as UTC.
    Millis ny(int y, int m, int d, int h, int mi = 0) const { return ny_time(QDate(y, m, d), h * 60 + mi); }
    Millis ny_time(const QDate& date, int minute) const {
        const auto z = cal.zone("America/New_York");
        const std::int64_t days = date.toJulianDay() - 2440588;  // days since 1970-01-01
        return z->local_to_utc(days * 86400000LL + std::int64_t(minute) * 60000);
    }

    trades::Env env() const {
        trades::Env e;
        e.trading_date = [this](Millis t) { return cal.trading_date("US", t); };
        e.ny_time = [this](const QDate& d, int minute) { return ny_time(d, minute); };
        e.instrument = [this](const QString& s) -> std::optional<trades::InstrumentInfo> {
            auto it = master.constFind(s);
            if (it == master.constEnd()) return std::nullopt;
            return *it;
        };
        e.paper_of = [this](const QString& b, const QString& a) { return login.value(b + "/" + a, market::PaperFlag::Unknown); };
        e.reports_commission = [this](const QString& b) { return reports.value(b, true); };
        e.fee_rate = [this](const QString& b) { return rates.value(b); };
        e.holiday = [](const QDate& d) { return market::UsCalendar::holiday(d); };
        e.early_close = [](const QDate& d) { return market::UsCalendar::early_close(d); };
        e.close_on = [this](const QString& s, const QDate& d) -> std::optional<double> {
            auto it = closes.constFind(s + " " + d.toString(Qt::ISODate));
            if (it == closes.constEnd()) return std::nullopt;
            return *it;
        };
        e.now = [this] { return now; };
        e.is_demo = [](const QString& b) { return b == "demo"; };
        // As main.cpp reads it (D18): the user store's setting, which the page's Clear history writes.
        e.history_start = [this](const QString& b, const QString& a) {
            return trades::parse_history_start(stores.user->setting(trades::history_start_key(b, a)).toString());
        };
        return e;
    }

    // One execution row (and its commission row when given), as OrderJournal::read_fills returns them.
    FillRow& exec(const QString& broker, const QString& account, const QString& symbol, market::Side side, double qty, double price,
                  Millis t, std::optional<double> commission = std::nullopt, market::PaperFlag paper = market::PaperFlag::Paper,
                  double multiplier = 0, const QString& order_ref = {}) {
        FillRow r;
        r.id = next_id++;
        r.source = "execution";
        r.exec_id = QString("x%1").arg(r.id);
        r.order_ref = order_ref.isEmpty() ? QString("ord-%1").arg(r.id) : order_ref;
        r.qty = qty;
        r.price = price;
        r.time = t;
        r.account = account;
        r.symbol = symbol;
        r.side = side;
        r.broker = broker;
        r.paper = paper;
        r.multiplier = multiplier;
        rows.push_back(r);
        const int at = rows.size() - 1;
        if (commission) {
            FillRow c;
            c.id = next_id++;
            c.source = "commission";
            c.exec_id = r.exec_id;
            c.order_ref = r.order_ref;
            c.commission = commission;
            c.time = t;
            c.account = account;
            c.broker = broker;
            c.paper = paper;
            rows.push_back(c);
        }
        return rows[at];
    }
    FillRow& buy(const QString& symbol, double qty, double price, Millis t, std::optional<double> comm = 0.0,
                 const QString& account = "DU1", const QString& broker = "ib") {
        return exec(broker, account, symbol, market::Side::Buy, qty, price, t, comm);
    }
    FillRow& sell(const QString& symbol, double qty, double price, Millis t, std::optional<double> comm = 0.0,
                  const QString& account = "DU1", const QString& broker = "ib") {
        return exec(broker, account, symbol, market::Side::Sell, qty, price, t, comm);
    }

    trades::Normalised normalised() const { return trades::normalise(rows, env()); }
    trades::Trades build() const { return trades::build_trades(normalised().fills, env()); }

    static trades::Selection selection(const QDate& from, const QDate& to, const QString& account = "DU1", const QString& broker = "ib") {
        trades::Selection s;
        s.from = from;
        s.to = to;
        s.broker = broker;
        s.account = account;
        return s;
    }
};

// The appendix vectors' fills (docs/trade-history-plan.md), on IB account DU1 unless given.
inline const QString kV1 = "SPY261016C00582000";
inline const QString kV2 = "QQQ261015P00495000";
inline const QString kV6 = "AAPL261016C00260000";

inline void add_v1(TradesRig& r, const QString& account = "DU1", int stop_after = 4) {
    r.buy(kV1, 5, 2.00, r.ny(2026, 10, 15, 9, 30), 3.25, account);
    if (stop_after > 1) r.buy(kV1, 5, 2.20, r.ny(2026, 10, 15, 9, 35), 3.25, account);
    if (stop_after > 2) r.sell(kV1, 4, 3.00, r.ny(2026, 10, 15, 9, 50), 2.60, account);
    if (stop_after > 3) r.sell(kV1, 6, 2.50, r.ny(2026, 10, 15, 10, 10), 3.90, account);
}

inline void add_v2(TradesRig& r, const QString& account = "DU1", const QString& broker = "ib", std::optional<double> c1 = 1.30,
            std::optional<double> c2 = 1.30) {
    r.sell(kV2, 2, 1.50, r.ny(2026, 10, 15, 10, 18), c1, account, broker);
    r.buy(kV2, 2, 0.40, r.ny(2026, 10, 15, 10, 30), c2, account, broker);
}

inline void add_v6(TradesRig& r) { r.buy(kV6, 3, 0.50, r.ny(2026, 10, 16, 15, 0), 1.95); }

// V10: +300.00 (10-14), -100.00 (10-14), +587.00 (10-15, V1), +217.40 (10-15, V2), 0.00 (10-15, scratch), -151.95 (10-16, V6).
inline void add_v10(TradesRig& r) {
    r.buy("AAPL", 100, 200.00, r.ny(2026, 10, 14, 10, 0));
    r.sell("AAPL", 100, 203.00, r.ny(2026, 10, 14, 11, 0));
    r.buy("TSLA", 10, 250.00, r.ny(2026, 10, 14, 12, 0));
    r.sell("TSLA", 10, 240.00, r.ny(2026, 10, 14, 13, 0));
    add_v1(r);
    add_v2(r);
    r.buy("QQQ", 10, 500.00, r.ny(2026, 10, 15, 11, 0));
    r.sell("QQQ", 10, 500.00, r.ny(2026, 10, 15, 11, 30));
    add_v6(r);
}

// The invariants every selection keeps (plan, "Invariants the tests check").
inline void check_invariants(const trades::Trades& t, const trades::Selection& s, const trades::Env& env) {
    const auto sum = trades::summarise(t.closed, s);
    double scratch = 0;
    for (const auto& tr : trades::select(t.closed, s))
        if (tr.scratch()) scratch += tr.net;
    CHECK(sum.won + sum.lost == Catch::Approx(sum.net - scratch).margin(0.005));
    CHECK(sum.fees + sum.net == Catch::Approx(sum.gross).margin(1e-6));
    CHECK(sum.max_drawdown <= 0);
    const auto curve = trades::cumulative(t.closed, s);
    if (!curve.isEmpty()) CHECK(curve.back().total == Catch::Approx(sum.net).margin(1e-6));
    // Every month of the selection: the weekly totals and the day cells each sum to the month's net.
    double months_net = 0;
    for (QDate m(s.first().year(), s.first().month(), 1); m <= s.last(); m = m.addMonths(1)) {
        const auto g = trades::month_grid(t.closed, s, m.year(), m.month(), env);
        double weeks = 0, cells = 0;
        for (const auto& row : g.rows) {
            weeks += row.total;
            for (const auto& c : row.days)
                if (c.in_month) cells += c.net;
        }
        CHECK(weeks == Catch::Approx(g.net).margin(1e-6));
        CHECK(cells == Catch::Approx(g.net).margin(1e-6));
        if (s.month == 0 || s.month == m.month()) months_net += g.net;
    }
    CHECK(months_net == Catch::Approx(sum.net).margin(1e-6));
}

}  // namespace swa_test
