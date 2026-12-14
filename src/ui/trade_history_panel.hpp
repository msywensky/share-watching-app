// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Trade history page (docs/trade-history-plan.md, "The page"). The main window shows it instead of the dock
// workspace (View → Trade history, Ctrl+2). Everything comes from trades::TradeHistoryService (AppContext::trade_history),
// which reads the journal only while the page is shown. One account at a time (D2); the timeframe, month, ticker and kind
// filters apply to everything on the page.
#pragma once

#include <QJsonObject>
#include <QList>
#include <QWidget>

#include "trades/round_trips.hpp"
#include "trades/trade_history.hpp"
#include "ui/app_context.hpp"

class QButtonGroup;
class QComboBox;
class QFrame;
class QLabel;
class QScrollArea;
class QSplitter;
class QToolButton;
class QVBoxLayout;

namespace swa::trades {
class TradeHistoryService;
}

namespace swa::ui {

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
    QLabel* message() const { return message_; }  // "Reading fills…", the empty states
    QSplitter* splitter() const { return splitter_; }
    QWidget* kpi_row() const { return kpi_row_; }
    QFrame* calendar_section() const { return calendar_box_; }
    QFrame* day_section() const { return day_box_; }
    QWidget* right_column() const { return right_; }
    bool day_collapsed() const { return day_collapsed_; }
    void set_day_collapsed(bool on);

Q_SIGNALS:
    void selection_changed();
    void state_changed();  // something saved with the workspace changed

protected:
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

    AppContext& ctx_;
    trades::TradeHistoryService* svc_{nullptr};
    trades::TradeHistoryService::Lease lease_;  // held while the page is shown
    QButtonGroup* timeframes_{nullptr};
    QWidget* timeframe_bar_{nullptr};
    QComboBox* month_{nullptr};
    QComboBox* account_{nullptr};
    QComboBox* ticker_{nullptr};
    QButtonGroup* kinds_{nullptr};
    QLabel* completeness_{nullptr};
    QToolButton* refresh_{nullptr};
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
    QList<int> wide_sizes_;  // the splitter's sizes side by side (saved); unused while narrow
    // What a restore asked for, applied as the lists fill (the service may not have read yet).
    QString wanted_timeframe_, wanted_account_, wanted_ticker_;
    int wanted_month_{0};
    int building_{0};  // > 0 while the boxes are refilled: their signals don't count as choices
};

}  // namespace swa::ui
