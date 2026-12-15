// SPDX-License-Identifier: Apache-2.0
// swa_ui: a layout that wraps its widgets onto further rows (height for width).
#pragma once

#include <QLayout>
#include <QList>
#include <QVector>

#include <algorithm>

namespace swa::ui {

// Lays its widgets out left to right and wraps onto further rows when the space is narrow. Its minimum width is its
// widest widget, so a row of controls never holds its window wide: a chart window's toolbar (no scroll bar to hide the
// price axis) and the Trade history page's filter bar.
class FlowLayout : public QLayout {
public:
    FlowLayout(QWidget* parent, int spacing) : QLayout(parent), gap_(spacing) {}
    ~FlowLayout() override {
        while (QLayoutItem* i = takeAt(0)) delete i;
    }
    void addItem(QLayoutItem* i) override { items_.push_back(i); }
    int count() const override { return int(items_.size()); }
    QLayoutItem* itemAt(int i) const override { return items_.value(i); }
    QLayoutItem* takeAt(int i) override { return i >= 0 && i < items_.size() ? items_.takeAt(i) : nullptr; }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override { return arrange(QRect(0, 0, w, 0), false); }
    void setGeometry(const QRect& r) override {
        QLayout::setGeometry(r);
        arrange(r, true);
    }
    QSize sizeHint() const override {  // everything on one row
        int w = 0, h = 0;
        for (auto* i : items_) {
            if (i->isEmpty()) continue;
            w += i->sizeHint().width() + gap_;
            h = std::max(h, i->sizeHint().height());
        }
        const QMargins m = contentsMargins();
        return {w + m.left() + m.right(), h + m.top() + m.bottom()};
    }
    QSize minimumSize() const override {  // the widest single widget
        QSize s;
        for (auto* i : items_)
            if (!i->isEmpty()) s = s.expandedTo(i->minimumSize());
        const QMargins m = contentsMargins();
        return s + QSize(m.left() + m.right(), m.top() + m.bottom());
    }

private:
    int arrange(const QRect& r, bool apply) const {
        const QMargins m = contentsMargins();
        const QRect a = r.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
        int y = a.y();
        QVector<QPair<QLayoutItem*, QSize>> row;
        int row_w = 0, row_h = 0;
        auto flush = [&] {
            int x = a.x();
            for (const auto& [item, s] : row) {
                if (apply) item->setGeometry(QRect(QPoint(x, y + (row_h - s.height()) / 2), s));
                x += s.width() + gap_;
            }
            if (!row.isEmpty()) y += row_h + gap_;
            row.clear();
            row_w = row_h = 0;
        };
        for (auto* i : items_) {
            if (i->isEmpty()) continue;
            QSize s = i->sizeHint();
            s.setWidth(std::min(s.width(), std::max(1, a.width())));
            if (!row.isEmpty() && row_w + s.width() > a.width()) flush();
            row.push_back({i, s});
            row_w += s.width() + gap_;
            row_h = std::max(row_h, s.height());
        }
        flush();
        return y - gap_ - r.y() + m.bottom();
    }

    QList<QLayoutItem*> items_;
    int gap_;
};

}  // namespace swa::ui
