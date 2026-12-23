// SPDX-License-Identifier: Apache-2.0
// swa_ui: the chart under the watchlist's table (watchlist chart plan W2, decision 0022). One chart, of the watchlist's
// current row (an option row: its underlying, D3), with the default setup's indicators and no trades, order lines,
// brackets, drawings or triggers (D5, D5a). It is not a chart window: it is not counted toward the window limit, never
// the last-focused chart, has no link colour and receives no symbol from a link group.
//
// Trades and bracket orders are left out by construction: the view draws trades only from a Trades layer and
// set_trade_overlay, order lines only from set_order_overlay, and the Bracket tool only after set_bracket_tool(true). This
// chart drops the default setup's Trades, Trigger and Drawings layers, never calls those three functions, takes no
// TradeHistoryService lease and never connects to the order service or the portfolio.
#pragma once

#include <QJsonObject>
#include <QTimer>
#include <QWidget>

#include <memory>
#include <optional>

#include "base/types.hpp"
#include "chart/chart_types.hpp"
#include "chart/chart_view.hpp"

class QComboBox;
class QLabel;
class QMenu;

namespace swa::ui {

struct AppContext;
class ChartFeed;
class ChartStudies;

class WatchlistChart : public QWidget {
    Q_OBJECT
public:
    // Study ids are "watchlist-chart:<item id>", never a chart window's ("<window id>:<item id>").
    static constexpr const char* kStudyPrefix = "watchlist-chart";

    explicit WatchlistChart(AppContext& ctx, QWidget* parent = nullptr);
    ~WatchlistChart() override;

    // On: reads the default setup (D5) and shows the row. Off: closes the series, detaches the studies and releases the
    // quote hold (D7).
    void set_on(bool on);
    bool is_on() const { return on_; }
    // The row shown: `row` as the watchlist has it, `target` what the chart opens (the row itself, or an option's
    // underlying; invalid when none is known). An invalid `row`: no row is selected.
    void show_row(const Instrument& row, const Instrument& target);
    const Instrument& instrument() const { return in_; }  // what the chart opens
    const Instrument& row_instrument() const { return row_; }
    void set_interval(Interval iv);
    Interval interval() const { return iv_; }
    void set_chart_type(chart::ChartType t);
    chart::ChartType chart_type() const { return type_; }
    void set_volume(bool on);
    bool volume() const { return volume_; }
    // A workspace's values, applied together without opening anything: the row the panel shows next opens the series
    // once, at the restored interval (each setter alone would reopen the old symbol first).
    void restore(Interval iv, chart::ChartType t, bool volume);
    // The watchlist's Live (D7): off asks for no live data.
    void set_live(bool on);
    // Chart priority (D6) while on screen, on, Live on and the symbol not switched off in Live symbols (D7).
    void update_demand();
    bool holds_demand() const;
    void set_theme(const chart::Theme& t);
    void set_show_outside_hours(bool on);
    // A new default setup was saved (D5b): read it again and re-attach, at once.
    void default_setup_saved();
    // A script was rebuilt: its items are attached again.
    void scripts_reloaded(const QString& script_id);

    chart::ChartView* view() const { return view_; }
    // The chart's layers (the default setup's, less Trades, Trigger and Drawings; the view draws them flattened).
    const QVector<chart::LayerState>& layers() const { return layers_; }
    QString study_uid(const QString& item_id) const;
    // How many times the default setup has been read (when switched on, and on each save): never on a row change.
    int setup_reads() const { return setup_reads_; }
    // How many times the chart has attached its studies (each a symbol, interval, type or setup change): a test seam.
    int study_attaches() const { return study_attaches_; }
    QComboBox* interval_box() const { return interval_; }
    QString header_symbol() const;
    QString header_name() const { return full_name_; }
    // The right-click menu (D9), as the view's right-click opens it; the caller owns it.
    std::unique_ptr<QMenu> make_menu(QWidget* parent = nullptr);

Q_SIGNALS:
    // The menu's Open in active window and Open in new window, sent through the watchlist's link colour.
    void open_symbol(swa::Instrument in, bool new_window);
    // The interval, the chart type or Volume changed (saved with the workspace).
    void state_changed();

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    void read_default_setup();
    void apply_setup();       // layers and chart settings from setup_ (the chart type stays type_)
    void apply_layers();      // layers_ to the view
    void reopen();            // the series and studies for in_, or the empty chart
    void take_interval(Interval iv);         // the value and the drop-down, nothing reopened
    void take_chart_type(chart::ChartType t);  // the value and the view's config, nothing re-attached
    void attach_studies();
    void update_header();
    void update_name_text();
    void update_badges();
    QString empty_reason() const;

    AppContext& ctx_;
    QWidget* head_;
    QLabel* symbol_;
    QLabel* name_;
    QComboBox* interval_;
    chart::ChartView* view_;
    ChartFeed* feed_{nullptr};
    ChartStudies* studies_{nullptr};
    bool on_{false};
    bool live_{true};
    bool muted_{false};  // the symbol shown is switched off in the Live symbols panel
    Instrument row_;
    Instrument in_;
    Interval iv_{Interval::M5};
    chart::ChartType type_{chart::ChartType::Candles};
    bool volume_{true};
    bool stale_{false};  // restore() changed what the open series shows: the next show_row reopens it
    std::optional<QJsonObject> setup_;  // the default setup as last read (kept in memory: never read on a row change)
    int setup_reads_{0};
    int study_attaches_{0};
    QVector<chart::LayerState> layers_;
    QString full_name_;  // the header's name before eliding
    QTimer market_clock_;
};

}  // namespace swa::ui
