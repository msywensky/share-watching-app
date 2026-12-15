// SPDX-License-Identifier: Apache-2.0
#include "market/symbology.hpp"

#include <QHash>
#include <QLocale>
#include <QRegularExpression>

#include <cmath>

namespace swa::market::symbology {

namespace {
const QRegularExpression& occ_re() {
    // Root: 1-6 characters (letters and digits; adjusted roots end in a digit), optionally space-padded.
    static const QRegularExpression re(R"(^([A-Z][A-Z0-9]{0,5}) *(\d{2})(\d{2})(\d{2})([CP])(\d{8})$)");
    return re;
}
const QRegularExpression& ticker_re() {
    static const QRegularExpression re(R"(^[A-Z][A-Z0-9]{0,5}$)");
    return re;
}
}  // namespace

std::optional<Occ> parse_occ(const QString& s) {
    const QString t = s.trimmed().toUpper();
    const auto m = occ_re().match(t);
    if (!m.hasMatch()) return std::nullopt;
    // The padded form is exactly 21 characters; a compact one has no spaces.
    if (t.contains(' ') && t.size() != 21) return std::nullopt;
    const QDate d(2000 + m.captured(2).toInt(), m.captured(3).toInt(), m.captured(4).toInt());
    if (!d.isValid()) return std::nullopt;
    Occ o;
    o.root = m.captured(1);
    o.expiry = d;
    o.right = m.captured(5).at(0);
    o.strike = m.captured(6).toLongLong() / 1000.0;
    return o;
}

static QString occ_tail(const Occ& o) {
    const qint64 milli = std::llround(o.strike * 1000.0);
    return o.expiry.toString("yyMMdd") + o.right + QString("%1").arg(milli, 8, 10, QChar('0'));
}

QString occ_compact(const Occ& o) { return o.root + occ_tail(o); }
QString occ_padded(const Occ& o) { return o.root.leftJustified(6, ' ') + occ_tail(o); }
bool looks_like_occ(const QString& s) { return parse_occ(s).has_value(); }

QString occ_display(const Occ& o) {
    const QLocale c = QLocale::c();
    QString strike = QString::number(o.strike, 'f', 3);
    while (strike.contains('.') && (strike.endsWith('0') || strike.endsWith('.'))) strike.chop(1);
    return QString("%1 %2 %3 %4").arg(o.root, c.toString(o.expiry, "dd MMM yy"), strike, QString(o.right));
}

std::optional<QString> to_ib_stock(const QString& canonical) {
    const QString s = canonical.trimmed();  // case matters: lowercase marks a suffix kind
    if (ticker_re().match(s).hasMatch()) return s;
    static const QRegularExpression cls(R"(^([A-Z][A-Z0-9]{0,5})\.([A-Z])$)");
    const auto m = cls.match(s);
    if (m.hasMatch()) return m.captured(1) + " " + m.captured(2);
    return std::nullopt;
}

std::optional<QString> from_ib_stock(const QString& ib) {
    const QString s = ib.trimmed();  // case matters: lowercase marks a suffix kind
    if (ticker_re().match(s).hasMatch()) return s;
    static const QRegularExpression cls(R"(^([A-Z][A-Z0-9]{0,5}) ([A-Z])$)");
    const auto m = cls.match(s);
    if (m.hasMatch()) return m.captured(1) + "." + m.captured(2);
    return std::nullopt;
}

Classified classify_nasdaq(const QString& symbol, NasdaqColumn column) {
    const QString s = symbol.trimmed();
    if (s.isEmpty()) return {};
    if (ticker_re().match(s).hasMatch()) return {Kind::Common, s};

    if (column == NasdaqColumn::Cqs) {
        // Order matters: longer and lowercase markers first.
        static const QRegularExpression root(R"(^[A-Z][A-Z0-9]{0,5})");
        const auto rm = root.match(s);
        if (!rm.hasMatch()) return {};
        const QString suffix = s.mid(rm.capturedLength());
        if (suffix.startsWith('p')) return {Kind::Preferred, std::nullopt};
        if (suffix.startsWith(".WS")) return {Kind::Warrant, std::nullopt};
        if (suffix == ".U") return {Kind::Unit, std::nullopt};
        if (suffix.endsWith('w')) return {Kind::WhenIssued, std::nullopt};
        if (suffix.startsWith('r')) return {Kind::Right, std::nullopt};
        static const QRegularExpression cls(R"(^\.[A-Z]$)");
        if (cls.match(suffix).hasMatch()) return {Kind::Class, s};
        return {Kind::Other, std::nullopt};
    }

    // ACT/CTCI column.
    static const QRegularExpression act(R"(^([A-Z][A-Z0-9]{0,5})(.*)$)");
    const auto m = act.match(s);
    if (!m.hasMatch()) return {};
    const QString suffix = m.captured(2);
    if (suffix.startsWith('$')) return {Kind::Preferred, std::nullopt};
    if (suffix == ".W") return {Kind::Warrant, std::nullopt};
    if (suffix == ".R") return {Kind::Right, std::nullopt};
    if (suffix == ".U") return {Kind::Unit, std::nullopt};
    if (suffix == ".V" || suffix == ".Z") return {Kind::WhenIssued, std::nullopt};
    if (suffix == ".D" || suffix == ".E") return {Kind::Other, std::nullopt};
    static const QRegularExpression cls(R"(^\.[A-Z]$)");
    if (cls.match(suffix).hasMatch()) return {Kind::Class, s};
    return {Kind::Other, std::nullopt};
}

namespace {

const QHash<QString, CashSettlement>& cash_settled_table() {
    // D17. PM-settled from the index's close on the expiry day; AM-settled from the expiry morning's opening prints (the
    // close is then an approximation). Checked against Cboe's product pages in trade history H2 (decision 0015 lists what
    // was confirmed).
    static const QHash<QString, CashSettlement> list = {
        {"SPXW", {"SPX", false}}, {"XSP", {"XSP", false}},  {"NDXP", {"NDX", false}}, {"RUTW", {"RUT", false}},
        {"SPX", {"SPX", true}},   {"NDX", {"NDX", true}},   {"RUT", {"RUT", true}},   {"VIX", {"VIX", true}},
        {"VIXW", {"VIX", true}},  {"DJX", {"DJX", true}},
    };
    return list;
}

}  // namespace

std::optional<CashSettlement> cash_settled(const QString& root) {
    const auto& list = cash_settled_table();
    auto it = list.constFind(root.toUpper());
    if (it == list.constEnd()) return std::nullopt;
    return *it;
}

QStringList cash_settled_roots() {
    QStringList out = cash_settled_table().keys();
    out.sort();
    return out;
}

QString root_underlying(const QString& root, const std::function<bool(const QString&)>& is_stock) {
    if (const auto cs = cash_settled(root)) return cs->index;
    if (root.isEmpty() || !root.back().isDigit()) return root;
    if (is_stock && is_stock(root)) return root;
    return root.chopped(1);  // one adjustment digit: DEMO21 is DEMO2's class, not a stock "DEMO"'s
}

}  // namespace swa::market::symbology
