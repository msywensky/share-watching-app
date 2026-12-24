// SPDX-License-Identifier: Apache-2.0
// swa_trades: the trade history's engine (docs/trade-history-plan.md, H2; decision 0015). Pure functions over value copies:
// fills from the journal's rows, round trips, and the statistics, calendar and chart series of a selection. Safe to call on
// any thread. Everything outside the journal (the calendar, the instrument master, fee rates, positions, the clock) comes
// in through Env, which main.cpp fills and tests replace. Read-only: nothing here writes, and nothing on the order path
// links this module.
#pragma once

#include <QDate>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <functional>
#include <optional>

#include "market/broker.hpp"
#include "market/symbology.hpp"
#include "trading/journal.hpp"

namespace swa::trades {

// How a fill's fee is known (D6, D14).
enum class FeeState : std::uint8_t {
    Reported,     // the broker's commission report
    Estimated,    // a broker that doesn't report commissions: the owner's rate x quantity ("≈")
    Pending,      // a broker that reports commissions, not in yet ("pending")
    NotReported,  // a broker that doesn't report them, and no rate set ("—")
};

// What the instrument master knows about a symbol (D15).
struct InstrumentInfo {
    InstrumentKind kind{InstrumentKind::Stock};
    double multiplier{0};  // 0 = not known
    QString underlying;    // an option's underlying symbol; empty where the master doesn't say
};

// The owner's fee estimate for a broker that doesn't report commissions (D6): per option contract and per share.
struct FeeRate {
    std::optional<double> per_contract, per_share;
    bool operator==(const FeeRate&) const = default;
};

// The fee-rate settings (D6): Setting "trade_history_fee_per_contract.<broker>" and "trade_history_fee_per_share.<broker>",
// dollars as text. Empty, not a number or negative means no rate.
QString fee_setting_key(const QString& broker, bool per_share);
std::optional<double> parse_fee_rate(const QString& text);

// Where a paper account's history starts (D18, decision 0015): Setting "trade_history_start.<broker>.<account>", UTC
// milliseconds as text, written by the page's Clear history. Empty, not a whole number or not positive means no start.
QString history_start_key(const QString& broker, const QString& account);
std::optional<Millis> parse_history_start(const QString& text);

// TradeHistoryService may rebuild on a worker thread. It calls paper_of, reports_commission, fee_rate and history_start on
// the GUI thread only (it resolves them for every broker and account before the worker starts); every other function must
// be safe to call from any thread (the calendar and the stores lock their own state).
struct Env {
    // The New York calendar date of a time (MarketCalendar::trading_date("US", t)).
    std::function<QDate(Millis)> trading_date;
    // A New York wall-clock time (minutes after midnight) on a date, as UTC.
    std::function<Millis(const QDate&, int minute)> ny_time;
    // The master's stock, ETF or option of that symbol; nullopt if it doesn't know it.
    std::function<std::optional<InstrumentInfo>(const QString& symbol)> instrument;
    // An account's paper flag as the broker's login says (OrderService::paper_of); Unknown if none.
    std::function<market::PaperFlag(const QString& broker, const QString& account)> paper_of;
    // Whether the broker reports commissions on fills (BrokerCapabilities::reports_commission). Unset: it does.
    std::function<bool(const QString& broker)> reports_commission;
    std::function<FeeRate(const QString& broker)> fee_rate;
    std::function<std::optional<QString>(const QDate&)> holiday;  // UsCalendar::holiday
    std::function<std::optional<int>(const QDate&)> early_close;  // UsCalendar::early_close (minutes)
    // A symbol's regular-session close on a date, from the history cache only (D3, D17); nullopt when not cached.
    std::function<std::optional<double>(const QString& symbol, const QDate&)> close_on;
    std::function<Millis()> now;
    // A broker of synthetic data (the demo, BrokerEntry::synthetic): its accounts are listed only in --demo (D2).
    std::function<bool(const QString& broker)> is_demo;
    // When an account's history starts (D18): apply_history_start leaves out its paper fills from before it. Unset or
    // nullopt: from its first fill.
    std::function<std::optional<Millis>(const QString& broker, const QString& account)> history_start;
};

// ---------------------------------------------------------------- fills
struct Fill {
    qint64 id{0};  // the execution's order_event.id
    QString exec_id, order_ref;
    QString order_key;  // perm_ref, else broker_order_id, else order_ref
    QString broker, account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    QString symbol;
    bool option{false};
    QString root, underlying;  // option: the OCC root; the underlying (master, else the root without an adjusted digit)
    QDate expiry;
    QChar right;               // 'C' or 'P'
    double strike{0};
    market::Side side{market::Side::Buy};
    double qty{0}, price{0};
    Millis time{0};
    QDate date;                // New York date, a weekend or holiday moved to the next trading day (D16)
    double fee{0};             // reported or estimated; 0 when pending or not reported
    FeeState fee_state{FeeState::Pending};
    std::optional<double> cum_qty;
    double multiplier{1};
    bool multiplier_assumed{false};  // not from the order or the master (100 assumed), or an adjusted root
    // The underlying's price recorded with a live option fill (0016 C1), from FillRow; a correction takes the one of the
    // row it corrects. Empty for a stock, and for a fill recorded without one.
    std::optional<double> underlying_px;
    QString underlying_basis;  // "mid" or "last"
    Millis underlying_at{0};
    bool operator==(const Fill&) const = default;
};

struct Skipped {
    enum class Reason : std::uint8_t { NoBroker, OtherInstrument, Malformed };
    qint64 id{0};
    QString broker, account, symbol;
    Reason reason{Reason::OtherInstrument};
    Millis time{0};                                       // the execution's time (D18)
    market::PaperFlag paper{market::PaperFlag::Unknown};  // as a fill of the account would have it
    bool operator==(const Skipped&) const = default;
};

struct Normalised {
    QVector<Fill> fills;        // oldest event first
    QVector<Skipped> skipped;   // not a fill of a US stock, ETF or option (D15), no broker, or malformed
    QVector<qint64> duplicates; // dropped by the duplicate guard (the lowest id of each is kept)
    int corrected{0};           // executions another execution corrects
    int before_start{0};        // fills apply_history_start left out (D18)
    bool operator==(const Normalised&) const = default;
};

// Rows to fills: corrections applied, commissions attached by exec id (in any order), fees estimated, broker and paper set,
// OCC parsed, dated (D16), other instruments skipped (D15), and one fill under two exec ids counted once (the same broker,
// account, order key, cumulative quantity, quantity and price). An exec id is one broker's: a correction and a commission
// join the rows of their own broker, whatever their account (rows with no broker join each other), so a broker's rows give
// the same fills alone as among the others' (DE8, decision 0021).
Normalised normalise(const QVector<orders::FillRow>& rows, const Env& env);
// `out` becomes the brokers' parts together, in id order. Its fills before the id `from` must be the parts' already.
void merge_normalised(Normalised& out, const QVector<const Normalised*>& parts, qint64 from = 0);

// D18: leaves out each paper fill, and each skipped row of a paper account, from before its account's history start
// (Env::history_start), and counts the fills in before_start. A fill that isn't paper (live, or not known) always stays,
// whatever start its account has. Run after normalise, before build_trades; accounts() before it keeps a cleared account
// listed.
void apply_history_start(Normalised& n, const Env& env);

// The trading day a fill counts on (D16): its New York date, or the next trading day when that is a weekend or holiday.
QDate fill_date(Millis t, const Env& env);

// ---------------------------------------------------------------- trades (round trips)
// One fill, or the part of one, in a trade. A fill through zero gives two legs, one in each trade.
struct Leg {
    qint64 fill_id{0};  // 0: the estimated close at expiry
    Millis time{0};
    market::Side side{market::Side::Buy};
    double qty{0}, price{0}, fee{0};
    FeeState fee_state{FeeState::Reported};
    bool opening{true};
    bool operator==(const Leg&) const = default;
};

// One FIFO match (0016): the part of an opening leg that a closing leg closed. Legs are named by their index in
// Trade::legs, which carries the fill id, so an expiry close (fill id 0) has a leg like any fill. A trade's matches sum to
// its gross (an open trade's to its realised gross).
struct Match {
    int open_leg{0}, close_leg{0};
    double qty{0};
    double gross{0};  // (close price - open price) x qty x multiplier, negated for a short
    bool operator==(const Match&) const = default;
};

struct Trade {
    QString broker, account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    QString symbol;
    bool option{false};
    QString root, underlying;
    QDate expiry;
    QChar right;
    double strike{0};
    bool is_long{true};        // opened with a buy
    double qty{0};             // total opened
    double entry{0}, exit{0};  // quantity-weighted average opening and closing prices
    double gross{0}, fees{0}, net{0};
    double fees_estimated{0};  // the estimated part of fees
    FeeState fee_state{FeeState::Reported};  // for the Fees column: pending, else not reported, else estimated, else reported
    bool fees_complete{true};  // every fill's fee is reported or estimated
    Millis open_time{0}, close_time{0};
    QDate open_date, close_date;
    bool zero_dte{false};
    double multiplier{1};
    bool multiplier_assumed{false};
    bool closed{false};
    // An open trade: what is still open, and the realised FIFO gross of what has closed. In no statistic.
    double open_qty{0};
    double realised{0};
    // D3, D17: closed by the estimate at expiry.
    bool expired{false};
    bool am_settled{false};  // a cash-settled AM root: its value is approximate
    enum class Check : std::uint8_t { None, MayBeExercised, CashValueUnknown };
    Check check{Check::None};
    QVector<Leg> legs;
    QVector<Match> matches;  // in the order the closing legs filled (0016: the chart lines)

    Millis hold() const { return close_time - open_time; }
    bool win() const { return net > 0.005; }
    bool loss() const { return net < -0.005; }
    bool scratch() const { return !win() && !loss(); }
    QString account_key() const { return broker + "/" + account; }
    bool operator==(const Trade&) const = default;
};

struct Trades {
    QVector<Trade> closed;  // closes_before's order
    QVector<Trade> open;    // opens_before's
    bool operator==(const Trades&) const = default;
};
// By close time, then opening time, then the fill that opened the trade: a total order (a fill opens one trade at most), so
// it doesn't depend on which contracts were built together.
bool closes_before(const Trade& a, const Trade& b);
// By opening time, then the fill that opened the trade.
bool opens_before(const Trade& a, const Trade& b);

// Per (broker, account, symbol), in time order: a trade opens when the position leaves zero and closes when it returns. An
// option still open after its expiry's regular close is closed by the estimate (D3, D17) as of env.now.
Trades build_trades(const QVector<Fill>& fills, const Env& env);

// Cash-settled index option roots (D17): the index that settles them and whether they settle AM. nullopt for any other root.
// The table lives in swa_market since 0016's C2, shared with the instrument master's root rule.
using CashSettlement = market::symbology::CashSettlement;
inline std::optional<CashSettlement> cash_settled(const QString& root) { return market::symbology::cash_settled(root); }

// "SPY 582C 0DTE", "TSLA 250C 16 Oct 26", or a stock's symbol.
QString contract_label(const Trade& t);
// "BUY CALL", "SELL PUT"; a stock's "BUY" or "SELL".
QString side_label(const Trade& t);
// "40m", "3h 05m", "2d 3h"; under a minute "45s".
QString hold_label(Millis ms);

// ---------------------------------------------------------------- selections
enum class KindFilter : std::uint8_t { All, Options, Stocks };

struct Timeframe {
    QString label;  // "YTD", "2025"
    int year{0};
    QDate from, to;
    bool ytd{false};
};
// YTD and the two years before it, from today's New York date.
QVector<Timeframe> timeframes(const QDate& today);
// The months the month box offers for a timeframe (1-12): every month of a past year, up to today's in the current one.
QVector<int> months(const Timeframe& tf, const QDate& today);

struct Selection {
    QDate from, to;    // the timeframe
    int month{0};      // 1-12 narrows to that month of the timeframe (D10); 0 = the whole timeframe
    QString broker, account;  // one account (D2)
    QString underlying;       // empty = all
    KindFilter kind{KindFilter::All};
    // The dates the selection covers.
    QDate first() const;
    QDate last() const;
    bool operator==(const Selection&) const = default;
};
// A closed trade in the selection: its close date in the range, its account, underlying and kind.
bool selected(const Trade& t, const Selection& s);
// The selection's closed trades, by close time.
QVector<Trade> select(const QVector<Trade>& closed, const Selection& s);
// The selection's closed trades closing between two dates (inclusive), by close time: a day's or a week's trades.
QVector<Trade> closing_between(const QVector<Trade>& closed, const Selection& s, const QDate& from, const QDate& to);

// ---------------------------------------------------------------- statistics
struct Extreme {
    double net{0};
    QDate date;
    QString contract;
};

struct Summary {
    int trades{0}, wins{0}, losses{0}, scratches{0};
    double gross{0}, net{0}, won{0}, lost{0};
    double fees{0}, fees_estimated{0};
    bool any_fee{false};       // some fill has a fee, reported or estimated
    bool fees_complete{true};  // every fill's fee is known
    bool fees_pending{false};  // some fill's commission hasn't been reported yet (D14)
    std::optional<double> win_rate;       // W / (W + L)
    std::optional<double> profit_factor;  // Won / |Lost|; none without losses
    int days{0};                          // distinct close dates (D8)
    std::optional<double> avg_day, med_day, avg_trade, med_trade, avg_win, med_win, avg_loss, med_loss;
    std::optional<Millis> avg_hold, med_hold;
    double max_drawdown{0};  // <= 0, closed trades by day, the peak starting at 0 (D12)
    QDate dd_peak, dd_trough;  // invalid when there is no drawdown (dd_peak invalid: the peak is the start)
    std::optional<Extreme> largest_win, largest_loss;
    // Options only (D13).
    int option_trades{0};
    double contracts{0};
    int zero_dte{0};
    double zero_dte_contracts{0};
};
Summary summarise(const QVector<Trade>& closed, const Selection& s);

// The median of the values (the mean of the two middle ones for an even count); none when empty.
std::optional<double> median(QVector<double> v);

struct CurvePoint {
    QDate date;
    double day{0};    // the day's net
    double total{0};  // the running sum from 0
    int trades{0};
};
// One point per date with closes in the selection (D11: a chosen month starts from 0).
QVector<CurvePoint> cumulative(const QVector<Trade>& closed, const Selection& s);

struct TickerRow {
    QString underlying;
    int trades{0}, wins{0}, losses{0};
    double net{0}, contracts{0}, shares{0};
    std::optional<double> win_rate;
};
// Per underlying, ranked by net (highest first). The selection's underlying filter is ignored: a chosen one is highlighted.
QVector<TickerRow> by_ticker(const QVector<Trade>& closed, Selection s);

struct RightRow {
    int trades{0}, wins{0}, losses{0};
    double net{0}, contracts{0};
    std::optional<double> win_rate;
};
struct CallsPuts {
    RightRow calls, puts;
};
CallsPuts calls_puts(const QVector<Trade>& closed, const Selection& s);

// ---------------------------------------------------------------- calendar
struct DayCell {
    QDate date;
    bool in_month{false};
    double net{0};
    int trades{0};
    std::optional<QString> holiday;
};
struct WeekRow {
    QDate monday;
    DayCell days[5];
    double total{0};  // the row's in-month days
    int trades{0};
};
struct MonthGrid {
    int year{0}, month{0};
    QVector<WeekRow> rows;  // the weeks (from Monday) holding a weekday of the month: 4 or 5
    double net{0};
    int trades{0}, green{0}, red{0};
    std::optional<double> win_ratio;  // green / (green + red)
};
// A month's grid of the selection's trades (its account, underlying, kind and timeframe; the grid's month, not the
// selection's).
MonthGrid month_grid(const QVector<Trade>& closed, const Selection& s, int year, int month, const Env& env);
// The latest month with a close in the selection's timeframe (ignoring its month); none without trades.
std::optional<int> latest_month(const QVector<Trade>& closed, Selection s);

// ---------------------------------------------------------------- accounts, underlyings, completeness
struct Account {
    QString broker, account;
    market::PaperFlag paper{market::PaperFlag::Unknown};
    QString key() const { return broker + "/" + account; }
    bool operator==(const Account&) const = default;
};
// Every account with a fill: live first, then paper, then unknown. `hidden` leaves out a broker's accounts (the demo's
// outside --demo, D2).
QVector<Account> accounts(const QVector<Fill>& fills, const std::function<bool(const QString& broker)>& hidden = {});
// accounts()' order.
void sort_accounts(QVector<Account>& list);
// The account to start on (D2): the saved one if listed, else the first live, else the first paper, else the first.
std::optional<Account> default_account(const QVector<Account>& list, const QString& saved_key);
// The underlyings of the selection's trades (ignoring its underlying filter), sorted.
QStringList underlyings(const QVector<Trade>& closed, Selection s);

struct Difference {
    QString broker, account, symbol;
    double journal{0}, broker_qty{0};  // signed
};
struct Completeness {
    QVector<Difference> differences;
    QStringList not_compared;  // brokers whose position list isn't complete
    int skipped{0};            // fills of other instruments and unreadable rows (D15)
    bool differs() const { return !differences.isEmpty(); }
};
// The journal's open stock and option positions against each broker's complete position list, per (broker, account,
// symbol). A list that isn't complete is not compared, positions in other instruments are ignored, and so is an account
// `on_login` says the broker's current login doesn't hold (its list can't speak for it; unset: every account). With an
// account, that account only. `closed`: an option the journal closed by the estimate at expiry (D3, D17) that the broker
// still lists isn't a difference: brokers keep an expired contract until their overnight expiry processing.
Completeness completeness(const QVector<Trade>& open, const QHash<QString, market::PositionList>& positions, int skipped,
                          const std::function<bool(const QString& broker, const QString& account)>& on_login = {},
                          const QString& broker = {}, const QString& account = {}, const QVector<Trade>& closed = {});

}  // namespace swa::trades
