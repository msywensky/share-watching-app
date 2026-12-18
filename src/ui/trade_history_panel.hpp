// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Trade history page (docs/trade-history-plan.md, "The page"). The main window shows it instead of the dock
// workspace (View → Trade history, Ctrl+2). Everything comes from trades::TradeHistoryService (AppContext::trade_history),
// which reads the journal only while the page is shown. One account at a time (D2); the timeframe, month, ticker and kind
// filters apply to everything on the page.
#pragma once

#include <QAbstractTableModel>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QWidget>

#include <functional>
#include <optional>

#include "trades/round_trips.hpp"
#include "trades/trade_history.hpp"
#include "ui/app_context.hpp"
#include "ui/pnl_style.hpp"

class QAction;
class QButtonGroup;
class QComboBox;
class QFrame;
class QLabel;
class QScrollArea;
class QSplitter;
class QTableView;
class QToolButton;
class QVBoxLayout;

namespace swa::trades {
class TradeHistoryService;
}

namespace swa::ui {

class PnlCalendar;
class CumulativeChart;
class CallsPutsChart;
class TickerChart;

// The day's trades (docs/trade-history-plan.md, "Day table"): a static model of closed trades, rebuilt when the day or
// the data changes (not a LiveTableModel: nothing here ticks).
class DayTradesModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Time, Contract, Side, Qty, EntryExit, Hold, Fees, Net, ColumnCount };
    // `to_local`: a UTC time as New York wall-clock milliseconds since the epoch.
    explicit DayTradesModel(std::function<qint64(Millis)> to_local, QObject* parent = nullptr);
    // `week`: the rows span several days, so the Time column gives each one's day.
    void set_trades(QVector<trades::Trade> list, bool week = false);
    void set_style(const PnlStyle& s);
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& idx, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;
    const trades::Trade& trade(int row) const { return rows_[row]; }
    QString cell_text(int row, int col) const;
    QString tool_tip(int row, int col) const;

private:
    QVector<trades::Trade> rows_;
    bool week_{false};
    std::function<qint64(Millis)> to_local_;
    PnlStyle style_;
};

class TradeHistoryPanel : public QWidget {
    Q_OBJECT
public:
    static constexpr int kNarrowWidth = 1100;  // below it the chart column moves under the calendar (D7)

    explicit TradeHistoryPanel(AppContext& ctx, QWidget* parent = nullptr);
    ~TradeHistoryPanel() override;

    // What every figure on the page is computed for. No account: nothing is selected (an empty page).
    trades::Selection selection() const;
    QJsonObject state() const;
    void restore(const QJsonObject& o);

    // For tests and the later phases' sections.
    QButtonGroup* timeframe_group() const { return timeframes_; }
    QComboBox* month_box() const { return month_; }
    QComboBox* account_box() const { return account_; }
    QComboBox* ticker_box() const { return ticker_; }
    QButtonGroup* kind_group() const { return kinds_; }
    QToolButton* refresh_button() const { return refresh_; }
    // Clear history (D18), beside the account box: enabled for a paper account only. Its click starts the account's
    // history from now, after `ask`; its menu's Restore cleared history removes the start.
    QToolButton* clear_button() const { return clear_; }
    QAction* restore_action() const { return restore_; }
    void clear_history();
    void restore_history();
    // Asks before Clear history; tests replace it.
    std::function<bool(const QString& title, const QString& text)> ask;
    QWidget* filter_bar() const { return filters_; }
    QLabel* message() const { return message_; }  // "Reading fills…", the empty states
    QSplitter* splitter() const { return splitter_; }
    QWidget* kpi_row() const { return kpi_row_; }
    QFrame* calendar_section() const { return calendar_box_; }
    PnlCalendar* calendar() const { return calendar_; }
    CumulativeChart* curve_chart() const { return curve_; }
    CallsPutsChart* calls_puts_chart() const { return calls_puts_; }
    TickerChart* ticker_chart() const { return tickers_; }
    QFrame* day_section() const { return day_box_; }
    QWidget* right_column() const { return right_; }
    bool day_collapsed() const { return day_collapsed_; }
    void set_day_collapsed(bool on);
    // A KPI card's label by name ("net_value", "net_win_rate", "avg_value", "drawdown_value", "options_value", ...).
    QLabel* kpi(const QString& name) const { return kpi_.value(name); }
    QLabel* completeness_badge() const { return completeness_; }
    // The day table: one day's closed trades, or one week's (Monday to Friday). It starts on the latest day with trades
    // in the calendar's month; the calendar (H6) chooses others.
    void show_day(const QDate& day);
    void show_week(const QDate& monday);
    QDate day() const { return day_from_; }
    bool showing_week() const { return week_; }
    DayTradesModel* day_model() const { return day_model_; }
    QTableView* day_view() const { return day_view_; }
    QToolButton* day_header() const { return day_header_; }
    // The month the calendar shows (D10): the chosen month; with Whole year, the one Prev and Next moved to, else the latest
    // with trades, else the timeframe's last. {0, 0} before the first read.
    QPair<int, int> calendar_month() const { return {cal_year_, cal_month_}; }

Q_SIGNALS:
    void selection_changed();
    void state_changed();  // something saved with the workspace changed

protected:
    void changeEvent(QEvent* e) override;
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    // A titled box for one section of the page.
    static QFrame* section(const QString& title, const QString& object_name, QVBoxLayout** body);
    void on_service_changed();
    void fill_timeframes();
    void fill_months();
    void fill_accounts();
    void fill_tickers();
    void update_message();
    void apply_orientation();
    void emit_changed();
    void apply_style();
    // Everything the page shows for the selection: the cards, the completeness badge, the calendar's month and the day table.
    void refresh_sections();
    void refresh_cards(const trades::Summary& sum, trades::KindFilter kind);
    void refresh_completeness();
    void refresh_clear();  // Clear history's visibility, its tooltip and Restore
    // The selected account as the service lists it; nullopt when none is selected.
    std::optional<trades::Account> selected_account() const;
    // The selected account's history start (D18), when it is a paper account that has one.
    std::optional<Millis> selected_start() const;
    QString time_label(Millis t) const;  // "18 Dec 2026 14:30", New York
    void refresh_day();
    void refresh_calendar(const trades::Selection& s);
    void refresh_charts(const trades::Selection& s, const trades::TradeHistoryService::Results& res);
    // Prev (-1) or Next (+1) on the calendar: with a month chosen, the month box moves; with Whole year, only the calendar.
    void step_month(int delta);
    QVector<int> timeframe_months() const;  // the checked timeframe's months, through the date a fill made now lands on
    QFrame* card(const QString& name, const QString& title, const QStringList& lines);
    void place_cards(int columns);  // five in a row, or a grid of three columns when narrow
    qint64 to_local(Millis t) const;
    QFont value_font() const;  // a KPI card's figure: the page's font, larger and bold

    AppContext& ctx_;
    trades::TradeHistoryService* svc_{nullptr};
    trades::TradeHistoryService::Lease lease_;  // held while the page is shown
    QButtonGroup* timeframes_{nullptr};
    QWidget* filters_{nullptr};  // the filters, in a flow layout
    QWidget* timeframe_bar_{nullptr};
    QComboBox* month_{nullptr};
    QComboBox* account_{nullptr};
    QComboBox* ticker_{nullptr};
    QButtonGroup* kinds_{nullptr};
    QLabel* completeness_{nullptr};
    QToolButton* refresh_{nullptr};
    QToolButton* clear_{nullptr};
    QAction* restore_{nullptr};
    QLabel* message_{nullptr};
    QScrollArea* scroll_{nullptr};
    QWidget* kpi_row_{nullptr};
    QSplitter* splitter_{nullptr};
    QWidget* left_{nullptr};
    QWidget* right_{nullptr};
    QFrame* calendar_box_{nullptr};
    QFrame* day_box_{nullptr};
    QToolButton* day_header_{nullptr};
    QWidget* day_body_{nullptr};
    bool day_collapsed_{false};
    QHash<QString, QLabel*> kpi_;
    QList<QFrame*> cards_;
    int placed_columns_{0};
    DayTradesModel* day_model_{nullptr};
    QTableView* day_view_{nullptr};
    QLabel* day_empty_{nullptr};
    QDate day_from_, day_to_;  // the day table's range: one day, or Monday to Friday
    bool week_{false};
    QDate week_of_;  // the week's Monday (the range may start later: the month's first day)
    bool day_chosen_{false};  // chosen on the calendar: kept while the data changes
    int cal_year_{0}, cal_month_{0};
    int cal_override_{0};  // with Whole year, the month Prev and Next moved the calendar to (0: none); reset by a new selection
    PnlCalendar* calendar_{nullptr};
    CumulativeChart* curve_{nullptr};
    CallsPutsChart* calls_puts_{nullptr};
    TickerChart* tickers_{nullptr};
    PnlStyle style_;
    QList<int> wide_sizes_;  // the splitter's sizes side by side (saved); unused while narrow
    // What a restore asked for, applied as the lists fill (the service may not have read yet).
    QString wanted_timeframe_, wanted_account_, wanted_ticker_;
    int wanted_month_{0};
    int building_{0};  // > 0 while the boxes are refilled: their signals don't count as choices
};

}  // namespace swa::ui
