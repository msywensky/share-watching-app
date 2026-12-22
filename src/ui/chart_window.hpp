// SPDX-License-Identifier: Apache-2.0
// swa_ui: a chart window (dockable, up to eight) and its layer manager (design §8–§15).
#pragma once

#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QWidget>

#include <functional>

#include "base/types.hpp"
#include "chart/chart_view.hpp"
#include "hub/hub.hpp"
#include "market/broker.hpp"
#include "trades/trade_history.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_working.hpp"
#include "ui/dialogs.hpp"
#include "ui/panels.hpp"

class QLineEdit;
class QComboBox;
class QToolButton;
class QLabel;
class QTreeWidget;
class QSplitter;
class QMenu;
class QJsonArray;

namespace swa::ui {

class LinkButton;
class BracketTicket;
class BracketCard;
class OrderMovePrompt;
struct ChartPrefs;

class ChartWindow;

// Layer manager: layers (top level, in z-order) and what each holds (indicators, triggers or
// drawings). Clicking a layer makes it the target for new items of its kind.
class LayerManager : public QWidget {
    Q_OBJECT
public:
    LayerManager(ChartWindow* w, QWidget* parent = nullptr);
    void refresh();
    void set_dirty(bool dirty);

private:
    QWidget* layer_row(const chart::LayerState& l);
    QWidget* item_row(const chart::LayerState& l, const chart::LayerItem& it);
    QWidget* drawing_row(const chart::LayerState& l, const chart::Drawing& d);
    QMenu* move_menu(QWidget* parent, chart::LayerKind kind, const QString& from_layer, const std::function<void(QString)>& to);

    ChartWindow* w_;
    QTreeWidget* tree_;
    QToolButton* save_;
};

QIcon layer_icon(const QString& id, const QColor& c = QColor(41, 98, 255));
QStringList layer_icon_ids();

class ChartWindow : public QWidget {
    Q_OBJECT
public:
    ChartWindow(AppContext& ctx, const QString& id, QWidget* parent = nullptr);
    ~ChartWindow() override;
    const QString& id() const { return id_; }
    QString title() const;
    chart::ChartView* view() const { return view_; }

    // Changing the symbol loads that symbol's saved setup (or the default setup). Returns false if
    // the user cancelled because of unsaved changes. Restoring a workspace keeps its own layers.
    bool set_instrument(const Instrument& in, bool load_setup = true);
    Instrument instrument() const { return in_; }
    void set_interval(Interval iv);
    Interval interval() const { return iv_; }
    // Settings -> Charts: toolbar buttons, the company name and the hidden-bars note.
    void apply_chart_prefs(const ChartPrefs& p);
    QToolButton* toolbar_button(const QString& key) const;  // keys from chart_toolbar_buttons()
    void set_can_add_chart(bool on) { can_add_chart_ = on; }  // false at the window limit
    int link_group() const { return link_; }
    void set_link_group(int g);
    void set_chart_type(chart::ChartType t);
    void go_to_time(Millis t);
    void set_theme(const chart::Theme& t);
    // Live on/off (toolbar toggle, saved with the window). Off releases this window's live demand;
    // a symbol switched off in the Live symbols panel is off in every window.
    void set_live(bool on);
    bool live() const { return live_on_; }
    bool live_effective() const { return live_on_ && !muted_; }
    bool load_pending() const { return load_pending_; }  // restored while hidden, history not loaded yet
    // The dock workspace the window lives in (MainWindow passes its dock manager). The window holds live demand while it
    // is visible in it, so it keeps streaming while the main window shows the Trade history view, and releases it in a
    // background tab or when closed. Without a workspace (tests, a window of its own) it is plain visibility.
    void set_workspace(QWidget* workspace);
    bool shown_in_workspace() const;
    bool holds_live_demand() const { return live_demand_.active(); }

    QJsonObject state() const;
    void restore(const QJsonObject& o);

    // Layers (design §10). Each Indicator layer holds indicators, each Trigger layer holds triggers
    // and each Drawings layer holds drawings. All operations are undoable.
    const QVector<chart::LayerState>& layers() const { return model_; }
    const QVector<chart::Drawing>& drawings() const;
    chart::LayerState* layer(const QString& layer_id);
    chart::LayerItem* item(const QString& item_id, chart::LayerState** owner = nullptr);
    QString active_layer(chart::LayerKind kind) const { return active_.value(int(kind)); }
    void set_active_layer(const QString& layer_id);
    void change(const std::function<void()>& f, bool reattach = false);  // undo point + apply
    void change_live(const std::function<void()>& f);                    // e.g. opacity drag
    void push_undo();

    QString add_layer(chart::LayerKind kind, const QString& name = {});
    void add_layer_interactive(chart::LayerKind kind);
    void add_indicator(const QString& script_id, const QJsonObject& inputs = {}, const QString& layer_id = {});
    void add_trigger(const QString& layer_id = {});
    // A Fill item in an indicator layer: shades between a centre and an outlier line (or level).
    void add_fill(const QString& layer_id = {});
    // Every plotted line and level of the window's indicators, for Fill items.
    QVector<FillLineChoice> fill_line_choices() const;
    void remove_layer(const QString& layer_id);
    void duplicate_layer(const QString& layer_id);
    void move_layer(const QString& layer_id, int dz);

    void remove_item(const QString& item_id);
    void duplicate_item(const QString& item_id);
    void move_item_to_layer(const QString& item_id, const QString& layer_id);
    void move_item_to_pane(const QString& item_id, bool new_pane);
    // Settings > Inputs / Style / Visibility for an indicator (or the rule of a trigger). Changes are
    // previewed live; OK keeps them as one undo step, Cancel restores the previous settings.
    void edit_item_settings(const QString& item_id);
    void edit_item_script(const QString& item_id);
    void edit_volume_settings();
    // The user's saved default ({inputs, style}) for new instances of a script; empty if none.
    QJsonObject saved_indicator_default(const QString& script_id) const;
    // The item's main input values for its legend and layer row, e.g. "14 close" for an EMA.
    QString input_summary(const chart::LayerItem& it) const;

    void edit_drawing(const QString& uid);
    void duplicate_drawing(const QString& uid);
    void delete_drawing(const QString& uid);
    void move_drawing_to_layer(const QString& uid, const QString& layer_id);

    // Setups: the window's chart settings and layers. Save stores the setup for the current symbol;
    // the default setup is used for symbols without their own (it carries no drawings).
    bool dirty() const { return dirty_; }
    void save_symbol_setup();
    void save_default_setup();
    void load_default_setup();
    QJsonObject setup(bool with_drawings) const;
    void apply_setup(const QJsonObject& s);

    void undo();
    void redo();
    QString study_uid(const QString& item_id) const { return id_ + ":" + item_id; }
    AppContext& ctx() { return ctx_; }
    void scripts_reloaded(const QString& script_id);

    // The Trades layer (decision 0016, C3): one per window, fixed like the Chart and Volume layers. It shows one account's
    // trades on the symbol; the account is shared by every chart (O3): choosing one in any chart saves the Setting
    // chart_trades_account and MainWindow sends it to every chart. The window holds a TradeHistoryService lease while the
    // layer is shown and the window is shown in its workspace, and rebuilds its overlay on the service's changed(), and on a
    // symbol, interval, account or layer change.
    const chart::LayerState* trades_layer() const;
    void set_trades_account(const QString& key);
    QString trades_account() const;   // the account shown: the saved one if listed, else D2's default; "" when none
    void fill_trades_menu(QMenu* m);  // the Trades button's menu, and the layer's Settings…
    bool holds_trades_lease() const { return trades_lease_.held(); }
    int trades_on_symbol() const { return trades_on_symbol_; }  // the account's trades on the symbol; -1 before a read
    int trades_builds() const { return trades_builds_; }        // overlays built so far (tests)
    QTimer* trades_clock() { return &trades_clock_; }           // the open trades' minute tick (tests)

    // Order lines (bracket plan B5, decision 0018 D1, D2): the open orders of the symbol in one trading account, drawn on
    // the chart. The account is this chart's chip on the toolbar; it starts on the Trades layer's account when trading is
    // on for it, and the two never change each other. × on a line's tag cancels that order through the normal cancel.
    QString orders_account() const;              // "broker/account" shown; "" when there is none
    void set_orders_account(const QString& key);  // the chip's choice ("" = the default)
    void fill_orders_menu(QMenu* m);
    void cancel_from_chart(const QString& order_ref);
    // Asks before a cancel that takes more than the one order (a whole bracket, on Alpaca); tests replace it.
    std::function<bool(const QString& title, const QString& text)> ask;

    // Placing a bracket (bracket plan B6): the right-click items, the Bracket tool on the toolbar and the draft ticket over
    // the chart, for the chip's account. Offered only when trading is on for it, its router takes brackets, the symbol is
    // a stock and the chart is time-aligned (not Renko or Kagi).
    bool bracket_allowed(QString* why = nullptr) const;
    // The menu's bracket items for a price on the chart (none: only the at-market ones).
    void fill_bracket_menu(QMenu* m, std::optional<double> price);
    // A new draft: at `price` (its type from where the market is), or at the market. Replaces a draft not being sent.
    void start_bracket(market::Side side, std::optional<double> price, std::optional<market::OrderType> type_shown = std::nullopt);
    // B10: a bracket draft in its option mode (a call for a buy, a put for a sell).
    void start_option_bracket(market::Side side);
    // The time-zone database the chart's ATR runs with (tests point it at theirs).
    QString tzdata_dir;
    void discard_bracket();
    BracketTicket* bracket_ticket() const;
    QToolButton* bracket_button() const { return bracket_btn_; }

    // Working orders on the chart (bracket plan B7). A working line with a grip is dragged to modify its order. While the
    // pointer is down, and then while the prompt asks (Settings → Trading's chart_order_drag_confirm, default on), the line
    // is a move not sent. Send modify sends an ordinary amend of that one order through OrderService (amend_draft, confirm,
    // submit); with the switch off the release sends it, unless a warning needs its box ticked in the prompt. A refusal,
    // now or later from the broker, puts the line back. One move at a time; the move ends, with nothing sent, when its order
    // changes or ends under it.
    QString moving_ref() const { return move_ref_; }
    double moving_to() const { return move_to_; }
    OrderMovePrompt* move_prompt() const;
    void send_move();
    void undo_move(const QString& why = {});
    // The bracket's card: opened by a click on the tag of a bracket's line (its open-position line too).
    void show_bracket_card(const QString& bracket_id);
    BracketCard* bracket_card() const;
    // Cancel exits: both exits of a bracket whose entry is done after filling, each an ordinary cancel, asked first. Not
    // while the entry still works (what it buys later would have no exit): Flatten cancels it too. The id is a copy: the
    // question runs an event loop, in which the card that asked may go.
    void cancel_exits(QString bracket_id);
    // Flatten (D5): asked first; cancels every open order of the bracket, waits until the broker reports each one done, then
    // opens the order ticket for a close of what the bracket holds (no more than the position). It never sends the close
    // itself, and never opens the ticket while an order of the bracket may still fill: after flatten_timeout_ms it stops,
    // with nothing sold, naming what is still open. It waits too for the broker's positions to include the bracket's last
    // fill, so the close is never sized from a list that lags.
    void flatten_bracket(QString bracket_id);
    bool flattening() const { return !flatten_id_.isEmpty(); }
    int flatten_timeout_ms{30000};
    // The close warning (D6): every filled bracket of the chip's account on this symbol with a Day exit open gets
    // "SPY exits expire at 16:00 ET. The position stays open." under its stop loss's tag and on its card, from 15 minutes
    // before the session's close (the calendar's, so early closes count). Tests replace the clock and the close.
    std::function<Millis()> clock;
    SessionClose session_close;
    QString chart_status() const;  // the chart's status line (tests)
    // The right-click menu's items for a bracket's line under the pointer (`ref`): Show bracket, Cancel exits, Flatten N.
    void fill_working_menu(QMenu* m, const QString& ref);

Q_SIGNALS:
    void trades_account_chosen(QString key);  // the account picked in this chart's Trades menu
    void symbol_chosen(int link_group, swa::Instrument in);
    void interval_chosen(int link_group, swa::Interval iv);
    void title_changed(QString title);
    void trigger_event(swa::ui::TriggerEvent e);
    void state_changed();
    void focused(swa::ui::ChartWindow* w);
    void new_chart_requested(swa::ui::ChartWindow* w);  // right-click "New chart in <colour>"

protected:
    bool eventFilter(QObject* o, QEvent* e) override;
    // Hidden means no demand: a window that isn't visible releases its live demand.
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    void build_toolbar(QWidget* bar);
    void open_series();
    // keep_quote: the same instrument opens again at once (RTH/ETH, interval, chart settings), so the quote hold stays
    // and its snapshot (previous close, latest price) isn't lost while the series reopens.
    void close_series(bool keep_quote = false);
    // The quote's parts the view shows: the previous close (the legend's day's change) and the Pre/Post price tag (the
    // latest price when the market calendar puts that trade in the pre-market or after-hours, else none).
    void apply_quote(const hub::QuoteSnapshot& q);
    void attach_studies();
    void attach_study(const chart::LayerItem& it);
    void detach_studies();
    void apply_layers(bool reattach, bool refresh_panel = true);
    void set_dirty(bool d);
    QJsonArray layers_json(bool with_drawings) const;
    void load_layers_json(const QJsonArray& a);
    void factory_setup();
    void load_setup_for(const Instrument& in);
    bool confirm_discard(const Instrument& next);
    QString target_layer(chart::LayerKind kind, const QString& requested);
    int next_z(chart::LayerKind kind) const;
    QVector<PlotChoice> plot_choices(QVector<QPair<QString, QString>>* alerts) const;
    void update_badges();
    void update_live_demand();                    // (re)subscribes or releases this window's live demand
    BarSeriesPtr shown(BarSeriesPtr s) const { return s; }
    void update_empty_hint();  // tells an empty chart why it is empty (demo mode, no provider, error)
    void on_series(const SeriesKey& k, bool revised);
    void check_triggers();
    void choose_symbol();
    void chart_settings();
    void context_menu(QPoint pos, const QString& what);
    SeriesKey key() const;
    chart::StudyView study_view(const QString& item_id) const;

    AppContext& ctx_;
    QString id_;
    Instrument in_;
    Interval iv_{Interval::D1};
    SessionMode session_{SessionMode::Regular};
    int link_{0};
    bool series_open_{false};
    SeriesKey open_key_;
    chart::ChartView* view_;
    LayerManager* layers_panel_;
    QSplitter* split_;
    QLineEdit* symbol_;
    QComboBox* interval_;
    QToolButton* type_btn_;
    QToolButton* session_btn_;
    QToolButton* live_btn_;
    void retry_gap(Millis from, Millis to);  // the gap block's right-click menu: fetch the range again
    LinkButton* link_btn_;
    QToolButton* search_btn_{nullptr};
    QToolButton* ind_btn_{nullptr};
    bool show_name_{false};
    bool session_button_shown_{true};
    bool can_add_chart_{true};
    QString header_title() const;  // the symbol, plus the company name when Settings -> Charts shows it
    void fill_drawing_menu(QMenu* m);
    QToolButton* layers_btn_;
    QToolButton* draw_btn_;
    QLabel* status_;
    hub::Subscription live_demand_;
    QPair<InstrumentId, int> demand_key_{0, 0};  // what live_demand_ asks for: kept while unchanged
    // The chart draws one of the app's orders, or a bracket being drawn: its live demand asks for the bid and ask too. A
    // drag is checked against them (an option exit's level against the underlying's quote from its broker, a live stop
    // against the market), and a chart's own demand is trades only.
    bool orders_need_quotes_{false};
    void set_orders_need_quotes(bool on);
    QPointer<QWidget> workspace_;
    hub::Subscription feed_sub_;
    // The legend's day's change and the Pre/Post price tag: the quote's previous close and latest price (QuoteService's
    // hold, no demand of its own; the chart's live demand asks for trades and the session bar), held while the series is
    // open.
    history::QuoteWatch quote_hold_;
    hub::Subscription quote_sub_;
    hub::Subscription muted_sub_;
    QStringList muted_names_;  // switched off in the Live symbols panel
    bool live_on_{true};
    bool muted_{false};        // this window's symbol is switched off in the Live symbols panel
    QString last_fetch_error_;
    // A window restored while hidden (a background tab) loads its history when first shown.
    bool defer_load_{false};
    // The symbol a restored window's saved view (a manual price range) belongs to; any other symbol rescales.
    InstrumentId view_for_{0};
    bool load_pending_{false};
    QString feed_state_;
    QTimer repaint_;
    bool repaint_pending_{false};
    QVector<chart::LayerState> model_;  // the window's layers; view_->layers() is the flattened render list
    QHash<int, QString> active_;        // LayerKind -> layer receiving new items
    bool dirty_{false};                 // changed since the setup was loaded or saved
    QVector<QJsonArray> undo_, redo_;
    QHash<QString, int> trigger_seen_;  // trigger item -> last confirmed bar count checked
    QPointer<QWidget> settings_dialog_;
    // Trades (RUNTIME_MODEL.md "Chart trade overlays"): the lease, the chosen account and what the overlay was built for.
    void update_trades_lease();
    void update_trades_button();
    void rebuild_trades(bool force = false);  // skipped while the inputs are unchanged, unless forced
    void choose_trades_account(const QString& key);
    QToolButton* trades_btn_{nullptr};
    trades::TradeHistoryService::Lease trades_lease_;
    QString trades_account_;  // the saved choice (chart_trades_account), maybe not listed
    QString trades_key_;      // symbol, account, config, interval kind and service generation of the overlay shown
    int trades_on_symbol_{-1};
    int trades_builds_{0};
    QTimer trades_refresh_;  // the Portfolio panel's rows changed: the open trades' cards, at most once a second
    QTimer trades_clock_;    // an open trade's card is built again each minute (its time held)
    // Order lines.
    void rebuild_orders();
    void update_orders_chip();
    QToolButton* orders_btn_{nullptr};
    QString orders_account_;  // the chip's choice; "" follows the default
    QTimer orders_refresh_;   // the order service changed: rebuilt once per event-loop turn's burst
    int orders_decimals_{-1};  // the decimals the lines were built with: new bars rebuild only when they change
    QString cancel_sent_ref_;  // the last cancel × sent from this chart: a later refusal of it is shown here
    QSet<QString> placed_refs_;  // the bracket last placed from this chart: a later refusal of it is shown here (B8)
    // × on a bracket's exit while its entry may still fill: why it is refused (B8; after the entry the service's
    // bracket.exit_alone notice is asked instead). Empty when it doesn't apply.
    QString exit_cancel_refusal(const QString& order_ref) const;
    // Bracket drafts (B6).
    void update_bracket_controls();
    QToolButton* bracket_btn_{nullptr};
    QPointer<BracketTicket> bracket_ticket_;
    // Working orders (B7): the move not sent, the prompt, the modify sent and watched until the broker answers, the card,
    // Flatten's wait and the close warning's tick. UI state only: every order change goes through OrderService.
    void order_dragged(const QString& ref, double price);
    void order_drag_done(const QString& ref);
    void order_line_clicked(const QString& ref);
    std::optional<orders::Draft> move_draft() const;
    // The service's issues for the move, and a notice when a limit's new price is already through the market (a working
    // exit or a single order would fill at once): such a move always gets the prompt.
    QVector<orders::Issue> move_issues(const orders::Draft& d) const;
    bool can_modify(const QString& broker, const QString& account) const;
    void show_move_prompt(const QVector<orders::Issue>& issues);
    void place_move_prompt();
    void check_move();     // the move's order is no longer as it was: the move ends
    void check_modify();   // the modify sent: confirmed, or refused (the line is back), said on the status line
    void refresh_card();
    void flatten_step();
    void stop_flatten(const QString& why);
    QString flatten_exits_note() const;  // the exits Flatten already cancelled, for its stop message
    QString flatten_exits_note(const QString& bracket_id) const;
    // Why Flatten would leave part of the position with no exit, or can't size the close: said before anything is cancelled
    // (B8). Empty when it can go ahead.
    QString flatten_blocker(const QString& bracket_id) const;
    QString move_ref_;
    double move_from_{kNaN}, move_to_{kNaN};
    double move_from_limit_{kNaN};  // the order's limit when the move began (a stop-limit's limit moves with its stop)
    double move_from_qty_{kNaN};    // and its quantity
    Millis move_asked_at_{0};       // when the prompt asked (it expires after kMovePromptMs)
    quint64 move_generation_{0};    // the broker connection it asked on (a reconnect ends it)
    QPointer<OrderMovePrompt> move_prompt_;
    QString modify_ref_, modify_new_ref_;  // the order modified and the order the modify made (a replace's new order)
    double modify_to_{kNaN};
    QPointer<BracketCard> card_;
    QString flatten_id_;
    QSet<QString> flatten_sent_;
    QString flatten_refused_;
    QTimer flatten_deadline_;
    QTimer close_clock_;
    QHash<QString, QString> close_notices_;  // bracket id -> the close warning, as last computed
};

}  // namespace swa::ui
