// SPDX-License-Identifier: Apache-2.0
// swa_chart: chart configuration, layer model, drawings and trigger rules (design §10, §11, §14, §15).
#pragma once

#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <optional>

#include "base/types.hpp"

namespace swa::chart {

enum class ChartType { Bars, Candles, HollowCandles, VolumeCandles, Line, SteppedLine, HeikinAshi, Renko, Kagi };
QString chart_type_name(ChartType t);
QString chart_type_key(ChartType t);
std::optional<ChartType> chart_type_from(const QString& key);
QVector<ChartType> all_chart_types();
inline bool time_aligned(ChartType t) { return t != ChartType::Renko && t != ChartType::Kagi; }

struct ChartConfig {
    ChartType type{ChartType::Candles};
    QColor up{38, 166, 154}, down{239, 83, 80};
    QColor wick_up{38, 166, 154}, wick_down{239, 83, 80};
    QColor border_up{38, 166, 154}, border_down{239, 83, 80};
    QColor line{41, 98, 255};
    QString line_source{"close"};  // close open high low hl2 hlc3 ohlc4
    double renko_box{0};           // 0 = ATR(renko_atr) computed once at load
    int renko_atr{14};
    bool renko_high_low{false};
    double kagi_pct{4.0};
    double kagi_amount{0};         // fixed reversal; 0 = percent
    bool indicators_on_chart_data{false};  // HA: compute indicators on HA values
    bool last_price_line{true};
    bool prev_close_line{false};
    bool extended_price_line{true};  // the dotted line at the Pre/Post price (its axis tag always shows)
    bool show_gaps{false};
    int precision{-1};
    QJsonObject to_json() const;
    static ChartConfig from_json(const QJsonObject& o);
};

// Trades: the one fixed layer per window that draws the chosen account's trades on the symbol (0016, O5).
enum class LayerKind { Chart, Volume, Indicator, Trigger, Drawings, Trades };
QString layer_kind_name(LayerKind k);
LayerKind layer_kind_from(const QString& key);

// One indicator or trigger inside an Indicator or Trigger layer (drawings live in ChartView's
// drawing list, owned by their layer through Drawing::layer).
struct LayerItem {
    QString id;          // unique within the window; studies are keyed by it
    QString name;
    QString icon;
    bool visible{true};
    int pane{0};         // indicators: window pane (0 = main pane)
    QString script;      // indicator script id
    QJsonObject inputs;  // indicator input_overrides_json
    QJsonObject style;   // indicator per-output visibility/colour/width overrides
    // trigger: {"rule": ...}
    // fill (an indicator-layer item with no script): {"fill": {"centre": {"item", "plot"},
    //   "outlier": {"item", "plot"}, "above": colour, "below": colour}} — shades between two
    //   plotted lines or levels: "above" where the outlier is above the centre, "below" elsewhere
    QJsonObject config;
    bool is_fill() const { return config.contains("fill"); }
    QJsonObject to_json() const;
    static LayerItem from_json(const QJsonObject& o);
};

// A layer of a window (design §10). Indicator layers hold indicators, Trigger layers hold triggers
// and Drawings layers hold drawings; Chart and Volume layers hold their own settings. ChartView
// renders a flattened list in which each indicator or trigger item is one entry (`items` empty).
struct LayerState {
    QString id;  // stable within the workspace
    LayerKind kind{LayerKind::Indicator};
    QString name;
    QString icon;  // icon id from the bundled set
    bool visible{true};
    int z{0};
    double opacity{1.0};
    bool locked{false};
    int pane{0};  // 0 = main pane
    QJsonObject style;   // per-output visibility/colour/width overrides, volume options, ...
    QJsonObject inputs;  // indicator input_overrides_json
    QString script;      // indicator script id
    QJsonObject config;  // trigger rule (flattened entries)
    QVector<LayerItem> items;  // Indicator and Trigger layers
    QJsonObject to_json() const;
    static LayerState from_json(const QJsonObject& o);
};

// ---------------------------------------------------------------- drawings (design §15)
enum class DrawTool {
    None, TrendLine, Ray, ExtendedLine, HorizontalLine, HorizontalRay, VerticalLine, Rectangle, ParallelChannel,
    Fibonacci, Text, Arrow, Measure
};
QString draw_tool_name(DrawTool t);
QString draw_tool_key(DrawTool t);
std::optional<DrawTool> draw_tool_from(const QString& key);
int draw_tool_points(DrawTool t);  // clicks needed

// Drawings use the window's shared axes only: time on the X axis (mapped through brick times on
// Renko/Kagi) and the quoted price on the main pane's Y axis.
struct Anchor {
    Millis t{0};      // UTC timestamp
    double price{0};  // quoted price domain
};

// One Fibonacci level: a fraction of the range between the two points (0 = the second point,
// 1 = the first), its line colour, and whether the band up to the next level is filled.
struct FibLevel {
    double value{0};
    QColor color;
    bool fill{true};
    bool operator==(const FibLevel&) const = default;
};
QVector<FibLevel> default_fib_levels();
QColor fib_palette_colour(int index);  // the colours new levels cycle through

struct Drawing {
    qint64 db_id{0};
    QString uid;
    DrawTool tool{DrawTool::TrendLine};
    QVector<Anchor> anchors;
    QColor color{41, 98, 255};
    double width{1.5};
    int line_style{0};  // 0 solid 1 dashed 2 dotted
    QColor fill{41, 98, 255, 40};
    QString text;
    int font_size{11};
    bool locked{false};
    int z{0};
    QString layer;         // owning drawings layer id
    QString show_on{"all"};  // all | this | le | ge
    QString interval;      // interval the drawing was made on (for show_on)
    QVector<FibLevel> fib_levels = default_fib_levels();
    bool fib_fill{false};       // shade the bands between levels (each in its lower level's colour)
    int fib_fill_opacity{15};  // %
    QJsonObject to_json() const;
    static Drawing from_json(const QJsonObject& o);
    bool visible_on(Interval iv) const;
};

// ---------------------------------------------------------------- triggers (design §14)
struct Operand {
    QString kind{"price"};  // price | plot | const
    QString field{"close"};
    QString layer;          // plot: indicator layer id
    quint64 plot{0};        // plot id within the layer
    double value{0};
    QJsonObject to_json() const;
    static Operand from_json(const QJsonObject& o);
    QString describe() const;
};

enum class TriggerOp { CrossesAbove, CrossesBelow, Greater, Less, GreaterEq, LessEq, InsideRange, OutsideRange };
QString trigger_op_name(TriggerOp op);
QString trigger_op_key(TriggerOp op);
std::optional<TriggerOp> trigger_op_from(const QString& key);

struct TriggerRule {
    QString source{"rule"};  // rule | alert
    Operand a, b, b2;
    TriggerOp op{TriggerOp::CrossesAbove};
    QString alert_layer;     // alert source: indicator layer id
    QString alert_key;       // alert condition key
    QString frequency{"once_per_bar_close"};  // once_per_bar_close | once_per_bar
    QString marker{"triangle_up"};
    QString position{"below"};  // above | below | price
    QColor color{255, 152, 0};
    bool background{false};
    bool label{true};
    QString message{"{{ticker}}: condition met"};
    bool notify{false};
    bool sound{false};
    QJsonObject to_json() const;
    static TriggerRule from_json(const QJsonObject& o);
    QString describe() const;
};

// Values for a rule operand per display bar (NaN = missing).
using SeriesValues = QVector<double>;
// Evaluates a rule over aligned operand series using NTF signals semantics: cross_above(a, b) is
// a > b and a[1] <= b[1]; comparisons need both values; missing -> false (no marker).
QVector<char> evaluate_rule(const TriggerRule& r, const SeriesValues& a, const SeriesValues& b, const SeriesValues& b2);
// "Becomes true" edges of a holding condition.
QVector<char> edges(const QVector<char>& holds);

QString new_uid(const QString& prefix);

// ---------------------------------------------------------------- trades (decision 0016, C3)
// The Trades layer's `config` (O5): {"mode": "all"|"today", "stocks", "options", "lines", "text": "always"|"hover"}.
// Off is the layer hidden, not a mode. A missing key, or a value it doesn't know, takes its default.
struct TradesConfig {
    bool today{false};
    bool stocks{true}, options{true}, lines{true};
    bool text_hover{false};  // labels and badges only for the trade under the pointer
    QJsonObject to_json() const;
    static TradesConfig from_json(const QJsonObject& o);
    bool operator==(const TradesConfig&) const = default;
};

// What the trades are drawn in. The view resolves each role from its theme and ChartConfig when it paints (O6): a buy or a
// sell (the marks), a trade's result (lines and badges: the up and down colours), and an open trade (amber).
enum class TradeColourRole : std::uint8_t { Buy, Sell, Win, Loss, Scratch, Open };

// One fill of a trade on the chart (one leg: a fill through zero is two marks, one per trade).
struct TradeMark {
    int trade{0};        // in TradeOverlay::trades
    int leg{0};          // the trade's leg (Trade::legs order)
    Millis time{0};      // where it goes: the fill's time on an intraday chart, noon New York of its trading day on others
    double price{kNaN};  // a stock fill's price (its tick); NaN for an option
    bool option{false};  // a diamond, else a triangle
    bool buy{true};      // its colour
    bool opening{true};  // filled, else hollow
    bool expiry{false};  // the estimated close at expiry (D3, D17): dashed and hollow
    bool above{false};   // above the bar: a stock sell, and every mark of a bearish option trade
    bool ring{false};    // an amber ring: an opening mark of an open option trade (O8)
    QString label;       // "582C ×10 @ 3.10", "100", "Expired (est.)"
    QString filled_et;   // "17:42", for the card's note when the fill is outside the chart's bars (O9)
};

// A FIFO match: a line from an opening mark to the closing mark it was matched to (indices in TradeOverlay::marks).
struct TradeLink {
    int trade{0};
    int from{0}, to{0};
};

// A closed trade's net and hold, beside its last closing mark (O7).
struct TradeBadge {
    int trade{0};
    int mark{0};
    QString text;  // "+$587.00 · 40m"
    TradeColourRole role{TradeColourRole::Scratch};
};

// An open stock trade's average open price: an amber dashed line from its first opening fill to the right edge, and a tag
// on the price axis (O8).
struct OpenLine {
    int trade{0};
    Millis from{0};
    double price{0};
};

// The hover card's text, built with the trade (the view adds the notes it alone knows: a fill outside the chart's bars).
// The fill table's header and rows are columns separated by tabs: role, time, side, quantity, price, and for an option the
// underlying at the fill.
struct TradeCard {
    QString title;        // "SPY 582C 0DTE · Long call · Closed"
    QString account;      // "PAPER · DU•••123 · IB"
    QString fill_header;  // "\tTime (ET)\tSide\tQty\tPrice\tSPY at fill"
    QStringList fills;    // one per fill: "Entry\t10:02:30\tBUY\t5\t2.00\t581.12 mid"
    QStringList figures;  // hold, gross, fees and net; or what is open
    QStringList notes;
};

struct OverlayTrade {
    QString id;  // stable across rebuilds: the account and the first fill
    TradeColourRole result{TradeColourRole::Scratch};  // its lines: the net, or an open trade's realised part
    bool option{false};
    bool open{false};
    TradeCard card;
};

// Everything the Trades layer draws for one chart: plain data, no trade logic (ui::chart_trades builds it).
struct TradeOverlay {
    QVector<OverlayTrade> trades;
    QVector<TradeMark> marks;  // by time
    QVector<TradeLink> links;
    QVector<TradeBadge> badges;
    QVector<OpenLine> open_lines;
};

// ---------------------------------------------------------------- order lines (bracket plan B5, decision 0018)
// What a chart draws for the orders of its symbol in its trading account: plain data, no order logic (ui::chart_orders
// builds it from the order service). Lines never change the price scale.
// Position (B7): a bracket's filled entry, drawn as the open-position line (amber, dashed) while its exits work.
enum class OrderLineRole : std::uint8_t { Single, Entry, TakeProfit, StopLoss, Position };

struct OrderLine {
    QString order_ref;  // the app's ref; an outside order's "ext:…" ref
    OrderLineRole role{OrderLineRole::Single};
    double price{kNaN};  // where the line is: a limit's price, a stop's (or stop-limit's) stop
    bool buy{true};
    // Its colour (O6): an entry or a single order in its side's colour, the target in the win colour, the stop in the loss
    // colour.
    TradeColourRole colour{TradeColourRole::Buy};
    bool outside{false};      // placed outside the app: dimmed, no grip, no ×
    bool draft{false};        // not sent yet (B6): a dashed line alone, with no tag (text, pnl and state aren't drawn)
    bool grip{false};         // drawn with a drag grip: a working line that can be dragged to modify its order (B7)
    bool cancellable{false};  // × on its tag cancels it, through the normal cancel
    QString text;             // "TP SELL LMT 100 585.50"
    QString pnl;              // "+$202.00 · 2.0R" at this level; empty: none
    QString state;            // "HELD", "PENDING CANCEL", ...; empty: none (an exit at work)
    QString flag;             // "Position 40, exits for 100": a bracket whose exits are more than the position
    // A line moved and not yet sent, or sent and not yet confirmed (B7): where the order was, drawn as a faint ghost line
    // with `was_text` ("old stop 582.50"). NaN: none.
    double was{kNaN};
    QString was_text;
};

struct OrderOverlay {
    QVector<OrderLine> lines;
    bool operator==(const OrderOverlay& o) const;
};

}  // namespace swa::chart
