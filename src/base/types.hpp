// SPDX-License-Identifier: Apache-2.0
// Shared value types for the Share Watching App.
#pragma once

#include <QDateTime>
#include <QHash>
#include <QMetaType>
#include <QString>
#include <QVector>

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace swa {

using InstrumentId = qint64;  // local integer key (instrument.id)
using Millis = qint64;        // UTC epoch milliseconds

inline constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
// Tolerance for comparing prices and quantities.
inline constexpr double kEps = 1e-9;
// The wall clock in UTC epoch milliseconds: the one clock the app reads for timestamps and deadlines.
inline Millis now_ms() { return QDateTime::currentMSecsSinceEpoch(); }

// Chart intervals (design §9.2).
enum class Interval : std::uint8_t { M1, M2, M3, M5, M10, M15, M30, M45, H1, H2, H3, H4, D1, W1, MN1 };

QString interval_name(Interval i);          // "1m", ..., "1D", "1W", "1M"
std::optional<Interval> interval_from(const QString& s);
int interval_minutes(Interval i);           // intraday only; D1 = 1440, W1/MN1 = 0
bool interval_intraday(Interval i);
qint64 interval_nominal_ms(Interval i);
QVector<Interval> all_intervals();

// Resolutions a history provider is asked for (and stored at); coarser chart intervals are derived.
enum class SourceInterval : std::uint8_t { M1, M5, H1, D1 };
QString source_name(SourceInterval s);  // "1m","5m","1h","1d"
int source_minutes(SourceInterval s);

enum class SessionMode : std::uint8_t { Regular, Extended };

enum class InstrumentKind : std::uint8_t { Stock, Etf, Option };
QString kind_name(InstrumentKind k);  // "stock" | "etf" | "option" (as stored)
InstrumentKind kind_from(const QString& s);

// A US stock, ETF or listed option (docs/ib-alpaca-trading-plan.md, "Instrument"). No broker-specific
// fields: each broker keeps its own contract data in user2.db broker_contract.
struct Instrument {
    InstrumentId id{0};
    QString code;       // the symbol: a ticker ("AAPL", "BRK.B") or a compact OCC symbol ("AAPL261218C00250000")
    QString exchange{"US"};  // calendar key, never displayed: "US" (stocks, ETFs) or "USOPT" (options)
    QString name;
    InstrumentKind kind{InstrumentKind::Stock};
    QString primary_exchange;  // listing venue, e.g. "NASDAQ"
    QString currency{"USD"};
    // Options.
    InstrumentId underlying{0};
    QDate expiry;
    double strike{kNaN};
    QChar right;               // 'C' | 'P'
    double multiplier{1};
    QString option_root;       // IB trading class / Alpaca root: tells standard from adjusted contracts
    bool synthetic{false};     // demo-mode instrument
    QString symbol() const { return code; }  // the whole string is the symbol: no splitting on '.'
    bool is_option() const { return kind == InstrumentKind::Option; }
    // e.g. "AAPL" or, for an option, "AAPL 18 Dec 26 250 C" (the OCC root, expiry, strike and right).
    QString display_name() const;
    bool valid() const { return id != 0; }
};

// One stored bar (store row / chart bar). Volume NaN = missing, never 0.
struct BarRec {
    Millis t{0};       // bar open, UTC ms
    Millis t_end{0};   // exclusive end
    double o{0}, h{0}, l{0}, c{0};
    double v{kNaN};
    quint16 status{0};  // kBar* bits; 0 = final
    // Set on intraday chart bars built from finer ones, never stored: the volume-weighted average price of the
    // source bars (NaN = not known, use HLC3) and its variance inside the bar. reg_* are the same for the part of
    // the bar inside the regular session, only when that is not all of it (09:00-10:00 with pre-market shown).
    double vw{kNaN}, vvar{0};
    double reg_v{kNaN}, reg_vw{kNaN}, reg_vvar{0};
    bool has_volume() const { return std::isfinite(v); }
};

// BarRec::status bits (design §6.4). The values of the remaining bits are kept.
constexpr quint16 kBarProvisional = 1;  // may still change (recent, or built from the live feed)
constexpr quint16 kBarKagiYang = 4;     // Kagi transform: a yang (thick) segment
constexpr quint16 kBarMissing = 8;      // placeholder: trading time inside final coverage with no data
constexpr quint16 kBarExtended = 64;    // pre-market or after-hours
constexpr quint16 kBarIncomplete = 128; // built from fewer source bars than the market was open for
inline bool is_placeholder(const BarRec& b) { return (b.status & kBarMissing) != 0; }
inline bool is_provisional(const BarRec& b) { return (b.status & kBarProvisional) != 0; }
// The last bar with prices, skipping placeholders (nth = 1 gives the one before it); nullptr if none.
inline const BarRec* last_real(const QVector<BarRec>& bars, int nth = 0) {
    for (int i = bars.size() - 1; i >= 0; --i)
        if (!is_placeholder(bars[i]) && nth-- == 0) return &bars[i];
    return nullptr;
}

struct BarSeries {
    InstrumentId instrument{0};
    Interval interval{Interval::D1};
    SessionMode session{SessionMode::Regular};
    QVector<BarRec> bars;        // history (shared, immutable once published)
    QVector<BarRec> tail;        // live provisional bars after history
    bool replace_last{false};    // tail[0] supersedes the last history bar
    int count() const { return bars.size() - (replace_last && !bars.isEmpty() ? 1 : 0) + tail.size(); }
    const BarRec& at(int i) const {
        const int h = bars.size() - (replace_last && !bars.isEmpty() ? 1 : 0);
        return i < h ? bars[i] : tail[i - h];
    }
    bool empty() const { return count() == 0; }
    QVector<QPair<Millis, Millis>> pending;  // ranges being fetched
    bool clock_aligned{false};               // built from clock-aligned 1h bars (P25)
    bool start_of_history{false};
    bool synthetic{false};
    QString source;                          // "1m", "5m", "1h", "1d"
    // Where the source data behind `bars` ends: the newest source bar's end, but never later than
    // the build time (a provider's in-progress bar covers only up to when it was fetched). Live
    // minutes after this point are merged into the chart; earlier ones are already in `bars`.
    Millis source_end{0};
    QString notice;                          // e.g. "not available at this resolution for this range"
    int outside_hours{0};                    // source bars outside trading hours, not shown
    int missing_slots{0};                    // placeholders among `bars`
    quint64 revision{0};
};
using BarSeriesPtr = std::shared_ptr<const BarSeries>;

struct SeriesKey {
    InstrumentId instrument{0};
    Interval interval{Interval::D1};
    SessionMode session{SessionMode::Regular};
    friend bool operator==(const SeriesKey&, const SeriesKey&) = default;
    QString str() const;
};
inline size_t qHash(const SeriesKey& k, size_t seed = 0) {
    return ::qHash(k.str(), seed);
}

int auto_decimals(double price);  // how many decimals a price of this size is shown with

}  // namespace swa

Q_DECLARE_METATYPE(swa::Interval)
Q_DECLARE_METATYPE(swa::SeriesKey)
