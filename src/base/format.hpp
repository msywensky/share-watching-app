// SPDX-License-Identifier: Apache-2.0
// swa_base: the one place that turns a number into text for the user (decision 0021, D1). Digits, grouping, the decimal
// mark and the minus sign are the user's locale's: QLocale(), never QLocale::system(), so a later language setting
// (QLocale::setDefault) is followed. "$" marks US dollars, the currency's code any other. A value that isn't finite is "—".
//
// Not for text a program reads: stored settings, JSON, wire messages, OCC symbols and logs keep the C locale (plain()).
// Dates are not localised: month and day names stay English (english_dates()).
#pragma once

#include <QLocale>
#include <QString>

#include "base/types.hpp"

namespace swa::fmt {

// "1,234.50": exactly `decimals`.
QString number(double v, int decimals);
// The same with the sign always shown: "+1.25", "-0.40"; zero is "+0.00".
QString number_signed(double v, int decimals);
// At least `min_decimals`, more when the value has them, up to `max_decimals`: "10.50", "10.505".
QString decimal(double v, int min_decimals, int max_decimals);

// A price: 2 decimals, up to 4 when it has them. An estimate passes its decimals, so it claims no more than it knows.
QString price(double v);
// A price in the instrument's decimals; negative: chosen by its size (auto_decimals).
QString price(double v, int decimals);
// A strike: up to 3 decimals, trimmed, never grouped (it is part of a contract's name): "585", "182.5", "0.125".
QString strike(double v);

// "$1,985.00", "-$12.50", "EUR 1,985.00". The sign goes where the locale puts the currency: "1.985,00 $" in German.
QString money(double v, const QString& currency = {}, int decimals = 2);
// A change (P&L, a move): "+$202.00", "-$80.00"; less than half a cent is "$0.00", with no sign.
QString money_signed(double v, const QString& currency = {});
// Short for chart labels, in dollars: "+$26.4K", "+$10K", "-$1.2M", "+$264K", "+$850", "-$1.65", "+$2", "$0" (thousands
// with one decimal below 100 and none at .0; whole dollars from $10; cents below).
QString money_short(double v);

// "60.0%" from a ratio (0.6).
QString percent(double ratio, int decimals = 1);

// Every decimal a broker's fractional position can have: order text passes it, so a quantity is never rounded there.
inline constexpr int kShareDecimals = 9;
// "1,420"; a fractional quantity keeps up to `max_decimals`.
QString quantity(double q, int max_decimals = 4);
// "1 trade", "1,420 trades".
QString plural(double n, const char* one, const char* many);
// "2 contracts · 100 shares"; a part that is zero is left out.
QString contracts_and_shares(double contracts, double shares);

// How long ago: "12 s", "3 min", "2 h".
QString age(Millis ms);

// The C locale, not grouped: for logs and for text that is parsed or compared.
QString plain(double v, int decimals);

// English month and day names, whatever the user's locale (D1 leaves dates out).
const QLocale& english_dates();

}  // namespace swa::fmt
