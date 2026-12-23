// SPDX-License-Identifier: Apache-2.0
// swa_chart: the chart window's QPainter view (design §9). All layers share the X scale; layers in
// one pane share its right-hand Y scale (drawings use the main pane's). Renders from snapshots only
// (never touches studies). layers() is the flattened render list that the window maintains.
#pragma once

#include <QDate>
#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <optional>

#include <trading/chart/chart.hpp>

#include "base/types.hpp"
#include "chart/chart_types.hpp"

namespace swa::chart {

struct Theme {
    QColor bg{19, 23, 34}, grid{42, 46, 57}, text{178, 181, 190}, axis_bg{19, 23, 34}, crosshair{120, 123, 134},
        border{54, 58, 69}, label_bg{54, 60, 78}, accent{41, 98, 255};
    bool dark{true};
    static Theme dark_theme();
    static Theme light_theme();
};

struct StudyView {
    const trading::chart::OutputModel* model{nullptr};
    const trading::chart::StudyDescriptor* desc{nullptr};
    QStringList notices;
    QString error;
    bool suspended{false};
    bool running{false};
};

// The latest price outside regular hours, from the quote (owner request 2026-12-18): an orange tag on the price axis with
// a Pre or Post tab, and a dotted line when ChartConfig::extended_price_line is on.
enum class ExtendedPhase { None, Pre, Post };
struct ExtendedPrice {
    ExtendedPhase phase{ExtendedPhase::None};
    double price{kNaN};
    Millis time{0};         // of the trade
    bool on_chart{false};   // the chart's own bars include it (extended-hours intraday): the tag replaces the last-price tag
    bool shown() const { return phase != ExtendedPhase::None && std::isfinite(price); }
    bool operator==(const ExtendedPrice& o) const {
        return phase == o.phase && time == o.time && on_chart == o.on_chart && (price == o.price || (!shown() && !o.shown()));
    }
};

struct TriggerHit {
    QString layer;
    int index{0};
    Millis time{0};
    QString message;
};

class ChartView : public QWidget {
    Q_OBJECT
public:
    explicit ChartView(QWidget* parent = nullptr);

    using StudyLookup = std::function<StudyView(const QString& layer)>;
    void set_study_lookup(StudyLookup f) { lookup_ = std::move(f); }
    void set_theme(const Theme& t);
    const Theme& theme() const { return theme_; }
    // Settings -> Display: whether the chart says how many source bars outside its session it hides.
    void set_show_outside_hours(bool on);
    bool show_outside_hours() const { return show_outside_hours_; }
    // The series' notice, with the hidden-bars note when enabled ("" when there is nothing to say).
    QString notice_text() const;
    void set_series(BarSeriesPtr s, bool keep_view = true);
    BarSeriesPtr series() const { return series_; }
    const QVector<BarRec>& display_bars() const { return bars_; }
    void set_config(const ChartConfig& c);
    const ChartConfig& config() const { return cfg_; }
    // An empty title draws no "title · interval" head: the values start the line.
    void set_header(const QString& title, const QString& currency_label, Interval iv, int decimals);
    const QString& header_title() const { return title_; }
    const QStringList& badges() const { return badges_; }
    void set_badges(const QStringList& b);
    // Shown instead of "No data in the store yet" when the window knows why there is no data.
    void set_empty_hint(const QString& hint) {
        if (hint == empty_hint_) return;
        empty_hint_ = hint;
        invalidate();
    }
    QString empty_hint() const { return empty_hint_; }
    // Runs of slots without data (design §6.4): the series holds a placeholder for every slot of
    // trading time with no bar, so a hole keeps its width on the time axis. Each run is drawn as a
    // hatched band saying there is no data from the provider for those slots.
    struct DataGap {
        int first{0}, last{0};  // display indices
        Millis from{0}, to{0};
        Millis trading{0};      // trading time without data
    };
    QVector<DataGap> data_gaps() const;
    // The gap block under a point of the chart (right-click), if any.
    std::optional<DataGap> gap_at(const QPoint& p) const;
    QVector<LayerState>& layers() { return layers_; }
    void layers_changed();
    QVector<Drawing>& drawings() { return drawings_; }
    void drawings_changed();
    void set_drawings_read_only(bool ro, const QString& reason);
    // Drawings layer that receives new drawings (the window keeps it current).
    void set_drawing_target(const QString& layer_id) { drawing_target_ = layer_id; }
    // Base-currency mode: converts a quoted price at time t to the displayed domain (NaN = no rate).
    void set_price_converter(std::function<double(Millis t, double price)> f) { convert_ = std::move(f); }
    // The day's change in the legend. Each bar's trading date in exchange time (the window gives the market calendar's;
    // without one, the New York date), and the quote's previous close for one session: the close before `session`, as
    // the watchlist shows it (NaN clears it). A session without it takes the last regular-hours close before it from
    // the bars.
    void set_trading_date(std::function<QDate(Millis t)> f);
    void set_previous_close(const QDate& session, double close);
    // The change from the previous session's close to display bar `i`'s close, in percent. NaN when unknown: a
    // placeholder, no earlier session in the bars, weekly or monthly bars, and Renko and Kagi (bricks, not bars).
    double day_change(int i) const;
    // The Pre/Post price tag (ExtendedPrice; phase None clears it). While shown and the newest bar is in view, the main
    // pane's auto-scale keeps its price in range.
    void set_extended_price(const ExtendedPrice& e);
    const ExtendedPrice& extended_price() const { return ext_; }
    QColor extended_colour() const;  // the tag's orange, per theme: kept apart from the open-trade amber
    void set_tool(DrawTool t);
    DrawTool tool() const { return tool_; }
    void set_magnet(bool on) { magnet_ = on; }
    bool magnet() const { return magnet_; }
    void scroll_to_latest();
    // Reset Axis: the latest bar at the right, the default bar spacing (zoom 1), every pane back to
    // auto-scale, and the main pane scaled so the visible bars fill its centre 75%.
    void reset_axes();
    static constexpr double kDefaultSpacing = 8.0;
    static constexpr double kResetFit = 0.75;
    void go_to_time(Millis t);
    void zoom(double factor, double anchor_x = -1);
    void invalidate();
    QJsonObject view_state() const;
    void restore_view_state(const QJsonObject& o);
    int pane_for_new_layer();
    void remove_unused_panes();
    QVector<int> pane_ids() const;
    double renko_box() const { return renko_box_; }
    // Trigger evaluation results (for the Trigger Events panel).
    QVector<TriggerHit> trigger_hits(const QString& layer_id);
    // Render-command log (tests assert on it rather than on pixels; NTF §11.1).
    void set_render_log(bool on) { log_enabled_ = on; }
    QStringList render_log() const { return log_; }
    QPair<int, int> visible_range() const;
    QString selected_drawing() const { return selected_; }
    void select_drawing(const QString& uid);
    bool y_auto(int pane) const;
    int price_axis_width() const { return axis_w_; }
    int price_decimals() const { return decimals_; }
    int time_axis_height() const { return xaxis_h_; }
    // Every pane back to automatic scaling (another symbol's prices make a manual range meaningless).
    void auto_scale_all();
    double bar_spacing() const { return spacing_; }
    // An indicator's main input values for its legend, as commercial apps show them after the name
    // (e.g. "14 close" for an EMA): numbers, sources and option choices outside style-like groups.
    static QString input_summary(const trading::chart::StudyDescriptor& desc, const QJsonObject& inputs);
    // A read-only legend (the watchlist's chart, decision 0022 D5b): each indicator's name and values, with no eye, gear or ×
    // drawn or hit, and no settings request from a double-click on the legend or a plotted line. Chart windows never set it.
    void set_legend_read_only(bool on);
    bool legend_read_only() const { return legend_ro_; }
    // Legend hit areas, for tests and the window: the item under a point, and which part.
    enum class LegendPart { None, Text, Eye, Settings, Remove };
    QPair<QString, LegendPart> legend_at(const QPoint& p) const;

    // Trades (decision 0016, C3). The window hands over what its Trades layer draws; the layer's visibility, z-order,
    // opacity and `config` (TradesConfig) come with the layers. Setting it redraws the chart, unless only the cards' text
    // changed (an open trade's mark): then only the hover pass repaints. The hovered trade stays hovered (by its id).
    void set_trade_overlay(TradeOverlay o);
    const TradeOverlay& trade_overlay() const { return trades_; }
    // The trade under a point (an index in trade_overlay().trades), from the last paint's geometry: within 8 px of a mark
    // or 5 px of a line. -1 when none, and always while the Trades layer is hidden.
    int trade_at(const QPoint& p) const;
    int hovered_trade() const { return hover_; }
    // The hovered trade's card as drawn (title, account, fills, figures, notes), and where it was drawn (tests).
    QStringList trade_card_text(int trade) const;
    QRect trade_card_rect() const { return card_rect_; }
    // What the hover pass drew last (tests): "hover trade <i> labels <n> badge <0|1>".
    QStringList overlay_log() const { return overlay_log_; }
    // A colour role as this theme and the chart's colours draw it.
    QColor trade_colour(TradeColourRole r) const;

    // Order lines (bracket plan B5, decision 0018): the working orders of the chart's symbol in its trading account, on the
    // main pane, above every layer. Drawn in the cached pass; they never change the price scale.
    void set_order_overlay(OrderOverlay o);
    const OrderOverlay& order_overlay() const { return orders_; }
    // What is under a point, from the last paint: a line's × (cancel), its grip, its tag, or the line itself (within 4 px).
    enum class OrderPart { None, Line, Tag, Grip, Close };
    struct OrderHit {
        int line{-1};       // in order_overlay().lines, as last painted
        QString order_ref;  // the order hit: what a click acts on (never the index, which a new overlay can reuse)
        OrderPart part{OrderPart::None};
    };
    OrderHit order_at(const QPoint& p) const;
    // Where a line's tag and its parts were drawn (tests); empty when not drawn.
    QRectF order_tag_rect(int line) const;
    QRectF order_grip_rect(int line) const;
    QRectF order_close_rect(int line) const;
    // Placing a bracket (B6). The Bracket tool: while it is on, a ghost line follows the pointer over the main pane and a
    // left click there emits bracket_tool_clicked with its price. Draft lines (OrderLine::draft) are drawn with no tag and
    // are dragged by the line: order_drag_moved while the pointer moves, order_drag_finished on release.
    // Working lines (B7): a line with a grip is dragged by its tag or its grip (never the line itself, which a pan crosses),
    // once the pointer has moved kOrderDragStart px; a release before that is a click (order_clicked). A click on the tag of
    // any other line of the app's (an open position, a held exit) is order_clicked too. A drag ends, with no
    // order_drag_finished, when its line goes or loses its grip (the order filled or changed under it).
    static constexpr int kOrderDragStart = 4;
    void set_bracket_tool(bool on);
    bool bracket_tool() const { return bracket_tool_; }
    // The price at a point in the main pane's plot, in the chart's own prices; none outside it or with a price converter.
    std::optional<double> price_at(const QPoint& pt) const;
    bool dragging_order() const { return drag_ == Drag::OrderLine; }
    QString dragging_ref() const { return drag_ == Drag::OrderLine ? drag_ref_ : QString(); }
    // Ends an order line's drag with no signal: the pointer's later moves and its release do nothing (B7: a move the
    // window ended, by Esc, Undo or a change of the order, never comes back in the same drag).
    void cancel_order_drag();

Q_SIGNALS:
    // Indicator legend and plots: double-click the legend or a plotted line, or click the gear,
    // to edit settings; the eye shows/hides the indicator; the cross removes it.
    void item_settings_requested(QString item_id);
    void item_visibility_toggled(QString item_id);
    void item_remove_requested(QString item_id);
    void needs_backfill();
    void drawing_created(swa::chart::Drawing d);
    void drawing_modified(swa::chart::Drawing d, swa::chart::Drawing before);
    void drawing_deleted(QString uid);
    void drawing_edit_requested(QString uid);
    void tool_finished();
    void context_menu(QPoint global_pos, QString layer_id);
    // × on an order line's tag (B5): the window cancels it through the normal cancel.
    void order_cancel_requested(QString order_ref);
    void bracket_tool_clicked(double price);
    void order_drag_moved(QString order_ref, double price);
    void order_drag_finished(QString order_ref);
    void order_clicked(QString order_ref);  // B7: a click (no drag) on an app line's tag or grip
    void order_drag_cancelled(QString order_ref);  // B7: another button pressed during an order line's drag ended it
    void escape_pressed();  // an Esc the view didn't use (no drawing tool to leave, no selection to clear)
    void bracket_tool_changed(bool on);
    void crosshair_moved(int index, Millis time);
    void view_changed();

protected:
    void changeEvent(QEvent* e) override;
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void leaveEvent(QEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;

private:
    struct Pane {
        int id{0};
        double weight{1.0};
        bool auto_scale{true};
        double fit{0};  // auto-scale: share of the pane the data fills (0 = default 8% margins)
        bool log{false};
        double min{0}, max{1};
        bool fixed{false};
        double fixed_min{0}, fixed_max{100};
        QRect plot;  // computed
        QRect axis;
        double vmin{0}, vmax{1};  // effective range used for drawing
    };
    // geometry & mapping
    void layout_panes();
    Pane* pane(int id);
    const Pane* pane(int id) const;
    Pane* pane_at(const QPoint& p);
    double x_of(double index) const;
    double index_at(double x) const;
    double index_of_time(Millis t) const;
    Millis time_of_index(double index) const;
    double x_of_time(Millis t) const;
    Millis time_at(double x) const;
    double y_of(const Pane& p, double v) const;
    double value_at(const Pane& p, double y) const;
    void compute_ranges();
    void rebuild_display();
    void render_gaps(QPainter& p);
    void render_extended_hours(QPainter& p, const Pane& pane);
    // rendering
    void render(QPainter& p);
    void render_grid(QPainter& p, const Pane& pane);
    void render_chart_layer(QPainter& p, const Pane& pane, const LayerState& l);
    void render_volume_layer(QPainter& p, const Pane& pane, const LayerState& l);
    void render_indicator_layer(QPainter& p, const Pane& pane, const LayerState& l, int study_pane);
    void render_trigger_layer(QPainter& p, const Pane& pane, const LayerState& l);
    void render_drawings_layer(QPainter& p, const Pane& pane, const LayerState& l);
    void render_trades_layer(QPainter& p, const Pane& pane, const LayerState& l);
    void render_trade_hover(QPainter& p);
    void render_trade_card(QPainter& p, int trade, const QRect& plot);
    void draw_trade_mark(QPainter& p, int geo);
    QRectF trade_label_rect(int geo, bool left = false) const;  // a mark's label: right (or left) of the marker, label font
    QStringList trade_outside_notes(int trade) const;  // "Filled 17:42 ET, outside this chart's session" (O9)
    // Fill items: an indicator-layer entry whose config holds {"fill": {centre, outlier, above, below}}.
    static bool is_fill(const LayerState& l);
    bool chart_visible() const;  // the chart layer is shown (it may be hidden; its axis still applies)
    struct LineRef {
        const std::vector<double>* values{nullptr};
        double level{0};
        bool is_level{false};
        int offset{0};
        double at(int display_index) const;  // NaN when missing
    };
    std::optional<LineRef> line_ref(const QJsonObject& ref) const;
    void render_fill_item(QPainter& p, const Pane& pane, const LayerState& f);
    void render_y_axis(QPainter& p, const Pane& pane);
    void render_x_axis(QPainter& p);
    void render_overlay(QPainter& p);
    void render_drawing(QPainter& p, const Pane& pane, const Drawing& d, bool selected);
    QVector<QPointF> drawing_points(const Pane& pane, const Drawing& d) const;
    // data helpers
    double source_value(const BarRec& b) const;
    QVector<double> operand_values(const Operand& op) const;
    void trigger_marks(const LayerState& l, QVector<char>& marks, QVector<char>& holds);
    std::optional<int> study_pane_for(const LayerState& l) const;
    // interaction helpers
    QString hit_drawing(const QPoint& p, int* handle) const;
    QString hit_indicator_plot(const QPoint& p) const;  // an indicator whose plotted line passes near p
    struct LegendRow {
        QString item;
        QRect text, eye, gear, close;
    };
    QVector<LegendRow> legend_rows_;  // filled while painting the overlay
    Anchor anchor_at(const QPoint& p, bool snap) const;
    void push_log(const QString& s);

    StudyLookup lookup_;
    Theme theme_ = Theme::dark_theme();
    BarSeriesPtr series_;
    QVector<BarRec> bars_;     // display bars (after chart-type transform)
    QVector<Millis> times_;    // bar open times of display bars
    bool time_axis_{true};
    double renko_box_{0};
    ChartConfig cfg_;
    QString title_, currency_label_;
    Interval interval_{Interval::D1};
    int decimals_{2};
    QStringList badges_;
    QString empty_hint_;
    QVector<LayerState> layers_;
    QVector<Drawing> drawings_;
    QString drawing_target_;
    bool drawings_ro_{false};
    bool legend_ro_{false};
    QString drawings_ro_reason_;
    std::function<double(Millis, double)> convert_;
    std::function<QDate(Millis)> trading_date_;  // set_trading_date
    QDate trading_date(Millis t) const;
    QDate prev_close_session_;                  // set_previous_close
    double prev_close_{kNaN};
    ExtendedPrice ext_;                         // set_extended_price
    double extended_value() const;              // ext_'s price in the displayed domain; NaN when not shown
    QVector<Pane> panes_;
    QHash<QString, int> layer_pane_;  // "layer:study_pane" -> window pane id
    double spacing_{kDefaultSpacing};
    double right_offset_{5.0};  // in bars
    int axis_w_{72}, xaxis_h_{24};
    bool show_outside_hours_{false};
    int line_h_{16};  // one line of text in the chart's font (axis labels, legend rows)
    void update_metrics();  // axis sizes and line height from the font (Settings -> Display)
    void update_axis_width();  // price axis width from the font, the bars' price range and decimals_
    // interaction
    DrawTool tool_{DrawTool::None};
    bool magnet_{true};
    QVector<Anchor> pending_;
    QPoint mouse_{-1, -1};
    bool mouse_in_{false};
    enum class Drag { None, Pan, YAxis, XAxis, Separator, MoveDrawing, Handle, OrderLine } drag_{Drag::None};
    QPoint press_pos_;
    double press_offset_{0}, press_spacing_{0};
    int drag_pane_{0};
    double press_min_{0}, press_max_{0};
    static constexpr int kVerticalPanThreshold = 8;  // px of vertical drag before a pane leaves auto-scale
    int sep_index_{-1};
    QString selected_;
    int handle_{-1};
    Drawing drag_orig_;
    QImage cache_;
    bool cache_valid_{false};
    bool log_enabled_{false};
    QStringList log_;
    QElapsedTimer backfill_timer_;
    // Trades: the overlay (a render copy, RUNTIME_MODEL.md "Chart trade overlays"), and what the last paint placed. The
    // geometry is cleared at each paint and filled only while the layer is shown, so a hidden layer finds nothing.
    TradeOverlay trades_;
    struct MarkGeo {
        int mark{0};
        int bar{-1};          // its display bar; -1 before the loaded bars (placed by extrapolation, not drawn)
        bool above{false};
        double off{0};        // px from the wick to the marker's near edge (its stack slot)
        QPointF c;            // the marker's centre
        QPointF end;          // where lines join it: the tick for a stock, the marker for an option
        double s{4};          // half-size
        bool shown{false};    // drawn (in view, on a bar, and among the first three of its stack)
        bool outside{false};  // on the nearest bar: no bar's span holds its time (O9)
        QRectF label;         // its label's place (empty: none)
    };
    struct LinkGeo {
        int trade{0};
        QPointF a, b;
    };
    struct BadgeGeo {
        int trade{0};
        QRectF r;
        QString text;
        TradeColourRole role{TradeColourRole::Scratch};
    };
    struct TradesGeo {
        bool shown{false};
        double opacity{1};
        TradesConfig cfg;
        QVector<MarkGeo> marks;
        QVector<int> by_mark;  // TradeOverlay::marks index -> marks index, -1 when not placed
        QVector<LinkGeo> links;
        QVector<BadgeGeo> badges;
        QVector<QPair<int, QLineF>> open_lines;  // trade, line
        QVector<QPair<double, double>> axis_tags;  // y, price
    } trade_geo_;
    int hover_{-1};
    QRect card_rect_;
    QStringList overlay_log_;
    // Order lines: the overlay (a render copy) and what the last paint placed, cleared at each paint.
    OrderOverlay orders_;
    struct OrderGeo {
        int line{0};
        QString order_ref;
        double y{0};
        QLineF seg;
        QRectF tag, grip, close;
    };
    QVector<OrderGeo> order_geo_;
    QVector<QPair<double, int>> order_axis_tags_;  // y, line
    QVector<double> order_axis_prices_;            // each axis tag's price, as the line is drawn (converted)
    QString close_pressed_;     // × pressed on this order: cancelled on release over the same ×
    qint64 close_sent_at_{0};   // when × last asked for a cancel: presses just after are ignored (a triple click)
    bool bracket_tool_{false};  // B6: the ghost line follows the pointer; a click drops the entry
    QString drag_ref_;          // the draft or working line being dragged (Drag::OrderLine), by ref
    bool drag_armed_{false};    // the drag has moved its line: a working line's waits for kOrderDragStart px (B7)
    QString tag_pressed_;       // a press on a tag that doesn't drag: order_clicked on release over the same tag (B7)
    bool menu_blocked_{false};  // the right press that ended an order drag opens no menu (B7)
    void render_bracket_ghost(QPainter& p);
    void render_order_lines(QPainter& p, const Pane& pane);
    const OrderGeo* order_geo(int line) const;
};

}  // namespace swa::chart
