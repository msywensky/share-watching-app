// SPDX-License-Identifier: Apache-2.0
#include "ui/analysis_widgets.hpp"

#include <QHelpEvent>
#include <QPainter>
#include <QToolTip>

#include <algorithm>

#include "ui/pnl_style.hpp"

namespace swa::ui {

namespace {
constexpr int kGap = 8;    // between a row's name and its value, and between columns
constexpr int kPad = 2;    // above and below a row's text
constexpr int kBarHeight = 4;

QSizePolicy full_width() { return {QSizePolicy::Ignored, QSizePolicy::Fixed}; }

QFont small(const QFont& f) {
    QFont s = f;
    if (s.pointSizeF() > 0) s.setPointSizeF(s.pointSizeF() * 0.85);
    else s.setPixelSize(std::max(1, int(s.pixelSize() * 0.85)));
    return s;
}
}  // namespace

// ---------------------------------------------------------------- TrendStrip
TrendStrip::TrendStrip(QWidget* parent) : QWidget(parent) { setSizePolicy(full_width()); }

void TrendStrip::set_cells(const QVector<TrendCell>& cells) {
    if (cells == cells_) return;
    cells_ = cells;
    QStringList all;
    for (const auto& c : cells_) all << c.frame + " " + (c.dir > 0 ? "up" : c.dir < 0 ? "down" : c.mark);
    setAccessibleName("Trend: " + all.join(", "));
    update();
}

QSize TrendStrip::sizeHint() const { return {240, QFontMetrics(small(font())).height() + fontMetrics().height() + 6}; }

QRect TrendStrip::cell(int i) const {
    const int n = std::max<int>(1, int(cells_.size())), gap = 3;
    const int from = (width() + gap) * i / n, to = (width() + gap) * (i + 1) / n - gap;
    return {from, 0, to - from, height()};
}

void TrendStrip::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const auto style = PnlStyle::from(palette());
    const QFont tiny = small(font());
    const int head = QFontMetrics(tiny).height();
    for (int i = 0; i < cells_.size(); ++i) {
        const auto& c = cells_[i];
        const QRect r = cell(i);
        p.setPen(c.dir ? QPen(Qt::NoPen) : QPen(palette().color(QPalette::Mid)));
        p.setBrush(c.dir ? QBrush(style.tint(c.dir)) : palette().alternateBase());
        p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        p.setFont(tiny);
        p.setPen(style.muted);
        p.drawText(QRect(r.left(), 2, r.width(), head), Qt::AlignCenter, c.frame);
        p.setFont(font());
        p.setPen(c.dir ? style.color(c.dir) : style.muted);
        p.drawText(QRect(r.left(), 2 + head, r.width(), r.height() - head - 4), Qt::AlignCenter, c.mark);
    }
}

bool TrendStrip::event(QEvent* e) {
    if (e->type() != QEvent::ToolTip) return QWidget::event(e);
    const auto* h = static_cast<QHelpEvent*>(e);
    for (int i = 0; i < cells_.size(); ++i)
        if (cell(i).contains(h->pos()) && !cells_[i].tip.isEmpty()) {
            QToolTip::showText(h->globalPos(), cells_[i].tip, this, cell(i));
            return true;
        }
    QToolTip::hideText();
    return true;
}

// ---------------------------------------------------------------- ReadingRow
ReadingRow::ReadingRow(bool with_bar, QWidget* parent) : QWidget(parent), with_bar_(with_bar) {
    setSizePolicy(full_width());
    setFont(tabular(font()));
}

void ReadingRow::set(const ReadingText& t) {
    if (t == text_) return;
    if (t.tip != text_.tip) setToolTip(t.tip);
    text_ = t;
    setAccessibleName(QStringList{t.name, t.mark, t.value, t.note}.join(' ').simplified());
    update();
}

QSize ReadingRow::sizeHint() const { return {240, fontMetrics().height() + 2 * kPad + (with_bar_ ? kBarHeight + kPad : 0)}; }

void ReadingRow::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const auto style = PnlStyle::from(palette());
    const auto fm = fontMetrics();
    const int h = fm.height();
    p.setPen(style.muted);
    p.drawText(QRect(0, kPad, width(), h), Qt::AlignLeft | Qt::AlignVCenter, text_.name);
    int left = fm.horizontalAdvance(text_.name) + kGap, right = width();
    auto put = [&](const QString& text, const QColor& c) {  // from the right end
        if (text.isEmpty() || right <= left) return;
        const QString shown = fm.elidedText(text, Qt::ElideRight, right - left);
        const int w = fm.horizontalAdvance(shown);
        p.setPen(c);
        p.drawText(QRect(right - w, kPad, w, h), Qt::AlignLeft | Qt::AlignVCenter, shown);
        right -= w + fm.horizontalAdvance(' ');
    };
    // The note goes first when there isn't room for both.
    const int mark = text_.mark.isEmpty() ? 0 : fm.horizontalAdvance(text_.mark + ' ');
    const int value = fm.horizontalAdvance(text_.value);
    if (!text_.note.isEmpty() && mark + value + fm.horizontalAdvance(' ' + text_.note) <= right - left) put(text_.note, style.muted);
    if (mark) left += mark;
    put(text_.value, text_.ok ? style.text : style.muted);
    if (mark) {
        left -= mark;
        put(text_.mark, text_.dir ? style.color(text_.dir) : style.muted);
    }
    if (!with_bar_ || text_.share < 0) return;
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    const QRectF bar(0, h + 2 * kPad, width(), kBarHeight);
    p.setBrush(palette().color(QPalette::Mid));
    p.drawRoundedRect(bar, 2, 2);
    p.setBrush(style.highlight);
    p.drawRoundedRect(QRectF(bar.topLeft(), QSizeF(bar.width() * std::min(1.0, text_.share), bar.height())), 2, 2);
}

// ---------------------------------------------------------------- LevelsTable
LevelsTable::LevelsTable(QWidget* parent) : QWidget(parent) {
    setSizePolicy(full_width());
    setFont(tabular(font()));
}

int LevelsTable::row_height() const { return fontMetrics().height() + 2 * kPad; }

QSize LevelsTable::sizeHint() const { return {240, int(rows_.size()) * row_height()}; }

void LevelsTable::set(const QVector<LevelText>& rows, bool narrow) {
    if (rows == rows_ && narrow == narrow_) return;
    const bool resized = rows.size() != rows_.size();
    rows_ = rows;
    narrow_ = narrow;
    QStringList all;
    for (const auto& r : rows_) all << r.name + " " + r.price;
    setAccessibleName("Key levels: " + all.join(", "));
    if (resized) updateGeometry();
    update();
}

void LevelsTable::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const auto style = PnlStyle::from(palette());
    QFont bold = font();
    bold.setBold(true);
    const QFontMetrics fm = fontMetrics(), bm(bold);
    const int h = row_height();
    int percent = 0, points = 0, price = 0;
    for (const auto& r : rows_) {
        percent = std::max(percent, fm.horizontalAdvance(r.percent));
        if (!narrow_) points = std::max(points, fm.horizontalAdvance(r.points));
        price = std::max(price, (r.now ? bm : fm).horizontalAdvance(r.price));
    }
    const int percent_x = width() - percent, points_x = percent_x - (points ? points + kGap : 0), price_x = points_x - (percent ? kGap : 0) - price;
    int y = 0;
    for (const auto& r : rows_) {
        p.setFont(r.now ? bold : font());
        const auto& m = r.now ? bm : fm;
        p.setPen(style.text);
        p.drawText(QRect(0, y, std::max(0, price_x - kGap), h), Qt::AlignLeft | Qt::AlignVCenter, m.elidedText(r.name, Qt::ElideRight, price_x - kGap));
        p.drawText(QRect(price_x, y, price, h), Qt::AlignRight | Qt::AlignVCenter, r.price);
        p.setPen(style.muted);
        if (!narrow_) p.drawText(QRect(points_x, y, points, h), Qt::AlignRight | Qt::AlignVCenter, r.points);
        p.drawText(QRect(percent_x, y, percent, h), Qt::AlignRight | Qt::AlignVCenter, r.percent);
        if (r.now) {
            p.setPen(style.highlight);
            p.drawLine(0, y, width(), y);
            p.drawLine(0, y + h - 1, width(), y + h - 1);
        }
        y += h;
    }
}

}  // namespace swa::ui
