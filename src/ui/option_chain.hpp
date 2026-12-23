// SPDX-License-Identifier: Apache-2.0
// swa_ui: the Option Chain window (docs/ib-alpaca-trading-plan.md, Phase 3 item 4). Calls on the
// left, strike in the middle, puts on the right, over options::OptionChainService. The window only
// receives symbols through its link colour (owner decision): it follows a chart or panel that sends
// a symbol to its colour, and never sends symbols itself.
#pragma once

#include <QJsonObject>
#include <QStyledItemDelegate>
#include <QVector>
#include <QWidget>

#include "base/types.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"
#include "ui/app_context.hpp"
#include "ui/live_table_model.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QScrollArea;
class QTableView;
class QToolButton;

namespace swa::options {
class OptionChainService;
struct ChainRow;
}  // namespace swa::options

namespace swa::ui {

class ColumnChooser;
class LinkButton;
class QuickTradePanel;

// The values a chain column can show, per side. Defaults: Bid, Ask, Last, Volume, OI, IV, Delta.
enum class ChainField { Bid, Ask, Last, Volume, OpenInterest, IV, Delta, Gamma, Theta, Vega, Change, Mid };
QString chain_field_name(ChainField f);
QVector<ChainField> default_chain_fields();
QVector<ChainField> all_chain_fields();

class OptionChainModel : public LiveTableModel {
    Q_OBJECT
public:
    explicit OptionChainModel(options::OptionChainService& svc, QObject* parent = nullptr);
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& idx, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    void set_fields(const QVector<ChainField>& fields);
    const QVector<ChainField>& fields() const { return fields_; }
    int strike_column() const { return int(fields_.size()); }
    // Column -> side and field; nullopt for the strike column.
    bool is_call_column(int col) const { return col < strike_column(); }
    ChainField field_at(int col) const;
    // The contract a cell belongs to (invalid for the strike column or a missing contract).
    Instrument contract_at(int row, int col) const;
    QString cell_text(int row, int col) const;  // tests
    // The contract loaded in Quick Trade: its cells are tinted wherever its row is (0: none).
    void set_marked(InstrumentId id);
    InstrumentId marked() const { return marked_; }
    // The row whose lower edge carries the underlying's price line (strike[row] <= price <
    // strike[row + 1]); -1 when the price is unknown or outside the visible strikes.
    int price_row() const;
    double underlying_price() const;

private:
    options::OptionChainService& svc_;
    QVector<ChainField> fields_;
    InstrumentId marked_{0};
};

// Draws the line at the underlying's price, with the price as a pill in the strike column.
class ChainPriceDelegate : public QStyledItemDelegate {
public:
    explicit ChainPriceDelegate(OptionChainModel* model, QObject* parent = nullptr) : QStyledItemDelegate(parent), model_(model) {}
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override;

private:
    OptionChainModel* model_;
};

class OptionChainPanel : public QWidget {
    Q_OBJECT
public:
    static constexpr int kStrikeChoices[] = {6, 10, 16, 20, 30, 40, 0};  // 0 = All
    OptionChainPanel(AppContext& ctx, QWidget* parent = nullptr);
    // A symbol sent to the window's link colour: the chain follows it (an option: its underlying).
    void follow(const Instrument& in);
    int link_group() const;
    void set_link_group(int g);
    LinkButton* link_button() const { return link_btn_; }
    QJsonObject state() const;
    void restore(const QJsonObject& o);

    // For tests and the main window.
    OptionChainModel* model() const { return model_; }
    QTableView* view() const { return table_; }
    ColumnChooser* columns() const { return cols_; }  // their order
    QComboBox* expiry_box() const { return expiry_; }
    QComboBox* strikes_box() const { return strikes_; }
    QComboBox* class_box() const { return class_; }
    QLabel* status_label() const { return status_; }
    QLabel* greeks_label() const { return greeks_; }
    QLabel* footer() const { return footer_; }
    QString symbol_text() const;
    // Quick Trade (docs/quick-trade-plan.md): the panel on the right, and the toolbar button that opens and closes it.
    // Both are null without an order service; hidden while trading isn't available.
    QuickTradePanel* quick_trade() const { return quick_; }
    QToolButton* trade_button() const { return trade_btn_; }
    void set_quick_trade_open(bool open);
    bool quick_trade_open() const { return quick_open_; }

Q_SIGNALS:
    void add_to_watchlist(swa::Instrument in);
    void link_group_chosen(int group);  // the user picked a colour: load that colour's symbol
    void state_changed();

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;  // the pointer over the table holds the automatic re-centre
    // Narrow windows (Quick Trade plan, Q4): columns keep a readable width and the table scrolls sideways, centred on Strike.
    void fit_columns();

private:
    void update_activity();
    void rebuild_expiries();
    void rebuild_classes();
    void rebuild_strike_choices();
    void update_underlying();
    void update_status();
    void update_footer();
    void apply_fields(const QVector<ChainField>& fields);
    void context_menu(const QPoint& p);
    void columns_menu();
    void cell_clicked(const QModelIndex& idx);  // loads the contract into Quick Trade

    AppContext& ctx_;
    history::QuoteWatch quote_hold_;  // the underlying's price, while the chain follows it
    options::OptionChainService* svc_;
    OptionChainModel* model_{nullptr};
    QTableView* table_{nullptr};
    LinkButton* link_btn_{nullptr};
    QLineEdit* symbol_{nullptr};
    QComboBox* expiry_{nullptr};
    QComboBox* strikes_{nullptr};
    QComboBox* class_{nullptr};
    QToolButton* centre_{nullptr};
    QToolButton* columns_{nullptr};
    ColumnChooser* cols_{nullptr};
    QLabel* und_{nullptr};
    QLabel* status_{nullptr};
    QLabel* greeks_{nullptr};
    QLabel* sides_{nullptr};
    QLabel* footer_{nullptr};
    QuickTradePanel* quick_{nullptr};
    QScrollArea* quick_scroll_{nullptr};  // the panel scrolls in a short dock (ADS lets a dock shrink below its content)
    void fit_quick_trade();               // the scroll area's width: the panel's, and the bar's while it shows
    QToolButton* trade_btn_{nullptr};
    bool quick_open_{true};
    bool updating_{false};
};

}  // namespace swa::ui
