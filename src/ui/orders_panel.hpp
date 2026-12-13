// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Orders panel (docs/ib-alpaca-trading-plan.md, Phase 8 item 6). Tabs Working, Filled and
// Cancelled/Rejected (today) and Unknown (until resolved, across restarts), with an amber banner while any order is
// Unknown. An account selector instead of an Account column (the column shows in the All view). Actions: Amend,
// Cancel, Cancel all working (app-owned, cancellable orders in the selected account, one by one), Check again and
// Mark resolved for Unknown orders, and Refresh (also run when the panel is shown). Everything goes through
// orders::OrderService.
#pragma once

#include <QJsonObject>
#include <QStringList>
#include <QWidget>

#include <array>
#include <functional>
#include <vector>

#include "ui/app_context.hpp"
#include "ui/live_table_model.hpp"

class QComboBox;
class QLabel;
class QPushButton;
class QTabBar;
class QTableView;

namespace swa::orders {
class OrderService;
struct TrackedOrder;
}  // namespace swa::orders

namespace swa::ui {

class OrdersModel : public LiveTableModel {
    Q_OBJECT
public:
    enum Tab { Working, Filled, Closed, Unknown };
    static const QStringList& columns();
    explicit OrdersModel(orders::OrderService* svc, QObject* parent = nullptr);
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& idx, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    void set_view(Tab tab, const QString& account_key);  // "" = all accounts
    void set_show_earlier(bool on);  // Filled and Closed show every day, not only today
    void rebuild();
    void on_order_changed(const QString& ref);
    // The local calendar day a time falls in, as [start, end): "today" without a date conversion per order.
    struct Day {
        Millis start{0}, end{0};
        static Day of(Millis t);
        bool contains(Millis t) const { return t >= start && t < end; }
    };
    static bool in_tab(const orders::TrackedOrder& o, Tab tab, const Day& today, bool earlier = false);
    static bool in_tab(const orders::TrackedOrder& o, Tab tab, Millis now, bool earlier = false) {
        return in_tab(o, tab, Day::of(now), earlier);
    }
    // Each tab's row count in one pass over the orders ("" = all accounts), indexed by Tab.
    std::array<int, 4> counts(const QString& account_key) const;
    const orders::TrackedOrder* order(int row) const;
    QString cell_text(int row, const QString& column) const;
    QString tool_tip(int row, const QString& column) const;

private:
    orders::OrderService* svc_;
    Tab tab_{Working};
    bool earlier_{false};
    QString account_;
    std::vector<QString> refs_;
};

class OrdersPanel : public QWidget {
    Q_OBJECT
public:
    OrdersPanel(AppContext& ctx, QWidget* parent = nullptr);
    void show_tab(OrdersModel::Tab tab);
    QJsonObject state() const;
    void restore(const QJsonObject& o);
    // Asks before Cancel all and Mark resolved; tests replace it.
    std::function<bool(const QString& title, const QString& text)> ask;

    // Tests.
    OrdersModel* model() const { return model_; }
    QTableView* view() const { return table_; }
    QTabBar* tabs() const { return tabs_; }
    QComboBox* account_combo() const { return accounts_; }
    QLabel* banner() const { return banner_; }
    QLabel* message() const { return message_; }
    QPushButton* amend_button() const { return amend_; }
    QPushButton* cancel_button() const { return cancel_; }
    QPushButton* cancel_all_button() const { return cancel_all_; }
    QPushButton* check_button() const { return check_; }
    QPushButton* resolve_button() const { return resolve_; }
    QPushButton* refresh_button() const { return refresh_; }
    void select_row(int row);
    void amend_selected();
    void cancel_selected();
    void cancel_all();
    void mark_resolved_selected();

Q_SIGNALS:
    void state_changed();

protected:
    void showEvent(QShowEvent* e) override;

private:
    void refresh_accounts();
    void refresh_counts();
    void refresh_banner();
    // The tab counts follow order changes once per event-loop turn: a reconcile reports every order in one burst.
    void schedule_counts();
    bool counts_pending_{false};
    void apply_view();
    void update_actions();
    void context_menu(const QPoint& p);
    QString selected_ref() const;

    AppContext& ctx_;
    orders::OrderService* svc_;
    QComboBox* accounts_{nullptr};
    QLabel* banner_{nullptr};
    QTabBar* tabs_{nullptr};
    QTableView* table_{nullptr};
    OrdersModel* model_{nullptr};
    QLabel* message_{nullptr};
    QPushButton* amend_{nullptr};
    QPushButton* cancel_{nullptr};
    QPushButton* cancel_all_{nullptr};
    QPushButton* check_{nullptr};
    QPushButton* resolve_{nullptr};
    QPushButton* refresh_{nullptr};
    QString wanted_account_;
};

}  // namespace swa::ui
