// SPDX-License-Identifier: Apache-2.0
// swa_ui: the trade history's P&L calendar (docs/trade-history-plan.md, H6): one month as Monday-to-Friday weeks with a
// weekly total, built from trades::month_grid. A QTableView over a model, so it has keyboard navigation and accessible
// cells; a delegate paints each cell (day number, net, trade count, tint, holiday, the selection ring).
#pragma once

#include <QAbstractTableModel>
#include <QDate>
#include <QStyledItemDelegate>
#include <QWidget>

#include "trades/round_trips.hpp"
#include "ui/pnl_style.hpp"

class QLabel;
class QTableView;
class QToolButton;

namespace swa::ui {

class PnlCalendarModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Role {
        DateRole = Qt::UserRole + 1,  // a day's date; a weekly total's Monday
        NetRole,                      // double
        TradesRole,                   // int
        InMonthRole,                  // bool: a day of the grid's month (a weekly total: true)
        HolidayRole,                  // QString: the closure's name, empty on a trading day
        WeekRole,                     // bool: the weekly total column
        SelectedRole,                 // bool: the day, or the week, the day table lists
    };
    static constexpr int kWeekColumn = 5;
    static constexpr int kColumns = 6;

    using QAbstractTableModel::QAbstractTableModel;
    void set_grid(trades::MonthGrid g);
    const trades::MonthGrid& grid() const { return grid_; }
    // The day table's range: one day, or a week (Monday to Friday) shown on its weekly total.
    void set_selection(const QDate& from, const QDate& to, bool week);
    void set_style(const PnlStyle& s);
    const PnlStyle& style() const { return style_; }
    // A day's cell; invalid for a date outside the grid.
    QModelIndex index_of(const QDate& day) const;

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& idx, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;
    Qt::ItemFlags flags(const QModelIndex& idx) const override;

private:
    trades::MonthGrid grid_;
    QDate sel_from_, sel_to_;
    bool sel_week_{false};
    PnlStyle style_;
};

class PnlCalendarDelegate : public QStyledItemDelegate {
    Q_OBJECT
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override;
    QSize sizeHint(const QStyleOptionViewItem& opt, const QModelIndex& idx) const override;
};

class PnlCalendar : public QWidget {
    Q_OBJECT
public:
    explicit PnlCalendar(QWidget* parent = nullptr);
    // The month to show, and whether Prev and Next may move (D10: not before January, not after the timeframe's last month).
    void set_month(trades::MonthGrid g, bool can_prev, bool can_next);
    void set_selection(const QDate& from, const QDate& to, bool week);
    void set_style(const PnlStyle& s);

    PnlCalendarModel* model() const { return model_; }
    QTableView* view() const { return view_; }
    QLabel* title() const { return title_; }
    QLabel* summary() const { return summary_; }
    QToolButton* prev_button() const { return prev_; }
    QToolButton* next_button() const { return next_; }
    // "October 2026 summary: Net P&L +$852.45 | 2 green days / 1 red day | Win ratio 66.7%".
    static QString summary_text(const trades::MonthGrid& g);
    // What a click on a cell does (also for a key press on it): a day with a date in the month, or a weekly total.
    void activate(const QModelIndex& idx);

Q_SIGNALS:
    void prev_requested();
    void next_requested();
    void day_clicked(const QDate& day);
    void week_clicked(const QDate& monday);

protected:
    bool eventFilter(QObject* obj, QEvent* e) override;
    void changeEvent(QEvent* e) override;

private:
    void update_summary();

    PnlCalendarModel* model_{nullptr};
    QTableView* view_{nullptr};
    QLabel* title_{nullptr};
    QLabel* month_{nullptr};
    QLabel* summary_{nullptr};
    QToolButton* prev_{nullptr};
    QToolButton* next_{nullptr};
};

}  // namespace swa::ui
