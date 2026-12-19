// SPDX-License-Identifier: Apache-2.0
#include "chart/chart_types.hpp"

#include <QUuid>

#include <algorithm>
#include <cmath>

namespace swa::chart {

QString new_uid(const QString& prefix) { return prefix + "-" + QUuid::createUuid().toString(QUuid::Id128).left(10); }

QVector<ChartType> all_chart_types() {
    return {ChartType::Bars, ChartType::Candles, ChartType::HollowCandles, ChartType::VolumeCandles, ChartType::Line,
            ChartType::SteppedLine, ChartType::HeikinAshi, ChartType::Renko, ChartType::Kagi};
}

QString chart_type_name(ChartType t) {
    switch (t) {
        case ChartType::Bars: return "Bars";
        case ChartType::Candles: return "Candles";
        case ChartType::HollowCandles: return "Hollow Candles";
        case ChartType::VolumeCandles: return "Volume Candles";
        case ChartType::Line: return "Line";
        case ChartType::SteppedLine: return "Stepped Line";
        case ChartType::HeikinAshi: return "Heikin Ashi";
        case ChartType::Renko: return "Renko";
        case ChartType::Kagi: return "Kagi";
    }
    return "Candles";
}

QString chart_type_key(ChartType t) {
    switch (t) {
        case ChartType::Bars: return "bars";
        case ChartType::Candles: return "candles";
        case ChartType::HollowCandles: return "hollow";
        case ChartType::VolumeCandles: return "volume_candles";
        case ChartType::Line: return "line";
        case ChartType::SteppedLine: return "step_line";
        case ChartType::HeikinAshi: return "heikin_ashi";
        case ChartType::Renko: return "renko";
        case ChartType::Kagi: return "kagi";
    }
    return "candles";
}

std::optional<ChartType> chart_type_from(const QString& key) {
    for (auto t : all_chart_types())
        if (chart_type_key(t) == key) return t;
    return std::nullopt;
}

namespace {
QString col(const QColor& c) { return c.name(QColor::HexArgb); }
QColor col(const QJsonValue& v, const QColor& d) {
    const QColor c(v.toString());
    return c.isValid() ? c : d;
}
}  // namespace

QJsonObject ChartConfig::to_json() const {
    return QJsonObject{{"type", chart_type_key(type)}, {"up", col(up)}, {"down", col(down)}, {"wick_up", col(wick_up)},
                       {"wick_down", col(wick_down)}, {"border_up", col(border_up)}, {"border_down", col(border_down)},
                       {"line", col(line)}, {"line_source", line_source}, {"renko_box", renko_box}, {"renko_atr", renko_atr},
                       {"renko_high_low", renko_high_low}, {"kagi_pct", kagi_pct}, {"kagi_amount", kagi_amount},
                       {"indicators_on_chart_data", indicators_on_chart_data}, {"last_price_line", last_price_line},
                       {"prev_close_line", prev_close_line}, {"extended_price_line", extended_price_line}, {"show_gaps", show_gaps},
                       {"precision", precision}};
}

ChartConfig ChartConfig::from_json(const QJsonObject& o) {
    ChartConfig c;
    c.type = chart_type_from(o["type"].toString()).value_or(ChartType::Candles);
    c.up = col(o["up"], c.up);
    c.down = col(o["down"], c.down);
    c.wick_up = col(o["wick_up"], c.wick_up);
    c.wick_down = col(o["wick_down"], c.wick_down);
    c.border_up = col(o["border_up"], c.border_up);
    c.border_down = col(o["border_down"], c.border_down);
    c.line = col(o["line"], c.line);
    c.line_source = o["line_source"].toString(c.line_source);
    c.renko_box = o["renko_box"].toDouble(c.renko_box);
    c.renko_atr = o["renko_atr"].toInt(c.renko_atr);
    c.renko_high_low = o["renko_high_low"].toBool(c.renko_high_low);
    c.kagi_pct = o["kagi_pct"].toDouble(c.kagi_pct);
    c.kagi_amount = o["kagi_amount"].toDouble(c.kagi_amount);
    c.indicators_on_chart_data = o["indicators_on_chart_data"].toBool(false);
    c.last_price_line = o["last_price_line"].toBool(true);
    c.prev_close_line = o["prev_close_line"].toBool(false);
    c.extended_price_line = o["extended_price_line"].toBool(true);
    c.show_gaps = o["show_gaps"].toBool(false);
    c.precision = o["precision"].toInt(-1);
    return c;
}

QString layer_kind_name(LayerKind k) {
    switch (k) {
        case LayerKind::Chart: return "chart";
        case LayerKind::Volume: return "volume";
        case LayerKind::Indicator: return "indicator";
        case LayerKind::Trigger: return "trigger";
        case LayerKind::Drawings: return "drawings";
        case LayerKind::Trades: return "trades";
    }
    return "indicator";
}

LayerKind layer_kind_from(const QString& k) {
    return k == "chart" ? LayerKind::Chart : k == "volume" ? LayerKind::Volume : k == "trigger" ? LayerKind::Trigger
           : k == "drawings" ? LayerKind::Drawings : k == "trades" ? LayerKind::Trades : LayerKind::Indicator;
}

QJsonObject LayerItem::to_json() const {
    return QJsonObject{{"id", id},       {"name", name},     {"icon", icon},   {"visible", visible}, {"pane", pane},
                       {"script", script}, {"inputs", inputs}, {"style", style}, {"config", config}};
}

LayerItem LayerItem::from_json(const QJsonObject& o) {
    LayerItem i;
    i.id = o["id"].toString();
    i.name = o["name"].toString();
    i.icon = o["icon"].toString();
    i.visible = o["visible"].toBool(true);
    i.pane = o["pane"].toInt();
    i.script = o["script"].toString();
    i.inputs = o["inputs"].toObject();
    i.style = o["style"].toObject();
    i.config = o["config"].toObject();
    // swa.sma and swa.ema became one script, swa.ma, whose Type input chooses the average. Its
    // smoothing inputs have new keys (smoothing now replaces the line instead of adding one), so
    // the old smoothing values are dropped when the study is attached.
    if (i.script == "swa.sma" || i.script == "swa.ema") {
        i.inputs["ma_type"] = i.script == "swa.sma" ? "sma" : "ema";
        i.script = "swa.ma";
        if (i.name == "SMA" || i.name == "EMA") i.name = "MA";
    }
    return i;
}

QJsonObject LayerState::to_json() const {
    QJsonObject o{{"id", id},       {"kind", layer_kind_name(kind)}, {"name", name},     {"icon", icon},
                  {"visible", visible}, {"z", z},                   {"opacity", opacity}, {"locked", locked},
                  {"pane", pane},   {"style", style}};
    // A Trades layer writes "items" too (empty): a build from before it reads an unknown kind as an indicator layer, and
    // without "items" its config would read as the earlier one-item format.
    if (!items.isEmpty() || kind == LayerKind::Indicator || kind == LayerKind::Trigger || kind == LayerKind::Trades) {
        QJsonArray a;
        for (const auto& i : items) a.append(i.to_json());
        o["items"] = a;
    }
    // The Trades layer's settings (0016 O5). Indicator and trigger layers keep theirs in their items, and always write
    // "items", so a layer config never reads as the earlier one-item format.
    if (kind == LayerKind::Trades) o["config"] = TradesConfig::from_json(config).to_json();
    else if (!config.isEmpty()) o["config"] = config;
    return o;
}

LayerState LayerState::from_json(const QJsonObject& o) {
    LayerState l;
    l.id = o["id"].toString();
    l.kind = layer_kind_from(o["kind"].toString());
    l.name = o["name"].toString();
    l.icon = o["icon"].toString();
    l.visible = o["visible"].toBool(true);
    l.z = o["z"].toInt();
    l.opacity = o["opacity"].toDouble(1.0);
    l.locked = o["locked"].toBool(false);
    l.pane = o["pane"].toInt();
    l.style = o["style"].toObject();
    l.config = o["config"].toObject();
    for (const auto& v : o["items"].toArray()) l.items.push_back(LayerItem::from_json(v.toObject()));
    return l;
}

QString draw_tool_name(DrawTool t) {
    switch (t) {
        case DrawTool::None: return "Select";
        case DrawTool::TrendLine: return "Trend line";
        case DrawTool::Ray: return "Ray";
        case DrawTool::ExtendedLine: return "Extended line";
        case DrawTool::HorizontalLine: return "Horizontal line";
        case DrawTool::HorizontalRay: return "Horizontal ray";
        case DrawTool::VerticalLine: return "Vertical line";
        case DrawTool::Rectangle: return "Rectangle";
        case DrawTool::ParallelChannel: return "Parallel channel";
        case DrawTool::Fibonacci: return "Fibonacci retracement";
        case DrawTool::Text: return "Text note";
        case DrawTool::Arrow: return "Arrow";
        case DrawTool::Measure: return "Price/time measure";
    }
    return {};
}

QString draw_tool_key(DrawTool t) {
    switch (t) {
        case DrawTool::None: return "none";
        case DrawTool::TrendLine: return "trend";
        case DrawTool::Ray: return "ray";
        case DrawTool::ExtendedLine: return "extended";
        case DrawTool::HorizontalLine: return "hline";
        case DrawTool::HorizontalRay: return "hray";
        case DrawTool::VerticalLine: return "vline";
        case DrawTool::Rectangle: return "rect";
        case DrawTool::ParallelChannel: return "channel";
        case DrawTool::Fibonacci: return "fib";
        case DrawTool::Text: return "text";
        case DrawTool::Arrow: return "arrow";
        case DrawTool::Measure: return "measure";
    }
    return "none";
}

std::optional<DrawTool> draw_tool_from(const QString& key) {
    for (int i = 0; i <= int(DrawTool::Measure); ++i)
        if (draw_tool_key(DrawTool(i)) == key) return DrawTool(i);
    return std::nullopt;
}

int draw_tool_points(DrawTool t) {
    switch (t) {
        case DrawTool::HorizontalLine:
        case DrawTool::HorizontalRay:
        case DrawTool::VerticalLine:
        case DrawTool::Text: return 1;
        case DrawTool::ParallelChannel: return 3;
        case DrawTool::None: return 0;
        default: return 2;
    }
}

QColor fib_palette_colour(int index) {
    static const QColor palette[] = {QColor(120, 123, 134), QColor(242, 54, 69), QColor(255, 152, 0), QColor(76, 175, 80),
                                     QColor(8, 153, 129),   QColor(0, 188, 212), QColor(41, 98, 255), QColor(156, 39, 176)};
    return palette[((index % 8) + 8) % 8];
}

QVector<FibLevel> default_fib_levels() {
    QVector<FibLevel> v;
    const double values[] = {0, 0.236, 0.382, 0.5, 0.618, 0.786, 1.0};
    for (int i = 0; i < 7; ++i) v.push_back({values[i], i == 6 ? fib_palette_colour(0) : fib_palette_colour(i), true});
    return v;
}

QJsonObject Drawing::to_json() const {
    QJsonArray a;
    for (const auto& x : anchors) a.append(QJsonObject{{"t", x.t}, {"p", x.price}});
    QJsonArray fl;
    for (const auto& f : fib_levels) fl.append(QJsonObject{{"v", f.value}, {"color", col(f.color)}, {"fill", f.fill}});
    return QJsonObject{{"uid", uid},           {"tool", draw_tool_key(tool)}, {"anchors", a},          {"color", col(color)},
                       {"width", width},       {"line_style", line_style},    {"fill", col(fill)},     {"text", text},
                       {"font_size", font_size}, {"locked", locked},          {"z", z},                {"layer", layer},
                       {"show_on", show_on},   {"interval", interval},        {"fib", fl},
                       {"fib_fill", fib_fill}, {"fib_fill_opacity", fib_fill_opacity}};
}

Drawing Drawing::from_json(const QJsonObject& o) {
    Drawing d;
    d.uid = o["uid"].toString(new_uid("d"));
    d.tool = draw_tool_from(o["tool"].toString()).value_or(DrawTool::TrendLine);
    for (const auto& v : o["anchors"].toArray()) {
        const auto x = v.toObject();
        d.anchors.push_back({static_cast<Millis>(x["t"].toDouble()), x["p"].toDouble()});
    }
    d.color = col(o["color"], d.color);
    d.width = o["width"].toDouble(1.5);
    d.line_style = o["line_style"].toInt();
    d.fill = col(o["fill"], d.fill);
    d.text = o["text"].toString();
    d.font_size = o["font_size"].toInt(11);
    d.locked = o["locked"].toBool();
    d.z = o["z"].toInt();
    d.layer = o["layer"].toString();
    d.show_on = o["show_on"].toString("all");
    d.interval = o["interval"].toString();
    if (o.contains("fib")) {
        d.fib_levels.clear();
        for (const auto& v : o["fib"].toArray()) {
            if (v.isDouble()) {  // earlier format: values only, every line in the drawing's colour
                d.fib_levels.push_back({v.toDouble(), d.color, true});
                continue;
            }
            const auto x = v.toObject();
            d.fib_levels.push_back({x["v"].toDouble(), col(x["color"], d.color), x["fill"].toBool(true)});
        }
    }
    d.fib_fill = o["fib_fill"].toBool(false);
    d.fib_fill_opacity = std::clamp(o["fib_fill_opacity"].toInt(15), 0, 100);
    return d;
}

bool Drawing::visible_on(Interval iv) const {
    if (show_on == "all" || interval.isEmpty()) return true;
    auto mine = interval_from(interval);
    if (!mine) return true;
    if (show_on == "this") return *mine == iv;
    if (show_on == "le") return iv <= *mine;
    if (show_on == "ge") return iv >= *mine;
    return true;
}

QJsonObject Operand::to_json() const {
    return QJsonObject{{"kind", kind}, {"field", field}, {"layer", layer}, {"plot", static_cast<qint64>(plot)}, {"value", value}};
}

Operand Operand::from_json(const QJsonObject& o) {
    Operand x;
    x.kind = o["kind"].toString("price");
    x.field = o["field"].toString("close");
    x.layer = o["layer"].toString();
    x.plot = static_cast<quint64>(o["plot"].toDouble());
    x.value = o["value"].toDouble();
    return x;
}

QString Operand::describe() const {
    if (kind == "const") return QString::number(value);
    if (kind == "plot") return QString("plot %1 of %2").arg(plot).arg(layer);
    return field;
}

QString trigger_op_name(TriggerOp op) {
    switch (op) {
        case TriggerOp::CrossesAbove: return "crosses above";
        case TriggerOp::CrossesBelow: return "crosses below";
        case TriggerOp::Greater: return ">";
        case TriggerOp::Less: return "<";
        case TriggerOp::GreaterEq: return "≥";
        case TriggerOp::LessEq: return "≤";
        case TriggerOp::InsideRange: return "inside range";
        case TriggerOp::OutsideRange: return "outside range";
    }
    return {};
}

QString trigger_op_key(TriggerOp op) {
    switch (op) {
        case TriggerOp::CrossesAbove: return "cross_above";
        case TriggerOp::CrossesBelow: return "cross_below";
        case TriggerOp::Greater: return "gt";
        case TriggerOp::Less: return "lt";
        case TriggerOp::GreaterEq: return "ge";
        case TriggerOp::LessEq: return "le";
        case TriggerOp::InsideRange: return "inside";
        case TriggerOp::OutsideRange: return "outside";
    }
    return "cross_above";
}

std::optional<TriggerOp> trigger_op_from(const QString& key) {
    for (int i = 0; i <= int(TriggerOp::OutsideRange); ++i)
        if (trigger_op_key(TriggerOp(i)) == key) return TriggerOp(i);
    return std::nullopt;
}

QJsonObject TriggerRule::to_json() const {
    return QJsonObject{{"source", source},       {"a", a.to_json()},       {"b", b.to_json()},     {"b2", b2.to_json()},
                       {"op", trigger_op_key(op)}, {"alert_layer", alert_layer}, {"alert_key", alert_key},
                       {"frequency", frequency}, {"marker", marker},       {"position", position}, {"color", col(color)},
                       {"background", background}, {"label", label},     {"message", message},   {"notify", notify},
                       {"sound", sound}};
}

TriggerRule TriggerRule::from_json(const QJsonObject& o) {
    TriggerRule r;
    r.source = o["source"].toString("rule");
    r.a = Operand::from_json(o["a"].toObject());
    r.b = Operand::from_json(o["b"].toObject());
    r.b2 = Operand::from_json(o["b2"].toObject());
    r.op = trigger_op_from(o["op"].toString()).value_or(TriggerOp::CrossesAbove);
    r.alert_layer = o["alert_layer"].toString();
    r.alert_key = o["alert_key"].toString();
    r.frequency = o["frequency"].toString("once_per_bar_close");
    r.marker = o["marker"].toString("triangle_up");
    r.position = o["position"].toString("below");
    r.color = col(o["color"], r.color);
    r.background = o["background"].toBool();
    r.label = o["label"].toBool(true);
    r.message = o["message"].toString(r.message);
    r.notify = o["notify"].toBool();
    r.sound = o["sound"].toBool();
    return r;
}

QString TriggerRule::describe() const {
    if (source == "alert") return "alert '" + alert_key + "'";
    QString s = a.describe() + " " + trigger_op_name(op) + " " + b.describe();
    if (op == TriggerOp::InsideRange || op == TriggerOp::OutsideRange) s += " .. " + b2.describe();
    return s;
}

QVector<char> evaluate_rule(const TriggerRule& r, const SeriesValues& a, const SeriesValues& b, const SeriesValues& b2) {
    const int n = a.size();
    QVector<char> out(n, 0);
    auto ok = [](double x) { return std::isfinite(x); };
    for (int i = 0; i < n; ++i) {
        const double x = a[i], y = i < b.size() ? b[i] : kNaN;
        switch (r.op) {
            case TriggerOp::CrossesAbove:
            case TriggerOp::CrossesBelow: {
                if (i == 0) break;
                const double px = a[i - 1], py = i - 1 < b.size() ? b[i - 1] : kNaN;
                if (!ok(x) || !ok(y) || !ok(px) || !ok(py)) break;
                out[i] = r.op == TriggerOp::CrossesAbove ? (x > y && px <= py) : (x < y && px >= py);
                break;
            }
            case TriggerOp::Greater: out[i] = ok(x) && ok(y) && x > y; break;
            case TriggerOp::Less: out[i] = ok(x) && ok(y) && x < y; break;
            case TriggerOp::GreaterEq: out[i] = ok(x) && ok(y) && x >= y; break;
            case TriggerOp::LessEq: out[i] = ok(x) && ok(y) && x <= y; break;
            case TriggerOp::InsideRange:
            case TriggerOp::OutsideRange: {
                const double z = i < b2.size() ? b2[i] : kNaN;
                if (!ok(x) || !ok(y) || !ok(z)) break;
                const bool inside = x >= std::min(y, z) && x <= std::max(y, z);
                out[i] = r.op == TriggerOp::InsideRange ? inside : !inside;
                break;
            }
        }
    }
    return out;
}

QVector<char> edges(const QVector<char>& holds) {
    QVector<char> out(holds.size(), 0);
    for (int i = 1; i < holds.size(); ++i) out[i] = holds[i] && !holds[i - 1];
    return out;
}

// ---------------------------------------------------------------- trades
QJsonObject TradesConfig::to_json() const {
    return QJsonObject{{"mode", today ? "today" : "all"}, {"stocks", stocks},
                       {"options", options},           {"lines", lines},
                       {"text", text_hover ? "hover" : "always"}};
}

TradesConfig TradesConfig::from_json(const QJsonObject& o) {
    TradesConfig c;
    c.today = o["mode"].toString() == "today";
    c.stocks = o["stocks"].toBool(true);
    c.options = o["options"].toBool(true);
    c.lines = o["lines"].toBool(true);
    c.text_hover = o["text"].toString() == "hover";
    return c;
}

bool OrderOverlay::operator==(const OrderOverlay& o) const {
    if (lines.size() != o.lines.size()) return false;
    for (int i = 0; i < lines.size(); ++i) {
        const auto &a = lines[i], &b = o.lines[i];
        const bool price = (std::isnan(a.price) && std::isnan(b.price)) || a.price == b.price;
        const bool was = (std::isnan(a.was) && std::isnan(b.was)) || a.was == b.was;
        if (!price || !was || a.was_text != b.was_text || a.order_ref != b.order_ref || a.role != b.role || a.buy != b.buy || a.colour != b.colour || a.outside != b.outside ||
            a.draft != b.draft || a.grip != b.grip || a.cancellable != b.cancellable || a.text != b.text || a.pnl != b.pnl ||
            a.state != b.state || a.flag != b.flag)
            return false;
    }
    return true;
}

}  // namespace swa::chart
