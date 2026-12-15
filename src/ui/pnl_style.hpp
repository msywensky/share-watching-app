// SPDX-License-Identifier: Apache-2.0
// swa_ui: how the trade history shows money and P&L (docs/trade-history-plan.md, "Style"). One place for the up and down
// colours (the charts' candle colours), their tints per theme, the en_US money formats with the sign always shown, and the
// tabular-digit font for numbers.
#pragma once

#include <QColor>
#include <QFont>
#include <QPalette>
#include <QString>

namespace swa::ui {

struct PnlStyle {
    QColor up, down;      // the charts' candle colours
    QColor text, muted;   // palette Text and PlaceholderText
    QColor highlight;     // palette Highlight (the selected calendar cell, the win-rate bars)
    bool dark{true};
    // A P&L's colour: up, down, or the text colour for zero.
    QColor color(double v) const;
    // A cell's tint: up or down at a low alpha for the theme, transparent for zero.
    QColor tint(double v) const;
    // From a palette (the app's, or a widget's).
    static PnlStyle from(const QPalette& p);
};

// "+$1,234.56", "-$1,234.56"; zero is "$0.00" (no sign).
QString money(double v);
// "$1,234.56" without a sign.
QString money_abs(double v);
// Short for chart labels: "+$26.4K", "+$10K", "-$1.2M", "+$264K", "+$850", "-$1.65", "+$2", "$0" (thousands with one
// decimal below 100 and none at .0; whole dollars from $10; cents below).
QString money_short(double v);
// "60.0%" from a ratio (0.6).
QString percent(double ratio, int decimals = 1);
// "1,420"; a fractional quantity keeps up to four decimals.
QString count(double n);
// A price: two decimals, more when the price has them (up to four).
QString price(double p);
// A rich-text span of the value in its P&L colour.
QString coloured(const QString& text, double v, const PnlStyle& s);
// Tabular digits, so columns of figures line up: the "tnum" feature from Qt 6.7, else the fixed-pitch system font.
QFont tabular(const QFont& base);

}  // namespace swa::ui
