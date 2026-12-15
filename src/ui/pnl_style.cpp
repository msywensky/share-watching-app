// SPDX-License-Identifier: Apache-2.0
#include "ui/pnl_style.hpp"

#include <QFontDatabase>
#include <QLocale>
#include <QtGlobal>

#include <cmath>

#include "chart/chart_types.hpp"

namespace swa::ui {

namespace {
const QLocale& en() {
    static const QLocale l(QLocale::English, QLocale::UnitedStates);
    return l;
}
bool zero(double v) { return std::fabs(v) < 0.005; }
}  // namespace

QColor PnlStyle::color(double v) const { return zero(v) ? text : v > 0 ? up : down; }

QColor PnlStyle::tint(double v) const {
    if (zero(v)) return Qt::transparent;
    QColor c = v > 0 ? up : down;
    c.setAlphaF(dark ? 0.24 : 0.16);
    return c;
}

PnlStyle PnlStyle::from(const QPalette& p) {
    const chart::ChartConfig candles;
    PnlStyle s;
    s.dark = p.color(QPalette::Window).lightness() < 128;
    s.up = candles.up;
    s.down = candles.down;
    if (!s.dark) {  // the same hues, darker, so text on a light surface keeps its contrast
        s.up = s.up.darker(125);
        s.down = s.down.darker(115);
    }
    s.text = p.color(QPalette::Text);
    s.muted = p.color(QPalette::PlaceholderText);
    s.highlight = p.color(QPalette::Highlight);
    return s;
}

QString money_abs(double v) { return "$" + en().toString(std::fabs(v), 'f', 2); }

QString money(double v) {
    if (zero(v)) return "$0.00";
    return (v > 0 ? "+" : "-") + money_abs(v);
}

QString money_short(double v) {
    const double a = std::fabs(v);
    if (a < 0.005) return "$0";
    const QString sign = v > 0 ? "+" : "-";
    auto fmt = [](double x, const char* unit) {
        QString t = QString::number(x, 'f', x < 100 ? 1 : 0);  // "+$26.4K", "+$264K"
        if (t.endsWith(".0")) t.chop(2);
        return t + unit;
    };
    if (a >= 1e6) return sign + "$" + fmt(a / 1e6, "M");
    if (a >= 1e3) return sign + "$" + fmt(a / 1e3, "K");
    if (a < 10) {  // cents matter here: "-$1.65", "+$2"
        QString t = QString::number(a, 'f', 2);
        if (t.endsWith(".00")) t.chop(3);
        return sign + "$" + t;
    }
    return sign + "$" + en().toString(qint64(std::llround(a)));
}

QString percent(double ratio, int decimals) { return QString::number(ratio * 100, 'f', decimals) + "%"; }

QString count(double n) {
    if (std::fabs(n - std::round(n)) < 1e-9) return en().toString(qint64(std::llround(n)));
    QString t = en().toString(n, 'f', 4);
    while (t.endsWith('0')) t.chop(1);
    return t;
}

QString price(double p) {
    for (int d = 2; d < 4; ++d)
        if (std::fabs(p * std::pow(10, d) - std::round(p * std::pow(10, d))) < 1e-6) return en().toString(p, 'f', d);
    return en().toString(p, 'f', 4);
}

QString coloured(const QString& text, double v, const PnlStyle& s) {
    if (zero(v)) return text.toHtmlEscaped();
    return QString("<span style=\"color:%1\">%2</span>").arg(s.color(v).name(), text.toHtmlEscaped());
}

QFont tabular(const QFont& base) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    QFont f = base;
    f.setFeature(QFont::Tag("tnum"), 1);
    return f;
#else
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setPointSizeF(base.pointSizeF());
    return f;
#endif
}

}  // namespace swa::ui
