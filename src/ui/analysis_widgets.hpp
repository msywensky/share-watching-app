// SPDX-License-Identifier: Apache-2.0
// swa_ui: the pieces of the watchlist's Analysis tab, painted from the texts of analysis_text.hpp. A new text only repaints
// its row: no label to lay out again with every price. Nothing here widens the watchlist: what doesn't fit is shortened.
#pragma once

#include <QWidget>

#include "ui/analysis_text.hpp"

namespace swa::ui {

// The six timeframes, each with its arrow on a tint of its colour.
class TrendStrip : public QWidget {
    Q_OBJECT
public:
    explicit TrendStrip(QWidget* parent = nullptr);
    void set_cells(const QVector<TrendCell>& cells);
    const QVector<TrendCell>& cells() const { return cells_; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return {0, sizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent* e) override;
    bool event(QEvent* e) override;  // the tooltip of the cell under the pointer

private:
    QRect cell(int i) const;
    QVector<TrendCell> cells_;
};

// A name at the left; a mark, the value and a dimmed note at the right; under them a bar when the reading has a share.
class ReadingRow : public QWidget {
    Q_OBJECT
public:
    explicit ReadingRow(bool with_bar = false, QWidget* parent = nullptr);
    void set(const ReadingText& t);
    const ReadingText& text() const { return text_; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return {0, sizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent* e) override;

private:
    bool with_bar_;
    ReadingText text_;
};

// The key levels, highest first, with the price between two lines among them.
class LevelsTable : public QWidget {
    Q_OBJECT
public:
    explicit LevelsTable(QWidget* parent = nullptr);
    void set(const QVector<LevelText>& rows, bool narrow);  // narrow: without the points
    const QVector<LevelText>& rows() const { return rows_; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return {0, sizeHint().height()}; }

protected:
    void paintEvent(QPaintEvent* e) override;

private:
    int row_height() const;
    QVector<LevelText> rows_;
    bool narrow_{false};
};

}  // namespace swa::ui
