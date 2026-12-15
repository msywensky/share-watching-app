// SPDX-License-Identifier: Apache-2.0
// swa_ui: the trade history's charts (docs/trade-history-plan.md, "Charts", H7), drawn with QPainter (no Qt Charts):
// the cumulative P&L curve, calls vs puts, and P&L by ticker. They share one axis helper (1-2-5 ticks that include zero,
// compact money labels) and the page's PnlStyle. Each widget exposes its geometry and its tooltip text for tests, and
// gives a text summary as its accessible description.
#pragma once

#include <QDate>
#include <QRectF>
#include <QVector>
#include <QWidget>

#include <algorithm>

#include "trades/round_trips.hpp"
#include "ui/pnl_style.hpp"

namespace swa::ui {

// Ticks of 1, 2 or 5 times a power of ten covering [lo, hi] and zero, at most `max_ticks` of them where the range allows,
// and `min_step` apart at least (money axes use $1, so a range of cents doesn't repeat "+$1" labels).
struct NiceAxis {
    double lo{0}, hi{1}, step{1};
    QVector<double> ticks;
    // The value's position from `from` (lo) to `to` (hi) in pixels.
    double map(double v, double from, double to) const { return hi > lo ? from + (v - lo) / (hi - lo) * (to - from) : from; }
};
NiceAxis nice_axis(double lo, double hi, int max_ticks = 6, double min_step = 0);

// Common to the three charts: the style, the "nothing to show" text, hover tooltips.
class PnlChart : public QWidget {
    Q_OBJECT
public:
    explicit PnlChart(QWidget* parent = nullptr);
    void set_style(const PnlStyle& s);
    const PnlStyle& style() const { return style_; }
    // What the tooltip shows at a point of the widget (empty: none).
    virtual QString tooltip_at(const QPoint& p) const = 0;
    // The text drawn when there is nothing to chart (empty while there is).
    QString empty_text() const { return empty_; }

protected:
    bool event(QEvent* e) override;
    void paint_empty(QPainter& p) const;
    QFont small_font() const;
    PnlStyle style_;
    QString empty_;
};

// Cumulative P&L (D11): straight segments from 0 at the range's start, the area to zero tinted up above it and down
// below, the zero line emphasised. Month ticks over a year; day ticks over a chosen month.
class CumulativeChart : public PnlChart {
    Q_OBJECT
public:
    explicit CumulativeChart(QWidget* parent = nullptr);
    // The points, and the range they lie in: a year (`month` false) or one month.
    void set_data(QVector<trades::CurvePoint> points, const QDate& from, const QDate& to, bool month);
    const QVector<trades::CurvePoint>& series() const { return points_; }
    // Geometry, in widget coordinates, for the current size.
    QPointF origin() const;            // the range's start at 0
    QVector<QPointF> points() const;   // one per series point
    double zero_y() const;
    QStringList x_labels() const;      // "Jan", "Feb", … or "1", "5", "10", …
    QVector<double> y_ticks() const { return axis_.ticks; }
    QString tooltip_at(const QPoint& p) const override;
    QSize sizeHint() const override { return {360, 220}; }
    QSize minimumSizeHint() const override { return {160, 120}; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    struct Frame {
        QRectF plot;
    };
    Frame frame() const;
    double x_of(const QDate& d, const QRectF& plot) const;
    QVector<QPair<QDate, QString>> x_ticks() const;

    QVector<trades::CurvePoint> points_;
    QDate from_, to_;
    bool month_{false};
    NiceAxis axis_;
};

// Calls vs puts: for each right a P&L bar on a $ scale and a win-rate bar on 0–100%, each labelled, and a caption
// ("Calls · 114 trades · 1,420 contracts"). "No option trades" for Stocks or a selection without options (D13).
class CallsPutsChart : public PnlChart {
    Q_OBJECT
public:
    explicit CallsPutsChart(QWidget* parent = nullptr);
    void set_data(const trades::CallsPuts& cp, bool options_shown);
    // 0: calls, 1: puts. Empty rects with no data.
    QRectF pnl_bar(int right) const;
    QRectF rate_bar(int right) const;
    double zero_x() const;
    QString pnl_label(int right) const;   // "+$26.4K"
    QString rate_label(int right) const;  // "71% win"
    QString caption(int right) const;     // "Calls · 114 trades · 1,420 contracts"
    QString tooltip_at(const QPoint& p) const override;
    QSize sizeHint() const override { return {360, 190}; }
    QSize minimumSizeHint() const override { return {160, 150}; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    struct Layout {
        QRectF block[2], pnl[2], rate[2], caption[2];
        double zero_x{0}, left{0}, right{0};
    };
    Layout layout() const;
    const trades::RightRow& row(int right) const { return right == 0 ? cp_.calls : cp_.puts; }

    trades::CallsPuts cp_;
    bool shown_{false};
    NiceAxis axis_;
};

// Win rate and P&L by ticker: rows ranked by net, bars from a zero line (a loss goes left, in the down colour), "72% win ·
// 860 contracts" on the right. At most kMaxRows rows, then "+N more" with the rest in its tooltip. A chosen ticker is
// highlighted, not shown alone.
class TickerChart : public PnlChart {
    Q_OBJECT
public:
    static constexpr int kMaxRows = 8;
    explicit TickerChart(QWidget* parent = nullptr);
    void set_data(QVector<trades::TickerRow> rows, const QString& selected);
    QStringList labels() const;  // the shown rows' tickers, in order
    QVector<QRectF> bars() const;
    double zero_x() const;
    QString more_text() const;  // "+3 more", or empty
    QString detail(int row) const;  // "72% win · 860 contracts"
    int selected_row() const;       // -1: none shown
    QString tooltip_at(const QPoint& p) const override;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return {160, 60}; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    struct Layout {
        double label_w{0}, detail_w{0}, row_h{0}, top{0}, left{0}, right{0}, zero_x{0};
    };
    Layout layout() const;
    int shown() const { return std::min<int>(rows_.size(), kMaxRows); }

    QVector<trades::TickerRow> rows_;
    QString selected_;
    NiceAxis axis_;
};

}  // namespace swa::ui
