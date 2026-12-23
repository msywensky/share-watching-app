// SPDX-License-Identifier: Apache-2.0
#include "base/format.hpp"

#include <algorithm>
#include <cmath>

namespace swa::fmt {

namespace {

QString dash() { return QStringLiteral("—"); }

// The fewest decimals from `lo` to `hi` that show v as it is; `hi` when none does.
int decimals_of(double v, int lo, int hi) {
    for (int d = lo; d < hi; ++d) {
        const double scaled = v * std::pow(10.0, d);
        if (std::fabs(scaled - std::round(scaled)) < 1e-6) return d;
    }
    return hi;
}

// Whether v still reads as negative once rounded: never "-0.00".
bool shown_negative(double v, int decimals) { return v < 0 && std::fabs(v) * std::pow(10.0, decimals) >= 0.5; }

// A magnitude's text with its currency, on the side the locale puts it.
QString with_unit(const QString& text, const QString& currency) {
    const bool dollars = currency.isEmpty() || currency == QLatin1String("USD");
    const bool before = QLocale().toCurrencyString(1.0, QStringLiteral("$")).startsWith('$');
    if (before) return dollars ? "$" + text : currency + " " + text;
    return text + QChar(QChar::Nbsp) + (dollars ? QStringLiteral("$") : currency);
}

}  // namespace

QString number(double v, int decimals) { return std::isfinite(v) ? QLocale().toString(v, 'f', decimals) : dash(); }

QString number_signed(double v, int decimals) {
    if (!std::isfinite(v)) return dash();
    return (shown_negative(v, decimals) ? QLocale().negativeSign() : QStringLiteral("+")) + number(std::fabs(v), decimals);
}

QString decimal(double v, int min_decimals, int max_decimals) {
    return std::isfinite(v) ? number(v, decimals_of(v, min_decimals, max_decimals)) : dash();
}

QString price(double v) { return decimal(v, 2, 4); }

QString price(double v, int decimals) { return number(v, decimals < 0 ? auto_decimals(v) : decimals); }

QString strike(double v) {
    if (!std::isfinite(v)) return dash();
    QLocale l;
    l.setNumberOptions(l.numberOptions() | QLocale::OmitGroupSeparator);
    return l.toString(v, 'f', decimals_of(v, 0, 3));
}

QString money(double v, const QString& currency, int decimals) {
    if (!std::isfinite(v)) return dash();
    const QString text = with_unit(number(std::fabs(v), decimals), currency);
    return shown_negative(v, decimals) ? QLocale().negativeSign() + text : text;
}

QString money_signed(double v, const QString& currency) {
    if (!std::isfinite(v)) return dash();
    if (std::fabs(v) < 0.005) return money(0, currency);
    return v > 0 ? "+" + money(v, currency) : money(v, currency);
}

QString money_short(double v) {
    if (!std::isfinite(v)) return dash();
    const double a = std::fabs(v);
    if (a < 0.005) return money(0, {}, 0);
    const QString sign = v > 0 ? QStringLiteral("+") : QLocale().negativeSign();
    // One decimal below 100, none when it rounds to a whole number.
    auto scaled = [](double x) { return number(x, x < 100 && std::fabs(std::round(x * 10) - 10 * std::round(x)) > 0.5 ? 1 : 0); };
    if (a >= 1e6) return sign + with_unit(scaled(a / 1e6) + "M", {});
    if (a >= 1e3) return sign + with_unit(scaled(a / 1e3) + "K", {});
    if (a < 10) return sign + money(a, {}, std::fabs(a - std::round(a)) < 0.005 ? 0 : 2);  // cents matter here
    return sign + money(a, {}, 0);
}

QString percent(double ratio, int decimals) { return std::isfinite(ratio) ? number(ratio * 100, decimals) + "%" : dash(); }

QString quantity(double q, int max_decimals) { return decimal(q, 0, max_decimals); }

QString plural(double n, const char* one, const char* many) {
    return quantity(n) + " " + QString::fromUtf8(std::fabs(n - 1) < kEps ? one : many);
}

QString contracts_and_shares(double contracts, double shares) {
    QStringList parts;
    if (contracts > 0) parts << plural(contracts, "contract", "contracts");
    if (shares > 0) parts << plural(shares, "share", "shares");
    return parts.join(QString::fromUtf8(" · "));
}

QString age(Millis ms) {
    const qint64 s = std::max<qint64>(0, ms / 1000);
    if (s < 60) return QString("%1 s").arg(s);
    if (s < 3600) return QString("%1 min").arg(s / 60);
    return QString("%1 h").arg(s / 3600);
}

QString plain(double v, int decimals) { return QString::number(v, 'f', decimals); }

const QLocale& english_dates() {
    static const QLocale l(QLocale::English, QLocale::UnitedStates);
    return l;
}

}  // namespace swa::fmt
