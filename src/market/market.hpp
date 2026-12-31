// SPDX-License-Identifier: Apache-2.0
// swa_market: provider interfaces, US trading calendars, the instrument master and search.
#pragma once

#include <QDate>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include <trading/data/market_data.hpp>
#include <trading/time/session.hpp>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "market/providers.hpp"

namespace swa::store {
class MarketStore;
struct CalendarDay;
}

namespace swa::market {

// ---------------------------------------------------------------- history and symbols
// A history answer. Errors are typed (providers map their own codes to FetchError); the text for
// the user comes from fetch_error_text(), with `message` as detail for the log.
struct FetchResult {
    QVector<BarRec> bars;
    FetchError error{FetchError::None};
    QString message;
    bool ok() const { return error == FetchError::None; }
};

class IHistoryProvider {
public:
    virtual ~IHistoryProvider() = default;
    virtual QString id() const = 0;  // "alpaca" | "ib" | "demo"
    virtual bool available() const = 0;
    virtual bool supports(SourceInterval iv) const = 0;
    virtual int max_range_days(SourceInterval iv) const = 0;
    // The series a fetch fills (store::SeriesSpec): the feed ('sip', 'iex', 'ib', 'demo', ...), the
    // price basis and the session scope of this provider's bars for an instrument.
    virtual QString feed(const Instrument& in) const = 0;
    virtual QString price_basis(const Instrument& in) const { return in.is_option() ? "midpoint" : "trades"; }
    virtual QString session_scope(const Instrument& in) const { return in.is_option() ? "regular" : "extended"; }
    // Fetches split-adjusted bars in [from, to). The callback may run on any thread.
    virtual void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
                       std::function<void(FetchResult)> done) = 0;
    // The fetches of this instrument that are still waiting get at least this priority (a chart opened a series that was
    // loading in the background). Nothing by default: for a provider whose queue is short. Any thread.
    virtual void raise_priority(const Instrument& in, int priority) {
        Q_UNUSED(in);
        Q_UNUSED(priority);
    }
    // Corporate-action evidence for the split check (HistoryService): the combined price factor of
    // the splits with an ex-date in [from, to] (a 4-for-1 split gives 4, a 1-for-50 reverse split
    // 0.02), 1 when there were none, or nullopt when the provider has no such data. Any thread.
    virtual void split_factor(const Instrument& in, const QDate& from, const QDate& to,
                              std::function<void(std::optional<double>)> done) {
        done(std::nullopt);
    }
};

class ISymbolProvider {
public:
    virtual ~ISymbolProvider() = default;
    virtual bool available() const = 0;
    virtual void search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) = 0;
    // The provider's whole list of US stocks and ETFs (e.g. the Nasdaq Trader symbol files).
    virtual void refresh_master(std::function<void(QVector<Instrument>)> done) = 0;
};

// ---------------------------------------------------------------- calendars
// NYSE holiday and early-close rules (docs/ib-alpaca-trading-plan.md, Phase 1 item 8). Observed
// trading hours from a provider (store calendar_day rows) override them.
class UsCalendar {
public:
    static QDate easter(int year);  // Gregorian computus
    // A full-day closure, with its name (e.g. "Good Friday"), or nullopt.
    static std::optional<QString> holiday(const QDate& d);
    // The regular session's close on an early-close day (13:00 = 780 minutes), or nullopt.
    static std::optional<int> early_close(const QDate& d);
    static QVector<QDate> holidays(int year);
    static QVector<QDate> early_closes(int year);
    static constexpr int kOpen = 9 * 60 + 30, kClose = 16 * 60, kEarlyClose = 13 * 60;
    static constexpr int kPreOpen = 4 * 60, kPostClose = 20 * 60;
};

struct ExchangeSessions {
    QString timezone{"America/New_York"};
    trading::time::SessionSpec regular;
    trading::time::SessionSpec extended;
    // False for an unknown calendar key: the app then never claims the market is open or closed.
    bool hours_known{true};
};

// Where a time falls in the trading day: in the regular session, in the extended hours before or after it, or outside
// every session (nights, weekends, holidays).
enum class SessionPhase { Closed, PreMarket, Regular, AfterHours };

// Calendar keys: "US" (stocks and ETFs: 09:30-16:00 regular, 04:00-20:00 extended) and "USOPT"
// (options: 09:30-16:00, no extended hours), both America/New_York.
class MarketCalendar {
public:
    MarketCalendar(store::MarketStore& store, QString tzdata_dir);
    ExchangeSessions sessions(const QString& exchange) const;
    std::shared_ptr<const trading::time::TimeZone> zone(const QString& name) const;
    trading::time::SessionCalendar calendar(const QString& exchange, SessionMode mode) const;
    // When the market actually trades, for "market closed" badges, gaps in the data and silent
    // streams; invalid where the trading hours are not known.
    trading::time::SessionCalendar open_calendar(const QString& exchange, SessionMode mode = SessionMode::Regular) const;
    // Whether the market is open at t; nullopt where the trading hours are not known.
    std::optional<bool> is_open(const QString& exchange, Millis t, SessionMode mode = SessionMode::Regular) const;
    // The session phase at t: extended hours before the trading day's regular open are pre-market, the rest
    // after-hours. Nullopt where the trading hours are not known.
    std::optional<SessionPhase> session_phase(const QString& exchange, Millis t) const;
    // Daily bar time: the trading date's regular-session open in exchange time, as UTC (design §6.2).
    Millis daily_bar_time(const QString& exchange, const QDate& date) const;
    QDate trading_date(const QString& exchange, Millis t) const;
    // Years from `now` to an option's expiry, taken as 16:00 New York time on the expiry date (for
    // Black-Scholes); negative once it has passed.
    double years_to_expiry(const QDate& expiry, Millis now) const;
    trading::data::SymbolInfo symbol_info(const Instrument& in) const;
    const trading::time::TzDatabase& tzdb() const { return tzdb_; }
    void invalidate();
    // Replaces the rules for one calendar key. For tests that must not depend on the time of day.
    void override_sessions(const QString& exchange, const ExchangeSessions& s);
    // Observed hours from a provider (Alpaca /v2/calendar, IB liquidHours): days that disagree with
    // the UsCalendar rules are written to calendar_day and logged; agreeing days are not written.
    // Returns how many days were written. `source` is "alpaca" or "ib".
    int apply_overrides(const QString& source, const QVector<store::CalendarDay>& days);

private:
    ExchangeSessions build(const QString& exchange) const;
    store::MarketStore& store_;
    trading::time::TzDatabase tzdb_;
    mutable std::mutex m_;
    mutable QHash<QString, ExchangeSessions> cache_;
    QHash<QString, ExchangeSessions> replaced_;  // override_sessions
};

ExchangeSessions builtin_sessions(const QString& exchange);  // the rules only, no overrides

// ---------------------------------------------------------------- instrument master and search
class InstrumentMaster : public QObject {
    Q_OBJECT
public:
    explicit InstrumentMaster(store::MarketStore& store, QObject* parent = nullptr);
    void set_symbol_provider(ISymbolProvider* p) { provider_ = p; }

    // A ticker ("AAPL", "BRK.B") or an OCC symbol (compact or padded). An option not in the store yet
    // is created from its OCC symbol, its underlying stock first.
    std::optional<Instrument> resolve(const QString& symbol);
    std::optional<Instrument> by_id(InstrumentId id);
    // Upserts (an option's underlying first, when `underlying` is 0) and returns the id.
    InstrumentId ensure(const Instrument& in);
    // An option's underlying from its OCC root by the shared rule (symbology::root_underlying, 0016 C2), with this
    // store's stocks and ETFs: DEMO1 when the store knows DEMO1 as a stock, AAPL for AAPL1, SPX for SPXW.
    QString underlying_of_root(const QString& root);
    // Repairs the options ensure stored before 0016's C2, when it dropped every trailing digit of the root and knew no
    // index (DEMO1's and DEMO21's options under a stock "DEMO", SPXW's under a stock "SPXW"): an option no chain wrote,
    // whose root ends in a digit or is cash-settled, held under the stock the old rule names, is pointed at the stock the
    // shared rule names when that differs and is stored (MarketStore::options_for_root_repair). A chain's row is kept
    // (upsert_chain names its underlying, and an adjusted option after a merger can belong to another company). Creates
    // nothing; one transaction. Idempotent: main runs it at each start, so a row repairs once its stock is stored.
    // Returns how many it changed.
    int repair_option_underlyings();
    // Stores one expiry's contracts of one option root (docs/ib-alpaca-trading-plan.md, "Shared
    // components"): the underlying first, then the contracts (OCC symbol, multiplier, option_root,
    // chain_fetched_at) and their open interest, in one transaction, recording the fetch under
    // (provider, feed, underlying, expiry, root). Called by OptionChainService, never by providers.
    // Returns the contracts with their ids.
    QVector<Instrument> upsert_chain(const Instrument& underlying, const QDate& expiry, const QString& provider, const QString& feed,
                                     const QString& root, const QVector<ChainContract>& contracts, Millis fetched_at);
    store::MarketStore& store() { return store_; }
    // Local search (wildcards, FTS5 prefix). Remote fallback when fewer than 5 local results.
    // `done` runs on the GUI thread; it may be called twice (local, then merged remote results).
    void search(const QString& query, int limit, const QString& kind_filter, std::function<void(QVector<Instrument>, bool final)> done);
    // Refreshes the provider's symbol list at most daily (the Nasdaq Trader files change daily).
    void refresh_master();

Q_SIGNALS:
    void master_updated();

private:
    store::MarketStore& store_;
    ISymbolProvider* provider_{nullptr};
    bool fetching_{false};
};

}  // namespace swa::market
