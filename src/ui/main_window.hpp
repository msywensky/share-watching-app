// SPDX-License-Identifier: Apache-2.0
// swa_ui: the main window (ADS dock manager, up to 20 chart windows, the Watchlist / Portfolio / Trigger events windows, menus, status bar).
#pragma once

#include <QHash>
#include <QMap>
#include <optional>
#include <vector>
#include <QMainWindow>
#include <QPointer>
#include <QTimer>

#include "hub/hub.hpp"
#include "ui/app_context.hpp"
#include "ui/panels.hpp"
#include "ui/portfolio_panel.hpp"

namespace ads {
class CDockManager;
class CDockSplitter;
class CDockWidget;
class CDockAreaWidget;
}  // namespace ads

class QLabel;
class QAction;
class QStackedWidget;
class QToolButton;

namespace swa::ui {

class ChartWindow;
class ScriptEditor;
class OptionChainPanel;
class OrdersPanel;
class OrderTicket;
class TradeHistoryPanel;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    // "Alpaca: connected · sip · 12/30" (account numbers masked).
    static QString broker_status_text(const QString& name, const hub::BrokerStatus& st);
    static constexpr int kMaxWindows = 20;  // design §8 said 8; see decision 0002
    // False on native Wayland (QT_QPA_PLATFORM=wayland): windows cannot be floated there, they stay docked,
    // because the docking library's floating windows misbehave and once froze the desktop. The app normally
    // runs through XWayland instead (app/platform.hpp). `set_floating_supported` overrides it for tests.
    static bool floating_supported();
    static void set_floating_supported(std::optional<bool> v);
    explicit MainWindow(AppContext& ctx, QWidget* parent = nullptr);
    ~MainWindow() override;

    // `beside`: the dock area to open in, as a tab or (`split`) split to its right; else the first chart area.
    ChartWindow* new_chart_window(const QString& symbol = {}, const QString& id = {}, ads::CDockAreaWidget* beside = nullptr,
                                  bool split = false);
    // A chart's "New chart" (right-click, the + beside its tab, Ctrl+N): same symbol and link colour, the
    // default timeframe, as a tab in its area or split beside it (Settings -> Charts).
    ChartWindow* new_chart_beside(ChartWindow* from);
    ads::CDockWidget* chart_dock(const ChartWindow* w) const;  // the dock window holding a chart
    void apply_layout_preset(const QString& preset);
    // Gives the chart windows that share a splitter equal sizes (layout presets call it).
    void equalise_chart_splitters();
    // Gives the side-panel column (watchlist, portfolio...) `share` of the width beside the charts.
    void size_side_panels(double share);
    static constexpr double kSidePanelShare = 0.15;
    void restore_workspace(const QString& name = "__autosave__");
    void save_workspace(const QString& name = "__autosave__");
    void open_script(const QString& script_id);
    ScriptEditor* script_editor();
    QVector<ChartWindow*> chart_windows() const;
    void set_build_status(const QString& s);
    void set_theme(const QString& theme);
    // Settings -> Display: the theme, then the interface font.
    void apply_display_settings();
    ChartWindow* active_window() const;
    // Sends a symbol chosen in a panel to the charts in `group` (0: the last-focused chart; a group
    // with no chart opens a new one in it). `new_window`: a new chart, joining the group.
    void send_to_charts(int group, const Instrument& in, bool new_window);
    // Opens the Watchlist window if closed; in the dock workspace, that view is shown.
    void show_watchlist();
    // Shows Charts if `w` is in the dock workspace (behind the Trade history view).
    void reveal_chart(const ChartWindow* w);
    static constexpr QSize kChainFloatMin{720, 420};  // a floating Option Chain is at least this big
    static constexpr int kChainDockedMin = 220;       // a docked Option Chain shorter than this gets the default share
    static constexpr int kChainDockedShare = 38;      // percent of the chart column a docked chain gets by default
    static constexpr int kDefaultLinkGroup = 1;  // Red: a new workspace's chart, watchlist and portfolio
    WatchlistPanel* watchlist() const { return watchlist_; }
    PortfolioPanel* portfolio() const { return portfolio_; }
    // The Watchlist, Portfolio and Trigger events windows: dock windows of their own that move,
    // tab, float and close independently. show_panels opens (or closes) all three.
    void show_panels(bool on);
    QVector<ads::CDockWidget*> panel_docks() const { return {watchlist_dock_, portfolio_dock_, triggers_dock_, live_dock_}; }
    // The Option Chain window (View → Option chain): opens docked below the charts or floating, as
    // Settings → Charts says. It follows symbols sent to its link colour and never sends any.
    OptionChainPanel* option_chain() const { return chain_; }
    ads::CDockWidget* chain_dock() const { return chain_dock_; }
    void open_option_chain();
    // Trading (Phase 8): the one order ticket (a new entry point reuses it), the Orders window (View → Orders;
    // built only when an order router exists) and the amber "N orders Unknown" status-bar segment that opens it.
    void open_ticket(const TicketRequest& r);
    OrderTicket* ticket() const { return ticket_; }
    OrdersPanel* orders_panel() const { return orders_; }
    ads::CDockWidget* orders_dock() const { return orders_dock_; }
    void open_orders(int tab = 0);
    QLabel* unknown_label() const { return unknown_label_; }
    void open_settings(const QString& page = {});
    void save_workspace_as();           // every window and its layers, under a name
    void load_workspace_interactive();  // the reverse
    // The two views (docs/trade-history-plan.md, "The view switch"): the dock workspace, or the Trade history page in the
    // whole window. Charts keep streaming behind the page; the other panels release their demand as in a hidden tab. The
    // app starts on Charts (the view isn't saved); opening something in the dock workspace switches back to it. The Trade
    // history view exists only with a trade history service.
    enum class View { Charts, TradeHistory };
    void show_view(View v);
    View view() const;
    QAction* charts_action() const { return charts_action_; }
    QAction* history_action() const { return history_action_; }
    TradeHistoryPanel* trade_history() const { return history_; }
    QWidget* workspace() const;  // the dock manager

protected:
    void closeEvent(QCloseEvent* e) override;

private:
    void build_menus();
    void build_panels();
    // Puts the given panel windows in their default places: a column on the right, stacked.
    void dock_panels_default(const QVector<ads::CDockWidget*>& panels);
    void update_new_action();
    void add_new_chart_button(ads::CDockAreaWidget* area);  // the + beside a chart area's tabs
    void update_new_chart_buttons();
    void schedule_save();
    void remove_chart_window(ChartWindow* w);
    void link_symbol(ChartWindow* from, int group, const Instrument& in);
    // Docks the chain in its own area under the chart windows (not under the side-panel column).
    // The side-panel column beside the charts then gets `panel_share` of the width.
    void dock_chain_below_charts(double panel_share = kSidePanelShare);
    // The splitter that holds the side-panel column beside the charts, and the column's index in it (null: none).
    std::pair<ads::CDockSplitter*, int> side_panel_place() const;
    // True when the docked chain is the bottom row under the chart windows (open or closed): the place
    // layout presets and a first chart window keep it in. A chain moved elsewhere by hand is left there.
    // Windows that share its place (chain companions, e.g. Orders beside it or tabbed with it) don't change that.
    bool chain_below_charts() const;
    // A window that may share the chain's place and moves with it: not the chain, a chart or a side panel.
    bool chain_companion(ads::CDockWidget* d) const;
    // The chain's place in the dock layout: its area, or the row of dock areas it shares with companions only.
    QWidget* chain_slot() const;
    // The companions in the chain's place, as they sit around it, while the chain is docked again.
    struct ChainRowArea {
        QVector<ads::CDockWidget*> docks;  // the area's windows other than the chain
        QVector<bool> open;
        ads::CDockWidget* current{nullptr};
    };
    struct ChainRow {
        QVector<ChainRowArea> areas;  // left to right; the chain's own area (its tabs) at `chain_at`
        int chain_at{0};
        QList<int> widths;          // the row's splitter sizes, when it was a row
    };
    ChainRow take_chain_row();             // records the companions and takes them out of the layout
    void put_chain_row(const ChainRow& r);  // puts them back around the chain, as they were
    // Docks the chain under every chart window again (as it was: open or closed), `height` px tall when > 0.
    // Its companions come along, in the same places beside it or as tabs.
    void restack_chain(int height, double panel_share = kSidePanelShare);
    void set_chain_height(int height);
    // A chain shown at a size nobody could use (saved closed at height 0, or a thin floating strip) gets a usable one.
    void ensure_chain_usable();
    // After a workspace is restored: a docked chain goes below the charts, at a usable size.
    void settle_restored_chain();
    void place_floating_chain();  // a usable floating size, centred on this window and kept on its screen
    bool holds_chart(QWidget* w) const;  // `w` is, or contains, a dock area with a chart window
    void chain_colour_chosen(int group);

    AppContext& ctx_;
    QStackedWidget* stack_{nullptr};  // the central widget: the dock workspace, then the Trade history page
    TradeHistoryPanel* history_{nullptr};
    QAction* charts_action_{nullptr};
    QAction* history_action_{nullptr};
    ads::CDockManager* docks_{nullptr};
    QString ads_sheet_;  // the docking library's default stylesheet
    ads::CDockWidget* watchlist_dock_{nullptr};
    ads::CDockWidget* portfolio_dock_{nullptr};
    ads::CDockWidget* triggers_dock_{nullptr};
    ads::CDockWidget* live_dock_{nullptr};
    ads::CDockWidget* editor_dock_{nullptr};
    ads::CDockWidget* chain_dock_{nullptr};
    OptionChainPanel* chain_{nullptr};
    bool chain_placed_{false};  // docked or floated by open_option_chain (or restored) in this layout
    QHash<QString, ads::CDockWidget*> chart_docks_;
    QHash<QString, ChartWindow*> charts_;
    QPointer<ChartWindow> active_;
    ScriptEditor* editor_{nullptr};
    WatchlistPanel* watchlist_{nullptr};
    PortfolioPanel* portfolio_{nullptr};
    TriggerEventsPanel* triggers_{nullptr};
    QAction* new_action_{nullptr};
    struct NewChartButton {
        QPointer<QToolButton> button;
        QPointer<ads::CDockAreaWidget> area;
    };
    QVector<NewChartButton> new_chart_buttons_;
    QLabel* feed_label_{nullptr};
    QLabel* source_label_{nullptr};
    QLabel* broker_label_{nullptr};
    std::vector<hub::Subscription> broker_subs_;
    QMap<QString, QString> broker_text_;
    QLabel* build_label_{nullptr};
    QLabel* unknown_label_{nullptr};
    OrdersPanel* orders_{nullptr};
    ads::CDockWidget* orders_dock_{nullptr};
    OrderTicket* ticket_{nullptr};
    hub::Subscription feed_sub_;
    QTimer save_timer_;
    bool restoring_{false};
    bool default_heights_due_{false};  // the side panels' default heights are still to be set; a restored layout has its own
    int counter_{0};
    QString last_workspace_;
};

}  // namespace swa::ui
