// SPDX-License-Identifier: Apache-2.0
#include "ui/pnl_charts.hpp"

#include <QEvent>
#include <QHelpEvent>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <optional>
#include <tuple>

namespace swa::ui {

namespace {

const QLocale& en_us() {
    static const QLocale l(QLocale::English, QLocale::UnitedStates);
    return l;
}

QString plural(int n, const char* one, const char* many) { return QString("%1 %2").arg(en_us().toString(n), n == 1 ? one : many); }

QString quantity(double contracts, double shares) {
    QStringList parts;
    if (contracts > 0) parts << count(contracts) + (std::abs(contracts - 1) < 1e-9 ? " contract" : " contracts");
    if (shares > 0) parts << count(shares) + (std::abs(shares - 1) < 1e-9 ? " share" : " shares");
    return parts.join(QString::fromUtf8(" · "));
}

QString win_text(const std::optional<double>& rate) { return (rate ? percent(*rate, 0) : QString::fromUtf8("—")) + " win"; }

QColor faded(QColor c, double alpha) {
    c.setAlphaF(alpha);
    return c;
}

}  // namespace

// ================================================================ the axis
NiceAxis nice_axis(double lo, double hi, int max_ticks, double min_step) {
    NiceAxis a;
    if (!std::isfinite(lo)) lo = 0;
    if (!std::isfinite(hi)) hi = 0;
    lo = std::min(lo, 0.0);
    hi = std::max(hi, 0.0);
    if (!(hi - lo > 1e-9)) hi = lo + 100;  // nothing but zero: a scale of 0 to 100
    max_ticks = std::max(2, max_ticks);
    const double raw = (hi - lo) / (max_ticks - 1);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    const double n = raw / mag;
    a.step = std::max((n <= 1 ? 1 : n <= 2 ? 2 : n <= 5 ? 5 : 10) * mag, min_step);
    a.lo = std::floor(lo / a.step + 1e-9) * a.step;
    a.hi = std::ceil(hi / a.step - 1e-9) * a.step;
    for (int i = 0;; ++i) {
        const double v = a.lo + i * a.step;
        if (v > a.hi + a.step * 1e-6) break;
        a.ticks.push_back(std::abs(v) < a.step * 1e-9 ? 0.0 : v);
    }
    return a;
}

// ================================================================ common
PnlChart::PnlChart(QWidget* parent) : QWidget(parent) { setAttribute(Qt::WA_OpaquePaintEvent, false); }

void PnlChart::set_style(const PnlStyle& s) {
    style_ = s;
    update();
}

bool PnlChart::event(QEvent* e) {
    if (e->type() == QEvent::ToolTip) {
        auto* he = static_cast<QHelpEvent*>(e);
        const QString t = tooltip_at(he->pos());
        if (t.isEmpty()) {
            QToolTip::hideText();
            e->ignore();
        } else {
            QToolTip::showText(he->globalPos(), t, this);
        }
        return true;
    }
    return QWidget::event(e);
}

void PnlChart::paint_empty(QPainter& p) const {
    p.setPen(style_.muted);
    p.setFont(font());
    p.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap, empty_);
}

QFont PnlChart::small_font() const {
    QFont f = tabular(font());
    if (font().pointSizeF() > 0) f.setPointSizeF(font().pointSizeF() * 0.9);
    else if (font().pixelSize() > 0) f.setPixelSize(std::max(1, int(font().pixelSize() * 0.9)));
    return f;
}

// ================================================================ cumulative P&L
CumulativeChart::CumulativeChart(QWidget* parent) : PnlChart(parent) {
    setObjectName("curve_chart");
    setAccessibleName("Cumulative P&L chart");
    empty_ = "No closed trades";
}

void CumulativeChart::set_data(QVector<trades::CurvePoint> points, const QDate& from, const QDate& to, bool month) {
    points_ = std::move(points);
    from_ = from;
    to_ = to.isValid() && from.isValid() && to < from ? from : to;
    month_ = month;
    double lo = 0, hi = 0;
    for (const auto& p : points_) {
        lo = std::min(lo, p.total);
        hi = std::max(hi, p.total);
    }
    axis_ = nice_axis(lo, hi, 5, 1.0);
    empty_ = points_.isEmpty() ? QString("No closed trades") : QString();
    if (points_.isEmpty()) {
        setAccessibleDescription("No closed trades");
    } else {
        setAccessibleDescription(QString("Cumulative P&L from %1 to %2: %3 over %4; highest %5, lowest %6")
                                     .arg(en_us().toString(from_, "MMM d"), en_us().toString(to_, "MMM d, yyyy"),
                                          money(points_.back().total), plural(points_.size(), "day", "days"), money(hi),
                                          money(lo)));
    }
    update();
}

CumulativeChart::Frame CumulativeChart::frame() const {
    const QFontMetricsF fm(small_font());
    double label_w = 0;
    for (double t : axis_.ticks) label_w = std::max(label_w, fm.horizontalAdvance(money_short(t)));
    const QRectF r = QRectF(rect()).adjusted(label_w + 10, fm.height() / 2 + 4, -10, -(fm.height() + 8));
    return {r.width() > 1 && r.height() > 1 ? r : QRectF(rect().center(), QSizeF(1, 1))};
}

double CumulativeChart::x_of(const QDate& d, const QRectF& plot) const {
    // One slot per day of the range, each point in the middle of its day's: a one-day range isn't a line on the edge.
    const qint64 slots = std::max<qint64>(1, from_.daysTo(to_) + 1);
    return plot.left() + (double(from_.daysTo(d)) + 0.5) / slots * plot.width();
}

double CumulativeChart::zero_y() const {
    const QRectF plot = frame().plot;
    return axis_.map(0, plot.bottom(), plot.top());
}

QPointF CumulativeChart::origin() const {
    const QRectF plot = frame().plot;
    return {plot.left(), axis_.map(0, plot.bottom(), plot.top())};
}

QVector<QPointF> CumulativeChart::points() const {
    const QRectF plot = frame().plot;
    QVector<QPointF> out;
    out.reserve(points_.size());
    for (const auto& p : points_) out.push_back({x_of(p.date, plot), axis_.map(p.total, plot.bottom(), plot.top())});
    return out;
}

QVector<QPair<QDate, QString>> CumulativeChart::x_ticks() const {
    QVector<QPair<QDate, QString>> out;
    if (!from_.isValid() || !to_.isValid()) return out;
    if (month_) {
        for (int d : {1, 5, 10, 15, 20, 25, 30}) {
            const QDate day(from_.year(), from_.month(), d);
            if (day.isValid() && day <= to_ && day >= from_) out.push_back({day, QString::number(d)});
        }
    } else {
        for (QDate m(from_.year(), from_.month(), 1); m <= to_; m = m.addMonths(1))
            if (m >= from_) out.push_back({m, en_us().toString(m, "MMM")});
    }
    return out;
}

QStringList CumulativeChart::x_labels() const {
    QStringList out;
    for (const auto& t : x_ticks()) out << t.second;
    return out;
}

QString CumulativeChart::tooltip_at(const QPoint& pos) const {
    if (points_.isEmpty()) return {};
    const QRectF plot = frame().plot;
    if (pos.x() < plot.left() - 6 || pos.x() > plot.right() + 6) return {};
    const auto pts = points();
    int best = 0;
    for (int i = 1; i < pts.size(); ++i)
        if (std::abs(pts[i].x() - pos.x()) < std::abs(pts[best].x() - pos.x())) best = i;
    const auto& p = points_[best];
    return QString("%1\nDay %2 (%3)\nTotal %4")
        .arg(en_us().toString(p.date, "ddd d MMM yyyy"), money(p.day), plural(p.trades, "trade", "trades"), money(p.total));
}

void CumulativeChart::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (points_.isEmpty()) return paint_empty(p);
    const QRectF plot = frame().plot;
    const QFont sf = small_font();
    const QFontMetricsF fm(sf);
    p.setFont(sf);
    // The grid and the money labels.
    for (double t : axis_.ticks) {
        const double y = axis_.map(t, plot.bottom(), plot.top());
        p.setPen(QPen(faded(style_.muted, 0.25), 1));
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        p.setPen(style_.muted);
        p.drawText(QRectF(0, y - fm.height() / 2, plot.left() - 6, fm.height()), Qt::AlignRight | Qt::AlignVCenter, money_short(t));
    }
    // The date ticks, skipping a label that would overlap the one before.
    double last_right = -1e9;
    for (const auto& [day, label] : x_ticks()) {
        const double x = x_of(day, plot);
        p.setPen(QPen(faded(style_.muted, 0.5), 1));
        p.drawLine(QPointF(x, plot.bottom()), QPointF(x, plot.bottom() + 3));
        const double w = fm.horizontalAdvance(label);
        // Centred on its tick, kept inside the plot's width (clear of the money labels on the left).
        const double left = std::clamp(x - w / 2, plot.left(), std::max(plot.left(), plot.right() - w));
        if (left < last_right + 4) continue;  // 4 px: wider would drop "Feb" beside a "Jan" kept inside the plot
        p.setPen(style_.muted);
        p.drawText(QRectF(left - 2, plot.bottom() + 4, w + 4, fm.height()), Qt::AlignCenter, label);
        last_right = left + w;
    }
    // The line from 0 at the range's start, and the area to zero: up above it, down below.
    const double zy = axis_.map(0, plot.bottom(), plot.top());
    const auto pts = points();
    QPainterPath line(origin());
    for (const auto& pt : pts) line.lineTo(pt);
    QPainterPath area = line;
    area.lineTo(pts.back().x(), zy);
    area.closeSubpath();
    const QRectF above(plot.left(), plot.top() - 2, plot.width() + 2, zy - plot.top() + 2);
    const QRectF below(plot.left(), zy, plot.width() + 2, plot.bottom() - zy + 2);
    for (const auto& [clip, colour, tint] :
         {std::tuple{above, style_.up, style_.tint(1)}, std::tuple{below, style_.down, style_.tint(-1)}}) {
        p.save();
        p.setClipRect(clip);
        p.fillPath(area, tint);
        p.setPen(QPen(colour, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(line);
        p.restore();
    }
    if (pts.size() <= 40) {  // a dot per day, in its total's colour (unclipped: one at zero is whole)
        p.setPen(Qt::NoPen);
        for (int i = 0; i < pts.size(); ++i) {
            p.setBrush(style_.color(points_[i].total));
            p.drawEllipse(pts[i], 2.5, 2.5);
        }
    }
    // The zero line, emphasised.
    p.setPen(QPen(faded(style_.text, 0.7), 1.5));
    p.drawLine(QPointF(plot.left(), zy), QPointF(plot.right(), zy));
}

// ================================================================ calls vs puts
CallsPutsChart::CallsPutsChart(QWidget* parent) : PnlChart(parent) {
    setObjectName("calls_puts_chart");
    setAccessibleName("Calls vs puts P&L and win rate chart");
    empty_ = "No option trades";
}

void CallsPutsChart::set_data(const trades::CallsPuts& cp, bool options_shown) {
    cp_ = cp;
    shown_ = options_shown && (cp.calls.trades > 0 || cp.puts.trades > 0);
    axis_ = nice_axis(std::min(cp.calls.net, cp.puts.net), std::max(cp.calls.net, cp.puts.net), 3, 1.0);
    empty_ = shown_ ? QString() : QString("No option trades");
    setAccessibleDescription(shown_ ? QString("%1: %2, %3. %4: %5, %6.")
                                          .arg(caption(0), pnl_label(0), rate_label(0), caption(1), pnl_label(1), rate_label(1))
                                    : empty_);
    update();
}

QString CallsPutsChart::pnl_label(int right) const { return money_short(row(right).net); }
QString CallsPutsChart::rate_label(int right) const { return win_text(row(right).win_rate); }
QString CallsPutsChart::caption(int right) const {
    const auto& r = row(right);
    QString t = QString(right == 0 ? "Calls" : "Puts") + QString::fromUtf8(" · ") + plural(r.trades, "trade", "trades");
    if (r.contracts > 0) t += QString::fromUtf8(" · ") + quantity(r.contracts, 0);
    return t;
}

CallsPutsChart::Layout CallsPutsChart::layout() const {
    Layout l;
    const QFontMetricsF fm(small_font());
    const double lw = std::max(fm.horizontalAdvance("+$000.0K"), std::max(fm.horizontalAdvance(pnl_label(0)), fm.horizontalAdvance(pnl_label(1)))) + 6;
    const double rw = fm.horizontalAdvance("100% win") + 8;
    l.left = 6 + lw;
    l.right = std::max(l.left + 20, width() - 6.0 - std::max(lw, rw));
    l.zero_x = axis_.map(0, l.left, l.right);
    const double block_h = (height() - 8) / 2.0;
    const double cap_h = fm.height() + 2;
    const double bar_h = std::clamp((block_h - cap_h - 12) / 2, 6.0, 22.0);
    for (int i = 0; i < 2; ++i) {
        const double top = 4 + i * block_h;
        l.block[i] = QRectF(0, top, width(), block_h);
        const double y1 = top + 4, y2 = y1 + bar_h + 4;
        const double x = axis_.map(row(i).net, l.left, l.right);
        l.pnl[i] = QRectF(QPointF(std::min(x, l.zero_x), y1), QPointF(std::max(x, l.zero_x), y1 + bar_h));
        const double rate = row(i).win_rate.value_or(0);
        l.rate[i] = QRectF(l.left, y2, (l.right - l.left) * rate, bar_h);
        l.caption[i] = QRectF(l.left, y2 + bar_h + 2, width() - l.left - 6, cap_h);
    }
    return l;
}

QRectF CallsPutsChart::pnl_bar(int right) const { return shown_ ? layout().pnl[right] : QRectF(); }
QRectF CallsPutsChart::rate_bar(int right) const { return shown_ ? layout().rate[right] : QRectF(); }
double CallsPutsChart::zero_x() const { return layout().zero_x; }

QString CallsPutsChart::tooltip_at(const QPoint& pos) const {
    if (!shown_) return {};
    const Layout l = layout();
    for (int i = 0; i < 2; ++i) {
        if (!l.block[i].contains(pos)) continue;
        const auto& r = row(i);
        return QString("%1\nNet %2\n%3 (%4W / %5L)").arg(caption(i), money(r.net), rate_label(i)).arg(r.wins).arg(r.losses);
    }
    return {};
}

void CallsPutsChart::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!shown_) return paint_empty(p);
    const Layout l = layout();
    const QFont sf = small_font();
    const QFontMetricsF fm(sf);
    p.setFont(sf);
    for (int i = 0; i < 2; ++i) {
        const auto& r = row(i);
        // The P&L bar from zero, its label beyond its end.
        const QColor c = style_.color(r.net);
        p.fillRect(l.pnl[i], c);
        const QString pl = pnl_label(i);
        const double w = fm.horizontalAdvance(pl);
        const bool left = r.net < 0;
        QRectF lr(left ? l.pnl[i].left() - w - 4 : l.pnl[i].right() + 4, l.pnl[i].top(), w, l.pnl[i].height());
        p.setPen(c);
        p.drawText(lr, Qt::AlignVCenter | (left ? Qt::AlignRight : Qt::AlignLeft), pl);
        // The win-rate bar on 0–100%, over a faint full-width track.
        p.fillRect(QRectF(l.left, l.rate[i].top(), l.right - l.left, l.rate[i].height()), faded(style_.muted, 0.12));
        p.fillRect(l.rate[i], style_.highlight);
        p.setPen(style_.text);
        const QRectF rr(l.right + 4, l.rate[i].top(), width() - l.right - 4, l.rate[i].height());
        p.drawText(rr, Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(rate_label(i), Qt::ElideRight, rr.width()));
        p.setPen(style_.muted);
        p.drawText(l.caption[i], Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(caption(i), Qt::ElideRight, l.caption[i].width()));
    }
    // The P&L scale's zero.
    p.setPen(QPen(faded(style_.text, 0.7), 1.5));
    p.drawLine(QPointF(l.zero_x, l.pnl[0].top() - 2), QPointF(l.zero_x, l.pnl[0].bottom() + 2));
    p.drawLine(QPointF(l.zero_x, l.pnl[1].top() - 2), QPointF(l.zero_x, l.pnl[1].bottom() + 2));
}

// ================================================================ by ticker
TickerChart::TickerChart(QWidget* parent) : PnlChart(parent) {
    setObjectName("ticker_chart");
    setAccessibleName("Win rate and P&L by ticker chart");
    empty_ = "No closed trades";
}

void TickerChart::set_data(QVector<trades::TickerRow> rows, const QString& selected) {
    rows_ = std::move(rows);
    selected_ = selected;
    // A chosen ticker ranked below the shown rows takes the last shown row's place.
    const int at = [&] {
        for (int i = 0; i < rows_.size(); ++i)
            if (rows_[i].underlying == selected_) return i;
        return -1;
    }();
    if (at >= kMaxRows) std::rotate(rows_.begin() + kMaxRows - 1, rows_.begin() + at, rows_.begin() + at + 1);
    double lo = 0, hi = 0;
    for (int i = 0; i < shown(); ++i) {
        lo = std::min(lo, rows_[i].net);
        hi = std::max(hi, rows_[i].net);
    }
    axis_ = nice_axis(lo, hi, 3, 1.0);
    empty_ = rows_.isEmpty() ? QString("No closed trades") : QString();
    QStringList desc;
    for (int i = 0; i < shown(); ++i) desc << QString("%1 %2, %3").arg(rows_[i].underlying, money(rows_[i].net), detail(i));
    if (!more_text().isEmpty()) desc << more_text();
    setAccessibleDescription(rows_.isEmpty() ? empty_ : desc.join("; "));
    updateGeometry();
    update();
}

QSize TickerChart::sizeHint() const {
    const QFontMetrics fm(font());
    const int rows = std::max(1, shown() + (more_text().isEmpty() ? 0 : 1));
    return {360, rows * std::max(22, fm.height() + 8) + 8};
}

QStringList TickerChart::labels() const {
    QStringList out;
    for (int i = 0; i < shown(); ++i) out << rows_[i].underlying;
    return out;
}

QString TickerChart::more_text() const {
    const int more = rows_.size() - shown();
    return more > 0 ? QString("+%1 more").arg(more) : QString();
}

QString TickerChart::detail(int i) const {
    const auto& r = rows_[i];
    const QString q = quantity(r.contracts, r.shares);
    return win_text(r.win_rate) + (q.isEmpty() ? QString() : QString::fromUtf8(" · ") + q);
}

int TickerChart::selected_row() const {
    for (int i = 0; i < shown(); ++i)
        if (!selected_.isEmpty() && rows_[i].underlying == selected_) return i;
    return -1;
}

TickerChart::Layout TickerChart::layout() const {
    Layout l;
    const QFontMetricsF fm(font()), sm(small_font());
    l.row_h = std::max(22.0, fm.height() + 8);
    l.top = 4;
    QFont bold = font();
    bold.setBold(true);
    const QFontMetricsF fb(bold);
    l.label_w = 48;
    for (int i = 0; i < shown(); ++i) l.label_w = std::max(l.label_w, fb.horizontalAdvance(rows_[i].underlying) + 12);
    for (int i = 0; i < shown(); ++i) l.detail_w = std::max(l.detail_w, sm.horizontalAdvance(detail(i)) + 12);
    // A bar's value goes beyond its end: room on the left only with a loss shown, on the right only with a gain.
    bool any_loss = false, any_gain = false;
    double vw_loss = 0, vw_gain = 0;
    for (int i = 0; i < shown(); ++i) {
        const double w = sm.horizontalAdvance(money_short(rows_[i].net)) + 6;
        (rows_[i].net < 0 ? any_loss : any_gain) = true;
        (rows_[i].net < 0 ? vw_loss : vw_gain) = std::max(rows_[i].net < 0 ? vw_loss : vw_gain, w);
    }
    l.left = l.label_w + (any_loss ? vw_loss : 0);
    // The bars get at least 40% of the width; the detail column (elided) takes what is left, up to its widest text.
    const double bars_min = width() * 0.4;
    l.detail_w = std::clamp(width() - l.left - (any_gain ? vw_gain : 0) - bars_min, 0.0, l.detail_w);
    l.right = std::max(l.left + 20, width() - l.detail_w - (any_gain ? vw_gain : 0));
    l.zero_x = axis_.map(0, l.left, l.right);
    return l;
}

QVector<QRectF> TickerChart::bars() const {
    const Layout l = layout();
    QVector<QRectF> out;
    for (int i = 0; i < shown(); ++i) {
        const double x = axis_.map(rows_[i].net, l.left, l.right);
        const double y = l.top + i * l.row_h + l.row_h * 0.2;
        out.push_back(QRectF(QPointF(std::min(x, l.zero_x), y), QPointF(std::max(x, l.zero_x), y + l.row_h * 0.6)));
    }
    return out;
}

double TickerChart::zero_x() const { return layout().zero_x; }

QString TickerChart::tooltip_at(const QPoint& pos) const {
    if (rows_.isEmpty()) return {};
    const Layout l = layout();
    const int i = int((pos.y() - l.top) / l.row_h);
    if (pos.y() < l.top || i < 0) return {};
    if (i < shown()) {
        const auto& r = rows_[i];
        return QString("%1: %2\n%3 (%4W / %5L)\n%6")
            .arg(r.underlying, money(r.net), plural(r.trades, "trade", "trades"))
            .arg(r.wins)
            .arg(r.losses)
            .arg(detail(i));
    }
    if (i == shown() && !more_text().isEmpty()) {
        QStringList rest;
        for (int k = shown(); k < rows_.size() && rest.size() < 15; ++k) rest << rows_[k].underlying + " " + money(rows_[k].net);
        if (const int left = int(rows_.size()) - shown() - int(rest.size()); left > 0) rest << QString::fromUtf8("… and %1 more").arg(left);
        return rest.join("\n");
    }
    return {};
}

void TickerChart::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (rows_.isEmpty()) return paint_empty(p);
    const Layout l = layout();
    const auto rects = bars();
    const QFont sf = small_font();
    const QFontMetricsF sm(sf);
    QFont bold = font();
    bold.setBold(true);
    const int sel = selected_row();
    for (int i = 0; i < shown(); ++i) {
        const auto& r = rows_[i];
        const QRectF band(0, l.top + i * l.row_h, width(), l.row_h);
        if (i == sel) {
            p.setPen(Qt::NoPen);
            p.setBrush(faded(style_.highlight, 0.18));
            p.drawRoundedRect(band.adjusted(1, 1, -1, -1), 3, 3);
        }
        p.setFont(i == sel ? bold : font());
        p.setPen(style_.text);
        p.drawText(QRectF(6, band.top(), l.label_w - 6, band.height()), Qt::AlignLeft | Qt::AlignVCenter, r.underlying);
        const QColor c = style_.color(r.net);
        p.fillRect(rects[i], c);
        p.setFont(sf);
        const QString v = money_short(r.net);
        const double w = sm.horizontalAdvance(v);
        const bool left = r.net < 0;
        p.setPen(c);
        p.drawText(QRectF(left ? rects[i].left() - w - 4 : rects[i].right() + 4, band.top(), w, band.height()),
                   Qt::AlignVCenter | (left ? Qt::AlignRight : Qt::AlignLeft), v);
        p.setPen(style_.muted);
        if (l.detail_w > 12)
            p.drawText(QRectF(width() - l.detail_w, band.top(), l.detail_w - 6, band.height()), Qt::AlignRight | Qt::AlignVCenter,
                       sm.elidedText(detail(i), Qt::ElideRight, l.detail_w - 6));
    }
    if (!more_text().isEmpty()) {
        p.setFont(sf);
        p.setPen(style_.muted);
        p.drawText(QRectF(6, l.top + shown() * l.row_h, width() - 12, l.row_h), Qt::AlignLeft | Qt::AlignVCenter, more_text());
    }
    p.setPen(QPen(faded(style_.text, 0.7), 1.5));
    p.drawLine(QPointF(l.zero_x, l.top), QPointF(l.zero_x, l.top + shown() * l.row_h));
}

}  // namespace swa::ui
