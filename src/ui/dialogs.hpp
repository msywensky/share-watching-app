// SPDX-License-Identifier: Apache-2.0
// swa_ui dialogs.
#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QTimer>

#include <optional>

#include <trading/chart/chart.hpp>

#include "base/types.hpp"
#include "chart/chart_types.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"

class QLineEdit;
class QTableWidget;
class QComboBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QDoubleSpinBox;
class QSpinBox;
class QCheckBox;
class QDateTimeEdit;
class QVBoxLayout;
class QTabWidget;
class QFormLayout;
class QPushButton;

class QFontComboBox;

namespace swa::ui {

// Search with wildcards (* ?) on symbol and description, plus a kind filter (stock, ETF, option).
class SymbolSearchDialog : public QDialog {
    Q_OBJECT
public:
    // `allow_options` false (charts): option contracts are left out (option charts are deferred).
    SymbolSearchDialog(AppContext& ctx, QWidget* parent = nullptr, const QString& initial = {}, bool allow_options = true);
    std::optional<Instrument> selected() const { return selected_; }

private:
    void run_search();
    void show_results(const QVector<Instrument>& r, bool final);
    void update_preview();
    AppContext& ctx_;
    QLineEdit* query_;
    QComboBox* type_;
    QTableWidget* table_;
    QLabel* preview_;
    QLabel* status_;
    QTimer debounce_;
    QVector<Instrument> results_;
    std::optional<Instrument> selected_;
    int generation_{0};
    bool allow_options_{true};
};

class IndicatorCatalogDialog : public QDialog {
    Q_OBJECT
public:
    IndicatorCatalogDialog(AppContext& ctx, QWidget* parent = nullptr);
    QString selected() const { return selected_; }

private:
    void refresh();
    AppContext& ctx_;
    QLineEdit* filter_;
    QTableWidget* table_;
    QString selected_;
};

class NewIndicatorDialog : public QDialog {
    Q_OBJECT
public:
    explicit NewIndicatorDialog(QWidget* parent = nullptr);
    QString name() const;
    QString template_name() const;

private:
    QLineEdit* name_;
    QComboBox* tpl_;
};

// Inputs / Style / Visibility for an indicator layer, generated from the NTF input schema.
class LayerSettingsDialog : public QDialog {
    Q_OBJECT
public:
    // Like commercial apps' indicator settings: every change is previewed on the chart (applied());
    // OK keeps the result, Cancel or closing the window restores the settings it opened with.
    // `saved_default` is the user's saved default for this script ({inputs, style}), if any.
    LayerSettingsDialog(const chart::LayerState& layer, const trading::chart::StudyDescriptor* desc,
                        const QJsonObject& saved_default = {}, QWidget* parent = nullptr);
    chart::LayerState layer() const { return layer_; }

Q_SIGNALS:
    void applied(swa::chart::LayerState layer);  // preview, debounced 300 ms
    // Defaults menu: store {inputs, style} as the default for new instances of this script, or
    // remove the stored default (an empty object).
    void save_default(QJsonObject defaults);

private:
    void build_inputs(QFormLayout* form);
    void build_style(QFormLayout* form);
    void collect();
    // Sets every input and style control from inputs/style (empty = the script's defaults).
    void load_values(const QJsonObject& inputs, const QJsonObject& style);
    chart::LayerState layer_;
    const trading::chart::StudyDescriptor* desc_;
    QJsonObject saved_default_;
    QHash<QString, QWidget*> input_widgets_;
    QHash<QString, QString> input_types_;
    struct StyleRow {
        QCheckBox* visible;
        QPushButton* colour;
        QDoubleSpinBox* width;
    };
    QHash<QString, StyleRow> style_rows_;  // by plot id
    QLabel* error_{nullptr};
    QTimer debounce_;
    QJsonObject style_;
};

class ChartConfigDialog : public QDialog {
    Q_OBJECT
public:
    ChartConfigDialog(const chart::ChartConfig& c, SessionMode session, bool intraday, QWidget* parent = nullptr);
    chart::ChartConfig config() const;
    SessionMode session() const;

private:
    QComboBox* type_;
    QDoubleSpinBox* renko_box_;
    QSpinBox* renko_atr_;
    QCheckBox* renko_hl_;
    QDoubleSpinBox* kagi_pct_;
    QDoubleSpinBox* kagi_amount_;
    QCheckBox* ind_on_chart_;
    QComboBox* source_;
    QComboBox* session_;
    QCheckBox* last_line_;
    QCheckBox* prev_close_;
    QCheckBox* extended_line_;
    QHash<QString, QPushButton*> colours_;
    chart::ChartConfig base_;
};

struct PlotChoice {
    QString layer, layer_name;
    quint64 plot{0};
    QString title;
};

// A line a Fill item can use: a plotted line or a level of an indicator item.
struct FillLineChoice {
    QString item;
    quint64 plot{0};
    QString label;  // e.g. "RSI 14 close: RSI Upper Band (level)"
    int pane{0};
};

// Fill between a centre line and an outlier line: `above` where the outlier is above the centre,
// `below` where it is below. Both lines must be in the same pane.
class FillDialog : public QDialog {
    Q_OBJECT
public:
    FillDialog(const QVector<FillLineChoice>& lines, const QJsonObject& fill, const QString& name, QWidget* parent = nullptr);
    QJsonObject fill() const;
    QString name() const;

private:
    void validate();
    QVector<FillLineChoice> lines_;
    QLineEdit* name_;
    QComboBox* centre_;
    QComboBox* outlier_;
    QPushButton* above_;
    QPushButton* below_;
    QLabel* error_;
    QPushButton* ok_;
};

class TriggerRuleDialog : public QDialog {
    Q_OBJECT
public:
    TriggerRuleDialog(const chart::TriggerRule& r, const QVector<PlotChoice>& plots,
                      const QVector<QPair<QString, QString>>& alert_sources,  // (layer|key, label)
                      QWidget* parent = nullptr);
    chart::TriggerRule rule() const;
    QString name() const;

private:
    QWidget* operand_editor(const chart::Operand& o, QComboBox*& kind, QComboBox*& choice, QDoubleSpinBox*& value);
    chart::Operand read_operand(QComboBox* kind, QComboBox* choice, QDoubleSpinBox* value) const;
    QVector<PlotChoice> plots_;
    QComboBox *source_, *alert_, *a_kind_, *a_choice_, *b_kind_, *b_choice_, *b2_kind_, *b2_choice_, *op_, *freq_, *marker_, *pos_;
    QDoubleSpinBox *a_value_, *b_value_, *b2_value_;
    QCheckBox *background_, *label_, *notify_, *sound_;
    QLineEdit *message_, *name_;
    QPushButton* colour_;
    QColor color_;
};

// A drawing's settings in tabs, each with its own fields: Style (colour, width, line style, fill),
// Text (Text tool), Levels (Fibonacci: one field per level), Coordinates (date/time and price of
// each point) and Visibility (intervals, lock). Its Delete button ends it with kDelete: the caller deletes the drawing.
class DrawingStyleDialog : public QDialog {
    Q_OBJECT
public:
    static constexpr int kDelete = 2;  // exec()'s result, beside Rejected (0) and Accepted (1)
    DrawingStyleDialog(const chart::Drawing& d, QWidget* parent = nullptr);
    chart::Drawing drawing() const;

private:
    void add_level_row(const chart::FibLevel& level);
    void renumber_levels();
    chart::Drawing d_;
    QPushButton* color_{nullptr};
    QPushButton* fill_{nullptr};
    QDoubleSpinBox* width_{nullptr};
    QComboBox* style_{nullptr};
    QLineEdit* text_{nullptr};
    QSpinBox* font_{nullptr};
    QCheckBox* locked_{nullptr};
    QComboBox* show_on_{nullptr};
    QVBoxLayout* levels_box_{nullptr};
    struct LevelRow {
        QWidget* row;
        QLabel* label;
        QDoubleSpinBox* value;
        QPushButton* colour;
        QCheckBox* fill;
    };
    QVector<LevelRow> levels_;
    QCheckBox* fib_fill_{nullptr};
    QSpinBox* fib_opacity_{nullptr};
    QVector<QDateTimeEdit*> times_;    // one per point (null where the tool ignores time)
    QVector<QDoubleSpinBox*> prices_;  // one per point (null where the tool ignores price)
};

// Settings → Brokers is built from the broker registry (market::BrokerRegistry): the "Use for"
// choices at the top, then each entry's declared fields and a Test connection button.
class BrokersPage : public QWidget {
    Q_OBJECT
public:
    BrokersPage(AppContext& ctx, QWidget* parent = nullptr);
    // Saves the fields and choices; returns a note for the user (restart needed, provider switched).
    QString save();
    QWidget* field(const QString& broker, const QString& key) const { return fields_.value(broker + "/" + key); }
    QComboBox* use_for(int feature) const { return use_for_.value(feature); }
    QPushButton* test_button(const QString& broker) const { return tests_.value(broker); }
    QLabel* test_result(const QString& broker) const { return results_.value(broker); }

private:
    QHash<QString, QVariant> values(const QString& broker) const;
    AppContext& ctx_;
    QHash<QString, QWidget*> fields_;   // "<broker>/<key>"
    QHash<int, QComboBox*> use_for_;    // market::Feature -> combo (data: registry id, "" = automatic)
    QHash<QString, QPushButton*> tests_;
    QHash<QString, QLabel*> results_;
};

// Settings → Trading (docs/ib-alpaca-trading-plan.md, Phase 8 item 4): trading is off until switched on per
// account. Accounts on the current login first; accounts seen on an earlier login are greyed out with their setting
// kept. Live accounts stay unavailable until live trading is signed off (a config file in the data folder, never this
// page). Then the per-order limits.
class TradingPage : public QWidget {
    Q_OBJECT
public:
    TradingPage(AppContext& ctx, QWidget* parent = nullptr);
    void save();
    QCheckBox* account_box(const QString& broker, const QString& account) const { return boxes_.value(broker + "/" + account); }
    QSpinBox* max_contracts() const { return max_contracts_; }
    QSpinBox* max_shares() const { return max_shares_; }
    QDoubleSpinBox* max_notional() const { return max_notional_; }
    QSpinBox* market_quote_age() const { return market_quote_age_; }
    QCheckBox* allow_short_stock() const { return allow_short_stock_; }
    QLineEdit* qty_buttons_shares() const { return qty_shares_; }
    QLineEdit* qty_buttons_options() const { return qty_options_; }
    // Brackets on the chart (B6): the starting stop and target in ATR multiples, and a stop-limit's limit in ticks.
    QDoubleSpinBox* bracket_stop_atr() const { return bracket_stop_atr_; }
    QDoubleSpinBox* bracket_target_atr() const { return bracket_target_atr_; }
    QSpinBox* bracket_stop_limit_ticks() const { return bracket_stop_limit_ticks_; }
    QComboBox* bracket_trigger_method() const { return bracket_trigger_method_; }
    QCheckBox* bracket_trigger_rth() const { return bracket_trigger_rth_; }
    // Dragging a working order's line on the chart (B7): ask before the modify is sent (default on).
    QCheckBox* order_drag_confirm() const { return order_drag_confirm_; }
    // Quick Trade TP / SL (QB3): where a new bracket's levels start, in percent of the entry, and the stop's type.
    QSpinBox* quick_trade_tp_pct() const { return qt_tp_pct_; }
    QSpinBox* quick_trade_sl_pct() const { return qt_sl_pct_; }
    QComboBox* quick_trade_stop_type() const { return qt_stop_type_; }
    // Fee estimates for the trade history (D6): a rate per contract and per share for each broker that doesn't report
    // commissions. Stored as Setting trade_history_fee_per_contract.<broker> and trade_history_fee_per_share.<broker>;
    // empty means no rate. Orders never read them.
    QLineEdit* fee_per_contract(const QString& broker) const { return fee_contract_.value(broker); }
    QLineEdit* fee_per_share(const QString& broker) const { return fee_share_.value(broker); }

private:
    AppContext& ctx_;
    QHash<QString, QCheckBox*> boxes_;  // "<broker>/<account>"
    QHash<QString, QLineEdit*> fee_contract_, fee_share_;
    QSpinBox* max_contracts_{nullptr};
    QSpinBox* max_shares_{nullptr};
    QDoubleSpinBox* max_notional_{nullptr};
    QSpinBox* market_quote_age_{nullptr};
    QCheckBox* allow_short_stock_{nullptr};
    QLineEdit* qty_shares_{nullptr};   // the ticket's quantity buttons (four whole numbers each)
    QLineEdit* qty_options_{nullptr};
    QDoubleSpinBox* bracket_stop_atr_{nullptr};
    QDoubleSpinBox* bracket_target_atr_{nullptr};
    QSpinBox* bracket_stop_limit_ticks_{nullptr};
    QComboBox* bracket_trigger_method_{nullptr};  // B10
    QCheckBox* bracket_trigger_rth_{nullptr};
    QCheckBox* order_drag_confirm_{nullptr};
    QSpinBox* qt_tp_pct_{nullptr};  // QB3
    QSpinBox* qt_sl_pct_{nullptr};
    QComboBox* qt_stop_type_{nullptr};
};

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(AppContext& ctx, QWidget* parent = nullptr);
    void save();
    BrokersPage* brokers() const { return brokers_; }
    TradingPage* trading() const { return trading_; }
    void show_page(const QString& page);  // "trading", "brokers"
    // Display: the interface font.
    QFontComboBox* font_family() const { return font_family_; }
    QCheckBox* system_font() const { return system_font_; }
    QDoubleSpinBox* font_size() const { return font_size_; }
    QLabel* font_preview() const { return font_preview_; }
    QCheckBox* show_outside_hours() const { return show_outside_hours_; }
    // Charts.
    QComboBox* default_interval() const { return default_interval_; }
    QCheckBox* show_name() const { return show_name_; }
    QComboBox* new_chart_split() const { return new_chart_split_; }
    QCheckBox* toolbar_button(const QString& key) const { return toolbar_buttons_.value(key); }
    QComboBox* chain_placement() const { return chain_placement_; }
    QDoubleSpinBox* risk_free_rate() const { return risk_free_rate_; }
    QSpinBox* mark_freshness() const { return mark_freshness_; }

private:
    void update_font_preview();
    AppContext& ctx_;
    QComboBox* theme_;
    QFontComboBox* font_family_;
    QCheckBox* system_font_;
    QDoubleSpinBox* font_size_;
    QLabel* font_preview_;
    QCheckBox* show_outside_hours_;
    QComboBox* default_interval_;
    QCheckBox* show_name_;
    QComboBox* new_chart_split_;
    QHash<QString, QCheckBox*> toolbar_buttons_;
    QComboBox* chain_placement_;
    QDoubleSpinBox* risk_free_rate_;
    QSpinBox* mark_freshness_{nullptr};
    BrokersPage* brokers_{nullptr};
    TradingPage* trading_{nullptr};
    QTabWidget* tabs_{nullptr};
    QLineEdit* cmake_;
    QLineEdit* ninja_;
    QLineEdit* cxx_;
    QCheckBox* build_on_save_;
    QLabel* storage_;
};

class DataBrowserDialog : public QDialog {
    Q_OBJECT
public:
    DataBrowserDialog(AppContext& ctx, QWidget* parent = nullptr);

private:
    void run();
    AppContext& ctx_;
    QComboBox* query_;
    QLineEdit* symbol_;
    QLineEdit* from_;
    QLineEdit* to_;
    QComboBox* interval_;
    QPlainTextEdit* out_;
    QTableWidget* usage_;
};

// Trust gate confirmation (NTF §14.5): path, SHA-256 and the self-declared name.
bool confirm_plugin_trust(QWidget* parent, const QString& path, const QString& sha256, const QString& name);

QPushButton* colour_button(const QColor& c, QWidget* parent);
QColor button_colour(QPushButton* b);

}  // namespace swa::ui
