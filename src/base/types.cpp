// SPDX-License-Identifier: Apache-2.0
#include "base/types.hpp"

#include <QLocale>

namespace swa {

QString interval_name(Interval i) {
    switch (i) {
        case Interval::M1: return "1m";
        case Interval::M2: return "2m";
        case Interval::M3: return "3m";
        case Interval::M5: return "5m";
        case Interval::M10: return "10m";
        case Interval::M15: return "15m";
        case Interval::M30: return "30m";
        case Interval::M45: return "45m";
        case Interval::H1: return "1h";
        case Interval::H2: return "2h";
        case Interval::H3: return "3h";
        case Interval::H4: return "4h";
        case Interval::D1: return "1D";
        case Interval::W1: return "1W";
        case Interval::MN1: return "1M";
    }
    return "1D";
}

std::optional<Interval> interval_from(const QString& s) {
    for (auto i : all_intervals())
        if (interval_name(i) == s) return i;
    if (s == "1d" || s == "D") return Interval::D1;
    if (s == "1w" || s == "W") return Interval::W1;
    if (s == "1hr") return Interval::H1;
    return std::nullopt;
}

QVector<Interval> all_intervals() {
    return {Interval::M1,  Interval::M2, Interval::M3, Interval::M5, Interval::M10, Interval::M15, Interval::M30, Interval::M45,
            Interval::H1,  Interval::H2, Interval::H3, Interval::H4, Interval::D1,  Interval::W1,  Interval::MN1};
}

int interval_minutes(Interval i) {
    switch (i) {
        case Interval::M1: return 1;
        case Interval::M2: return 2;
        case Interval::M3: return 3;
        case Interval::M5: return 5;
        case Interval::M10: return 10;
        case Interval::M15: return 15;
        case Interval::M30: return 30;
        case Interval::M45: return 45;
        case Interval::H1: return 60;
        case Interval::H2: return 120;
        case Interval::H3: return 180;
        case Interval::H4: return 240;
        case Interval::D1: return 1440;
        default: return 0;
    }
}

bool interval_intraday(Interval i) { return i < Interval::D1; }

qint64 interval_nominal_ms(Interval i) {
    if (i == Interval::W1) return 7LL * 86400000;
    if (i == Interval::MN1) return 31LL * 86400000;
    return qint64(interval_minutes(i)) * 60000;
}

QString source_name(SourceInterval s) {
    switch (s) {
        case SourceInterval::M1: return "1m";
        case SourceInterval::M5: return "5m";
        case SourceInterval::H1: return "1h";
        case SourceInterval::D1: return "1d";
    }
    return "1d";
}

int source_minutes(SourceInterval s) {
    switch (s) {
        case SourceInterval::M1: return 1;
        case SourceInterval::M5: return 5;
        case SourceInterval::H1: return 60;
        case SourceInterval::D1: return 1440;
    }
    return 1440;
}

QString SeriesKey::str() const {
    return QString("%1/%2/%3").arg(instrument).arg(interval_name(interval)).arg(int(session));
}

int auto_decimals(double price) {
    const double a = std::fabs(price);
    if (!std::isfinite(a) || a == 0) return 2;
    if (a >= 1000) return 2;
    if (a >= 10) return 2;
    if (a >= 1) return 4;
    if (a >= 0.01) return 5;
    return 8;
}

QString format_price(double v, int decimals) {
    if (!std::isfinite(v)) return QStringLiteral("—");
    return QLocale::c().toString(v, 'f', decimals < 0 ? auto_decimals(v) : decimals);
}

QString kind_name(InstrumentKind k) {
    switch (k) {
        case InstrumentKind::Etf: return "etf";
        case InstrumentKind::Option: return "option";
        default: return "stock";
    }
}

InstrumentKind kind_from(const QString& s) {
    if (s.compare("etf", Qt::CaseInsensitive) == 0) return InstrumentKind::Etf;
    if (s.compare("option", Qt::CaseInsensitive) == 0) return InstrumentKind::Option;
    return InstrumentKind::Stock;
}

QString Instrument::display_name() const {
    if (!is_option()) return code;
    // The OCC root is the code before its 15-character tail (yyMMdd, C/P, 8-digit strike x 1000).
    const QString root = code.size() > 15 ? code.left(code.size() - 15).trimmed() : code;
    QString k = QString::number(strike, 'f', 3);
    while (k.contains('.') && (k.endsWith('0') || k.endsWith('.'))) k.chop(1);
    return QString("%1 %2 %3 %4").arg(root, QLocale::c().toString(expiry, "dd MMM yy"), k, QString(right));
}

}  // namespace swa
