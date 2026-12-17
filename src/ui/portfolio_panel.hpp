// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Portfolio panel (docs/ib-alpaca-trading-plan.md, Phase 7). Everything comes from
// portfolio::BrokerPortfolioService (AppContext::portfolio): an account selector (All / each, with a PAPER or LIVE
// badge), the summary of the selected view and the Positions table (on ui::LiveTableModel). The table's columns are the
// user's to show, hide and order (ui::ColumnChooser: the header's right-click menu, the ⚙ button at the end of the tab
// bar, dragging a header). Live marks are a small blue dot after the value. While the panel is hidden it holds no live
// demand. Without a connected broker it says how to connect one.
//
// PositionsTable and TransactionsTable are also the Orders window's Positions and Transactions tabs (owner request
// 2026-12-16: the Transactions tab moved there, and Positions shows in both).
#pragma once

#include <QAbstractTableModel>
#include <QJsonObject>
#include <QLabel>
#include <QStringList>
#include <QTableView>
#include <QWidget>

#include <optional>
#include <vector>

#include "base/types.hpp"
#include "market/broker.hpp"
#include "ui/app_context.hpp"
#include "ui/live_table_model.hpp"

class QComboBox;
class QStackedWidget;
class QTabWidget;
class QToolButton;

namespace swa::portfolio {
class BrokerPortfolioService;
struct PositionRow;
}  // namespace swa::portfolio

namespace swa::ui {

class ColumnChooser;
class LinkButton;

class PositionsModel : public LiveTableModel {
    Q_OBJECT
public:
    static const QStringList& all_columns();  // Account first; the panel hides it outside the All view
    static constexpr int kLiveRole = Qt::UserRole + 1;  // true: the value is a live mark (the blue dot)

    explicit PositionsModel(portfolio::BrokerPortfolioService* svc, QObject* parent = nullptr);
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& idx, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    void rebuild();                    // the service's rows changed or the view did
    // The account to show ("" = every account) instead of the service's selected view: a table with its own account
    // choice (the Orders window). nullopt: follow the service's view (the Portfolio panel).
    void set_account(std::optional<QString> key);
    const std::optional<QString>& account() const { return account_; }
    bool all_accounts() const;  // the rows are every account's (the Account column shows)
    void on_row_changed(int service_index);
    const portfolio::PositionRow* row(int r) const;
    QString cell_text(int r, const QString& col) const;  // also for tests
    QString tool_tip(int r, const QString& col) const;

private:
    portfolio::BrokerPortfolioService* svc_;
    std::optional<QString> account_;
    std::vector<int> rows_;  // service row indices in the view
};

// The executions the broker reports, one row each, newest first as the service gives them.
class TransactionsModel : public QAbstractTableModel {
    Q_OBJECT
public:
    static const QStringList& all_columns();  // Time, Account, Symbol, Side, Qty, Price, Commission; Account shows in the All view only

    explicit TransactionsModel(QObject* parent = nullptr) : QAbstractTableModel(parent) {}
    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : int(rows_.size()); }
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& idx, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    void set_executions(const QVector<market::Execution>& list);
    QString cell_text(int r, const QString& col) const;  // also for tests

private:
    QVector<market::Execution> rows_;
};

// The Positions table: the live dot, its own columns (kept in the user setting `layout_key`), double-click to chart a
// position, and the right-click menu (chart, watchlist, Trade… and Close position… with a router). It follows the
// service's rows by itself; the Account column shows only when every account's rows do.
class PositionsTable : public QTableView {
    Q_OBJECT
public:
    PositionsTable(AppContext& ctx, const QString& layout_key, QWidget* parent = nullptr);
    PositionsModel* positions_model() const { return model_; }
    ColumnChooser* columns() const { return cols_; }
    void set_account(std::optional<QString> key);  // PositionsModel::set_account

Q_SIGNALS:
    void open_symbol(swa::Instrument in, bool new_window);
    void add_to_watchlist(swa::Instrument in);

private:
    void rebuild();
    void context_menu(const QPoint& p);
    Instrument chart_target(const Instrument& in) const;

    AppContext& ctx_;
    PositionsModel* model_{nullptr};
    ColumnChooser* cols_{nullptr};
};

// The broker's executions, of one account or of every account (""), newest first, with their own columns (the user
// setting `layout_key`). Follows the service's executions_changed.
class TransactionsTable : public QTableView {
    Q_OBJECT
public:
    TransactionsTable(AppContext& ctx, const QString& layout_key, QWidget* parent = nullptr);
    TransactionsModel* transactions_model() const { return model_; }
    ColumnChooser* columns() const { return cols_; }
    void set_account(const QString& key);
    void refresh();

private:
    portfolio::BrokerPortfolioService* svc_{nullptr};
    TransactionsModel* model_{nullptr};
    ColumnChooser* cols_{nullptr};
    QString account_;
};

class PortfolioPanel : public QWidget {
    Q_OBJECT
public:
    PortfolioPanel(AppContext& ctx, QWidget* parent = nullptr);
    // The symbol-link group symbols are sent to (0 = the last-focused chart).
    int link_group() const;
    void set_link_group(int g);
    LinkButton* link_button() const { return link_btn_; }
    QJsonObject state() const;
    void restore(const QJsonObject& o);

    // Tests.
    PositionsTable* positions() const { return table_; }
    PositionsModel* positions_model() const { return table_->positions_model(); }
    QComboBox* account_combo() const { return accounts_; }
    QString summary_text(const QString& field) const;  // "Net liq", "Cash", ...
    ColumnChooser* positions_columns() const { return table_->columns(); }

Q_SIGNALS:
    void open_symbol(swa::Instrument in, bool new_window);
    void add_to_watchlist(swa::Instrument in);
    void state_changed();

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    void refresh_accounts();
    void refresh_summary();
    void refresh_page();

    AppContext& ctx_;
    portfolio::BrokerPortfolioService* svc_{nullptr};
    LinkButton* link_btn_{nullptr};
    QStackedWidget* pages_{nullptr};
    QLabel* placeholder_{nullptr};
    QComboBox* accounts_{nullptr};
    std::vector<std::pair<QString, QLabel*>> summary_;
    QTabWidget* tabs_{nullptr};
    PositionsTable* table_{nullptr};
    QToolButton* columns_btn_{nullptr};
    QString wanted_account_;  // restored selection, applied once the account appears
};

}  // namespace swa::ui
