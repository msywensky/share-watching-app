// SPDX-License-Identifier: Apache-2.0
// swa_market: every symbol form in one unit (docs/ib-alpaca-trading-plan.md, "Shared components").
//
// Canonical stock form: the ticker with a dotted share-class suffix, e.g. "BRK.B" (Alpaca and the
// Nasdaq Trader CQS column). The whole string is the symbol; it is never split on '.'.
//
// Sources (public documentation only):
// - OCC/OSI option symbol: root (1-6 chars), expiry yymmdd, C or P, strike x 1000 in 8 digits. The
//   padded form pads the root to 6 characters with spaces (IB's localSymbol for US options).
// - Nasdaq Trader "Ticker Symbol Convention" (trader.aspx?id=CQSsymbolconvention): class suffixes are
//   ".A".."Z" in the CQS, ACT/CTCI and Integrated columns; preferreds are "p" (CQS), "$" (ACT) and
//   "-" (Integrated); warrants ".WS" / ".W" / "+"; rights "r" / ".R" / "^"; units ".U" / ".U" / "=";
//   when issued "w" / ".V or .Z" / "#". Only common shares and share classes get a canonical form
//   here; other kinds are classified so callers can skip them. Note the convention's own ambiguity:
//   ".U" is both "units" and "class U" (and in ACT ".W", ".R", ".V", ".Z" collide with classes), so
//   classification prefers the CQS column, where only ".U" is ambiguous; it is read as a unit.
// - IB writes a share class with a space: "BRK B". Other IB suffix forms are not converted (no
//   guessing): to_ib_stock() returns nullopt for them.
#pragma once

#include <QChar>
#include <QDate>
#include <QString>

#include <optional>

namespace swa::market::symbology {

// ---------------------------------------------------------------- options (OCC / OSI)
struct Occ {
    QString root;      // e.g. "AAPL", "AAPL1"
    QDate expiry;
    QChar right;       // 'C' or 'P'
    double strike{0};  // in dollars, e.g. 250.0 or 12.5
    friend bool operator==(const Occ&, const Occ&) = default;
};
// Parses the compact ("AAPL261218C00250000") or padded ("AAPL  261218C00250000") form.
std::optional<Occ> parse_occ(const QString& s);
QString occ_compact(const Occ& o);  // "AAPL261218C00250000"
QString occ_padded(const Occ& o);   // "AAPL  261218C00250000" (21 characters)
bool looks_like_occ(const QString& s);
// "AAPL 18 Dec 26 250 C"
QString occ_display(const Occ& o);

// ---------------------------------------------------------------- stocks
// "BRK.B" -> "BRK B"; "AAPL" -> "AAPL"; nullopt for forms this unit doesn't convert.
std::optional<QString> to_ib_stock(const QString& canonical);
// "BRK B" -> "BRK.B"; "AAPL" -> "AAPL"; nullopt for anything else with a space.
std::optional<QString> from_ib_stock(const QString& ib);

enum class Kind { Common, Class, Preferred, Warrant, Right, Unit, WhenIssued, Other };
enum class NasdaqColumn { Cqs, Act };
struct Classified {
    Kind kind{Kind::Other};
    std::optional<QString> canonical;  // set for Common and Class only
};
// Classifies a symbol from a Nasdaq Trader symbol-directory column.
Classified classify_nasdaq(const QString& symbol, NasdaqColumn column);

}  // namespace swa::market::symbology
