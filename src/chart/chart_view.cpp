// SPDX-License-Identifier: Apache-2.0
#include "chart/chart_view.hpp"

#include <QContextMenuEvent>
#include <QDateTime>
#include <QTimeZone>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimeZone>
#include <QToolTip>
#include <QWheelEvent>

#include <utility>

#include <algorithm>
#include <cmath>
#include <numeric>

#include "base/format.hpp"
#include "history/transforms.hpp"

namespace swa::chart {

namespace tc = trading::chart;

Theme Theme::dark_theme() { return Theme{}; }
Theme Theme::light_theme() {
    Theme t;
    t.bg = QColor(255, 255, 255);
    t.grid = QColor(240, 243, 250);
    t.text = QColor(19, 23, 34);
    t.axis_bg = QColor(255, 255, 255);
    t.crosshair = QColor(149, 152, 161);
    t.border = QColor(224, 227, 235);
    t.label_bg = QColor(19, 23, 34);
    t.dark = false;
    return t;
}

namespace {
QColor qc(const trading::Color& c) { return QColor(c.r, c.g, c.b, c.a); }
QColor qc_packed(std::uint32_t p) { return qc(trading::Color::from_packed(p)); }

Qt::PenStyle pen_style(int s) { return s == 1 ? Qt::DashLine : s == 2 ? Qt::DotLine : Qt::SolidLine; }
Qt::PenStyle ntf_pen(std::uint32_t s) { return s == 2 ? Qt::DashLine : s == 3 ? Qt::DotLine : Qt::SolidLine; }

double nice_step(double range, int target) {
    if (!(range > 0)) return 1;
    const double raw = range / std::max(1, target);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    const double r = raw / mag;
    const double n = r < 1.5 ? 1 : r < 3 ? 2 : r < 7 ? 5 : 10;
    return n * mag;
}

void draw_marker(QPainter& p, const QString& shape, QPointF c, double s, const QColor& col) {
    p.setPen(QPen(col, 1.2));
    p.setBrush(col);
    QPolygonF poly;
    if (shape == "triangle_up" || shape == "arrow_up" || shape == "label_up") {
        poly << QPointF(c.x(), c.y() - s) << QPointF(c.x() - s, c.y() + s * 0.8) << QPointF(c.x() + s, c.y() + s * 0.8);
        p.drawPolygon(poly);
    } else if (shape == "triangle_down" || shape == "arrow_down" || shape == "label_down") {
        poly << QPointF(c.x(), c.y() + s) << QPointF(c.x() - s, c.y() - s * 0.8) << QPointF(c.x() + s, c.y() - s * 0.8);
        p.drawPolygon(poly);
    } else if (shape == "square") {
        p.drawRect(QRectF(c.x() - s * 0.8, c.y() - s * 0.8, s * 1.6, s * 1.6));
    } else if (shape == "diamond") {
        poly << QPointF(c.x(), c.y() - s) << QPointF(c.x() + s, c.y()) << QPointF(c.x(), c.y() + s) << QPointF(c.x() - s, c.y());
        p.drawPolygon(poly);
    } else if (shape == "cross" || shape == "xcross") {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(col, 2));
        if (shape == "cross") {
            p.drawLine(QPointF(c.x() - s, c.y()), QPointF(c.x() + s, c.y()));
            p.drawLine(QPointF(c.x(), c.y() - s), QPointF(c.x(), c.y() + s));
        } else {
            p.drawLine(QPointF(c.x() - s, c.y() - s), QPointF(c.x() + s, c.y() + s));
            p.drawLine(QPointF(c.x() - s, c.y() + s), QPointF(c.x() + s, c.y() - s));
        }
    } else if (shape == "flag") {
        p.drawLine(QPointF(c.x(), c.y() + s), QPointF(c.x(), c.y() - s));
        poly << QPointF(c.x(), c.y() - s) << QPointF(c.x() + s * 1.4, c.y() - s * 0.5) << QPointF(c.x(), c.y());
        p.drawPolygon(poly);
    } else {
        p.drawEllipse(c, s * 0.8, s * 0.8);
    }
}

QString fmt_time(Millis t, Interval iv, bool detailed) {
    const QDateTime d = QDateTime::fromMSecsSinceEpoch(t, QTimeZone::systemTimeZone());
    if (!interval_intraday(iv)) return d.toString(detailed ? "ddd dd MMM yyyy" : "dd MMM yy");
    return d.toString(detailed ? "ddd dd MMM yy HH:mm" : "HH:mm");
}
}  // namespace

ChartView::ChartView(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMinimumSize(320, 220);
    panes_.push_back(Pane{0, 3.0});
    backfill_timer_.start();
    update_metrics();
}

void ChartView::update_metrics() {
    // The axes and text rows follow the font, so a larger interface font never clips prices or times.
    const QFontMetrics fm(font());
    line_h_ = std::max(16, fm.lineSpacing() + 2);
    xaxis_h_ = std::max(24, fm.height() + 10);
    update_axis_width();
}

void ChartView::update_axis_width() {
    // The price axis is as wide as the longest label it can show, so a $50 stock does not carry
    // room for six-digit prices. At least four integer digits ("0000.00"); sub-pane labels
    // ("-999999", "-999.9M") fit in that too. Above that, the series' own range decides, with
    // room for the axis margin (compute_ranges pads the visible range by 8%), so prices that
    // reach a fifth digit near the top of the axis are not cut off.
    const QFontMetrics fm(font());
    auto advance = [&](QString s) {
        for (auto& ch : s)
            if (ch.isDigit()) ch = QLatin1Char('0');  // the widest digit in most fonts
        return fm.horizontalAdvance(s);
    };
    int widest = std::max(fm.horizontalAdvance(QStringLiteral("0000.00")), fm.horizontalAdvance(QStringLiteral("-000000")));
    double lo = INFINITY, hi = -INFINITY;
    for (const auto& b : bars_) {
        if (is_placeholder(b)) continue;
        lo = std::min(lo, b.l);
        hi = std::max(hi, b.h);
    }
    if (std::isfinite(lo) && std::isfinite(hi)) {
        const double pad = (hi - lo) * 0.1;
        for (double v : {hi + pad, lo - pad, lo}) widest = std::max(widest, advance(fmt::price(v, decimals_)));
    }
    axis_w_ = widest + 14;
}

void ChartView::changeEvent(QEvent* e) {
    if (e->type() == QEvent::FontChange) {
        update_metrics();
        invalidate();
    }
    QWidget::changeEvent(e);
}

void ChartView::set_show_outside_hours(bool on) {
    if (show_outside_hours_ == on) return;
    show_outside_hours_ = on;
    invalidate();
}

QString ChartView::notice_text() const {
    if (!series_) return {};
    QString n = series_->notice;
    if (show_outside_hours_ && series_->outside_hours > 0) {
        // Counted in the source bars behind the chart (1-minute for intraday charts) over the whole
        // loaded history, which is why it is the same on every timeframe built from that source.
        const QString& src = series_->source;
        const QString res = src == "1m" ? "1-minute" : src == "5m" ? "5-minute" : src == "1h" ? "hourly" : src == "1d" ? "daily" : src;
        const QString h = QString("%1 %2 source bar%3 outside the chart's session hidden")
                              .arg(series_->outside_hours)
                              .arg(res)
                              .arg(series_->outside_hours == 1 ? "" : "s");
        n = n.isEmpty() ? h : n + "; " + h;
    }
    return n;
}

void ChartView::set_theme(const Theme& t) {
    theme_ = t;
    invalidate();
}

void ChartView::invalidate() {
    cache_valid_ = false;
    update();
}

void ChartView::push_log(const QString& s) {
    if (log_enabled_) log_ << s;
}

void ChartView::set_series(BarSeriesPtr s, bool keep_view) {
    const int old_n = bars_.size();
    const Millis old_last = bars_.isEmpty() ? 0 : bars_.back().t;
    series_ = std::move(s);
    rebuild_display();
    // Keep the right edge anchored on the newest bar when bars are appended; keep the view on
    // a backfill that prepends older bars.
    if (!keep_view || old_n == 0) right_offset_ = 5.0;
    (void)old_last;
    invalidate();
}

void ChartView::rebuild_display() {
    bars_.clear();
    times_.clear();
    if (!series_) {
        update_axis_width();
        return;
    }
    QVector<BarRec> src;
    src.reserve(series_->count());
    for (int i = 0; i < series_->count(); ++i) src.push_back(series_->at(i));
    time_axis_ = time_aligned(cfg_.type);
    switch (cfg_.type) {
        case ChartType::HeikinAshi: bars_ = history::heikin_ashi(src); break;
        case ChartType::Renko: {
            history::RenkoOptions o;
            o.box = cfg_.renko_box;
            o.atr_length = cfg_.renko_atr;
            o.use_high_low = cfg_.renko_high_low;
            bars_ = history::renko(src, o, &renko_box_);
            break;
        }
        case ChartType::Kagi: {
            history::KagiOptions o;
            o.reversal = cfg_.kagi_amount;
            o.reversal_pct = cfg_.kagi_pct;
            bars_ = history::kagi(src, o);
            break;
        }
        default: bars_ = std::move(src);
    }
    times_.reserve(bars_.size());
    for (const auto& b : bars_) {
        // Renko/Kagi: brick times, made strictly increasing so that a time maps to exactly one brick
        // (several bricks can come from one bar). Drawings and the time axis rely on this.
        Millis t = time_axis_ ? b.t : b.t_end;
        if (!time_axis_ && !times_.isEmpty()) t = std::max(t, times_.back() + 1);
        times_.push_back(t);
    }
    update_axis_width();
}

QVector<ChartView::DataGap> ChartView::data_gaps() const {
    QVector<DataGap> out;
    for (int i = 0; i < bars_.size(); ++i) {
        if (!is_placeholder(bars_[i])) continue;
        // Every placeholder is missing data: the provider answered for the slot.
        if (!out.isEmpty() && out.back().last == i - 1) {
            out.back().last = i;
            out.back().to = bars_[i].t_end;
            out.back().trading += bars_[i].t_end - bars_[i].t;
        } else {
            out.push_back({i, i, bars_[i].t, bars_[i].t_end, bars_[i].t_end - bars_[i].t});
        }
    }
    return out;
}

std::optional<ChartView::DataGap> ChartView::gap_at(const QPoint& p) const {
    if (bars_.isEmpty() || p.x() >= width() - axis_w_) return std::nullopt;
    const int i = int(std::lround(index_at(p.x())));
    for (const auto& g : data_gaps())
        if (i >= g.first && i <= g.last) return g;
    return std::nullopt;
}

void ChartView::render_gaps(QPainter& p) {
    if (panes_.isEmpty() || bars_.isEmpty()) return;
    const auto [first, last] = visible_range();
    const auto gaps = data_gaps();
    if (gaps.isEmpty()) return;
    const int top = panes_.front().plot.top(), bottom = panes_.back().plot.bottom();
    QFont f = p.font();
    f.setPointSizeF(std::max(7.0, f.pointSizeF() - 1));
    p.save();
    p.setFont(f);
    const QFontMetrics fm(f);
    const QRect plot_area(panes_.front().plot.left(), top, panes_.front().plot.width(), bottom - top);
    p.setClipRect(plot_area);
    for (const auto& g : gaps) {
        if (g.last < first || g.first > last) continue;
        // Missing data: grey hatching.
        const QColor c(150, 150, 160);
        const double x0 = x_of(g.first) - spacing_ / 2, x1 = x_of(g.last) + spacing_ / 2;
        const QRectF band(x0, top, std::max(2.0, x1 - x0), bottom - top);
        QColor fill = c;
        fill.setAlpha(28);
        p.fillRect(band, fill);
        QColor hatch = c;
        hatch.setAlpha(90);
        p.fillRect(band, QBrush(hatch, Qt::BDiagPattern));
        p.setPen(QPen(c, 1, Qt::DashLine));
        p.drawLine(QPointF(x0, top), QPointF(x0, bottom));
        p.drawLine(QPointF(x1, top), QPointF(x1, bottom));
        const qint64 mins = g.trading / 60000;
        const QString span = mins >= 2880 ? QString("%1 trading days").arg(mins / 1440)
                             : mins >= 60 ? QString("%1 h %2 m").arg(mins / 60).arg(mins % 60, 2, 10, QChar('0'))
                                          : QString("%1 min").arg(mins);
        const QString text = "No data from the provider: " + span;
        // The label goes in the middle of the band's visible part, below the legends; a band too
        // narrow for it has none (the header explains the slot under the crosshair).
        const double vis0 = std::max(x0, double(plot_area.left())), vis1 = std::min(x1, double(plot_area.right()));
        const double tw = fm.horizontalAdvance(text) + 8;
        if (vis1 - vis0 >= tw + 8) {
            const Pane& main = panes_.front();
            QRectF r((vis0 + vis1 - tw) / 2, main.plot.center().y() - fm.height() / 2.0 - 1, tw, fm.height() + 2);
            p.fillRect(r, QColor(theme_.bg.red(), theme_.bg.green(), theme_.bg.blue(), 225));
            p.setPen(c);
            p.drawText(r, Qt::AlignCenter, text);
        }
        push_log(QString("gap %1..%2 missing minutes=%3").arg(g.first).arg(g.last).arg(mins));
    }
    p.restore();
}

void ChartView::render_extended_hours(QPainter& p, const Pane& pane) {
    // Pre-market and after-hours bars get a shaded background, as in other commercial apps.
    const auto [a, b] = visible_range();
    QColor c = theme_.dark ? QColor(255, 255, 255, 10) : QColor(0, 0, 60, 14);
    for (int i = std::max(0, a); i <= b && i < bars_.size(); ++i)
        if (bars_[i].status & kBarExtended) p.fillRect(QRectF(x_of(i) - spacing_ / 2, pane.plot.top(), spacing_, pane.plot.height()), c);
}

void ChartView::set_config(const ChartConfig& c) {
    const bool rebuild = c.type != cfg_.type || c.renko_box != cfg_.renko_box || c.renko_atr != cfg_.renko_atr ||
                         c.renko_high_low != cfg_.renko_high_low || c.kagi_pct != cfg_.kagi_pct || c.kagi_amount != cfg_.kagi_amount;
    cfg_ = c;
    if (rebuild) {
        rebuild_display();
        right_offset_ = 5.0;
    }
    invalidate();
}

void ChartView::set_header(const QString& title, const QString& currency_label, Interval iv, int decimals) {
    title_ = title;
    currency_label_ = currency_label;
    interval_ = iv;
    decimals_ = decimals;
    update_axis_width();
    invalidate();
}

void ChartView::set_trading_date(std::function<QDate(Millis t)> f) {
    trading_date_ = std::move(f);
    update();
}

void ChartView::set_previous_close(const QDate& session, double close) {
    const bool known = session.isValid() && std::isfinite(close);
    const QDate s = known ? session : QDate();
    const double c = known ? close : kNaN;
    if (s == prev_close_session_ && (!known || c == prev_close_)) return;
    prev_close_session_ = s;
    prev_close_ = c;
    update();  // the legend is drawn by the overlay pass
}

void ChartView::set_extended_price(const ExtendedPrice& e) {
    if (e == ext_) return;
    ext_ = e;
    invalidate();  // the tag, the line and the main pane's range are drawn into the cached image
}

double ChartView::extended_value() const {
    if (!ext_.shown()) return kNaN;
    return convert_ ? convert_(ext_.time, ext_.price) : ext_.price;
}

QColor ChartView::extended_colour() const {
    // Deep orange, redder and darker than the open-trade amber of the same theme (trade_colour), with black text.
    return theme_.dark ? QColor(255, 109, 0) : QColor(230, 81, 0);
}

QDate ChartView::trading_date(Millis t) const {
    if (trading_date_) return trading_date_(t);
    static const QTimeZone ny("America/New_York");
    return QDateTime::fromMSecsSinceEpoch(t, ny.isValid() ? ny : QTimeZone::systemTimeZone()).date();
}

double ChartView::day_change(int i) const {
    if (!series_ || !time_axis_ || i < 0 || i >= series_->count() || i >= times_.size()) return kNaN;
    if (!interval_intraday(series_->interval) && series_->interval != Interval::D1) return kNaN;
    // The source bar, not the display bar: Heikin Ashi closes are averages.
    const BarRec& b = series_->at(i);
    if (is_placeholder(b) || !std::isfinite(b.c)) return kNaN;
    const QDate day = trading_date(b.t);
    double ref = day.isValid() && day == prev_close_session_ ? prev_close_ : kNaN;
    if (!std::isfinite(ref)) {
        // The session's first bar (trading dates never go down along the bars), then the last regular-hours close
        // before it: after-hours bars don't move the previous close.
        int lo = 0, hi = i;
        while (lo < hi) {
            const int mid = lo + (hi - lo) / 2;
            if (trading_date(times_[mid]) < day) lo = mid + 1;
            else hi = mid;
        }
        for (int j = lo - 1; j >= 0; --j) {
            const BarRec& p = series_->at(j);
            if (is_placeholder(p) || (p.status & kBarExtended) || !std::isfinite(p.c)) continue;
            ref = p.c;
            break;
        }
    }
    if (!std::isfinite(ref) || ref <= 0) return kNaN;
    return (b.c - ref) / ref * 100.0;
}

void ChartView::set_badges(const QStringList& b) {
    badges_ = b;
    update();
}

void ChartView::layers_changed() {
    // Make sure every pane referenced by a layer exists; drop unused sub-panes.
    for (const auto& l : layers_) {
        if (l.pane != 0 && !pane(l.pane)) panes_.push_back(Pane{l.pane, 1.0});
    }
    remove_unused_panes();
    invalidate();
}

void ChartView::drawings_changed() { invalidate(); }

void ChartView::set_drawings_read_only(bool ro, const QString& reason) {
    drawings_ro_ = ro;
    drawings_ro_reason_ = reason;
    if (ro) {
        tool_ = DrawTool::None;
        pending_.clear();
    }
    update();
}

void ChartView::set_tool(DrawTool t) {
    if (drawings_ro_ && t != DrawTool::None) {
        QToolTip::showText(mapToGlobal(QPoint(width() / 2, 40)), drawings_ro_reason_, this);
        return;
    }
    tool_ = t;
    pending_.clear();
    // A drawing tool and the Bracket tool are never on together: the drawing tool takes over (B6).
    if (t != DrawTool::None && bracket_tool_) {
        bracket_tool_ = false;
        Q_EMIT bracket_tool_changed(false);
    }
    setCursor(t == DrawTool::None ? Qt::ArrowCursor : Qt::CrossCursor);
    update();
}

void ChartView::select_drawing(const QString& uid) {
    selected_ = uid;
    invalidate();
}

int ChartView::pane_for_new_layer() {
    int id = 1;
    for (const auto& p : panes_) id = std::max(id, p.id + 1);
    panes_.push_back(Pane{id, 1.0});
    invalidate();
    return id;
}

void ChartView::remove_unused_panes() {
    QSet<int> used = {0};
    for (const auto& l : layers_) used.insert(l.pane);
    panes_.erase(std::remove_if(panes_.begin(), panes_.end(), [&](const Pane& p) { return !used.contains(p.id); }), panes_.end());
}

QVector<int> ChartView::pane_ids() const {
    QVector<int> out;
    for (const auto& p : panes_) out << p.id;
    return out;
}

void ChartView::auto_scale_all() {
    bool changed = false;
    for (auto& p : panes_) {
        changed = changed || !p.auto_scale;
        p.auto_scale = true;  // panes with a fixed scale (e.g. RSI 0-100) keep it
    }
    if (!changed) return;
    invalidate();
    Q_EMIT view_changed();
}

bool ChartView::y_auto(int id) const {
    const auto* p = pane(id);
    return p ? p->auto_scale : true;
}

ChartView::Pane* ChartView::pane(int id) {
    for (auto& p : panes_)
        if (p.id == id) return &p;
    return nullptr;
}
const ChartView::Pane* ChartView::pane(int id) const {
    for (const auto& p : panes_)
        if (p.id == id) return &p;
    return nullptr;
}

ChartView::Pane* ChartView::pane_at(const QPoint& pt) {
    for (auto& p : panes_)
        if (pt.y() >= p.plot.top() && pt.y() <= p.plot.bottom()) return &p;
    return nullptr;
}

void ChartView::layout_panes() {
    const int top = 0, bottom = height() - xaxis_h_;
    const int plot_w = width() - axis_w_;
    double total = 0;
    for (const auto& p : panes_) total += p.weight;
    double y = top;
    for (auto& p : panes_) {
        const double h = (bottom - top) * p.weight / std::max(1e-9, total);
        p.plot = QRect(0, int(std::round(y)), plot_w, int(std::round(h)) - (p.id == panes_.back().id ? 0 : 1));
        p.axis = QRect(plot_w, p.plot.top(), axis_w_, p.plot.height());
        y += h;
    }
}

double ChartView::x_of(double index) const {
    const double right = width() - axis_w_;
    const int n = bars_.size();
    return right - (right_offset_ + (n - 1 - index)) * spacing_ - spacing_ / 2.0;
}

double ChartView::index_at(double x) const {
    const double right = width() - axis_w_;
    const int n = bars_.size();
    return n - 1 - ((right - x - spacing_ / 2.0) / spacing_ - right_offset_);
}

double ChartView::index_of_time(Millis t) const {
    if (times_.isEmpty()) return NAN;
    const qint64 nominal = std::max<qint64>(60000, interval_nominal_ms(interval_));
    if (t <= times_.front()) return -double(times_.front() - t) / nominal;
    if (t >= times_.back()) {
        // Future: extrapolate with the nominal interval (intraday) or business days (daily).
        double bars_ahead = double(t - times_.back()) / nominal;
        if (interval_ == Interval::D1) bars_ahead *= 5.0 / 7.0;
        return times_.size() - 1 + bars_ahead;
    }
    auto it = std::upper_bound(times_.begin(), times_.end(), t);
    const int i = int(it - times_.begin()) - 1;
    const Millis a = times_[i], b = times_[i + 1];
    return i + (b > a ? double(t - a) / double(b - a) : 0.0);
}

Millis ChartView::time_of_index(double idx) const {
    if (times_.isEmpty()) return 0;
    const qint64 nominal = std::max<qint64>(60000, interval_nominal_ms(interval_));
    if (idx <= 0) return times_.front() + qint64(idx * nominal);
    if (idx >= times_.size() - 1) {
        double ahead = idx - (times_.size() - 1);
        if (interval_ == Interval::D1) ahead *= 7.0 / 5.0;
        return times_.back() + qint64(ahead * nominal);
    }
    const int i = int(std::floor(idx));
    const double f = idx - i;
    return times_[i] + qint64(std::llround(f * double(times_[i + 1] - times_[i])));
}

double ChartView::x_of_time(Millis t) const {
    const double i = index_of_time(t);
    return std::isfinite(i) ? x_of(i) : NAN;
}

Millis ChartView::time_at(double x) const { return time_of_index(index_at(x)); }

double ChartView::y_of(const Pane& p, double v) const {
    const double lo = p.vmin, hi = p.vmax;
    if (p.log && lo > 0 && hi > 0 && v > 0) {
        const double a = std::log(lo), b = std::log(hi);
        return p.plot.bottom() - (std::log(v) - a) / (b - a) * p.plot.height();
    }
    return p.plot.bottom() - (v - lo) / std::max(1e-12, hi - lo) * p.plot.height();
}

double ChartView::value_at(const Pane& p, double y) const {
    const double frac = (p.plot.bottom() - y) / std::max(1, p.plot.height());
    if (p.log && p.vmin > 0 && p.vmax > 0) {
        const double a = std::log(p.vmin), b = std::log(p.vmax);
        return std::exp(a + frac * (b - a));
    }
    return p.vmin + frac * (p.vmax - p.vmin);
}

QPair<int, int> ChartView::visible_range() const {
    const int n = bars_.size();
    const int a = std::max(0, int(std::floor(index_at(0))) - 1);
    const int b = std::min(n - 1, int(std::ceil(index_at(width() - axis_w_))) + 1);
    return {a, b};
}

double ChartView::source_value(const BarRec& b) const {
    const QString& s = cfg_.line_source;
    if (s == "open") return b.o;
    if (s == "high") return b.h;
    if (s == "low") return b.l;
    if (s == "hl2") return (b.h + b.l) / 2;
    if (s == "hlc3") return (b.h + b.l + b.c) / 3;
    if (s == "ohlc4") return (b.o + b.h + b.l + b.c) / 4;
    return b.c;
}

std::optional<int> ChartView::study_pane_for(const LayerState& l) const {
    if (l.kind != LayerKind::Indicator) return std::nullopt;
    return l.pane;
}

void ChartView::compute_ranges() {
    const auto [a, b] = visible_range();
    for (auto& p : panes_) {
        if (!p.auto_scale) {
            p.vmin = p.min;
            p.vmax = p.max;
            continue;
        }
        double lo = INFINITY, hi = -INFINITY;
        bool fixed = false;
        double fmin = 0, fmax = 0;
        // Hiding layers never breaks the axes. The chart layer defines the main pane's price axis
        // whether or not it is shown, so drawings and indicators stay where they were when it is
        // hidden. Hidden indicators do not scale their pane unless every layer there is hidden.
        auto scan = [&](bool include_hidden) {
        for (const auto& l : layers_) {
            if (l.pane != p.id) continue;
            if (!l.visible && !include_hidden && l.kind != LayerKind::Chart) continue;
            if (l.kind == LayerKind::Chart && p.id == 0) {
                const bool line = cfg_.type == ChartType::Line || cfg_.type == ChartType::SteppedLine;
                for (int i = a; i <= b && i < bars_.size(); ++i) {
                    const auto& x = bars_[i];
                    if (is_placeholder(x)) continue;  // no prices
                    if (line) {
                        const double v = source_value(x);
                        lo = std::min(lo, v);
                        hi = std::max(hi, v);
                    } else {
                        lo = std::min(lo, x.l);
                        hi = std::max(hi, x.h);
                    }
                }
                // The Pre/Post price while the newest bar is in view, so its tag stays on the axis.
                const double ev = extended_value();
                if (std::isfinite(ev) && b >= int(bars_.size()) - 1) {
                    lo = std::min(lo, ev);
                    hi = std::max(hi, ev);
                }
            } else if (l.kind == LayerKind::Indicator && lookup_) {
                const StudyView sv = lookup_(l.id);
                if (!sv.model || !sv.desc) continue;
                for (const auto& pd : sv.desc->panes) {
                    const int wp = l.pane;
                    if (wp == p.id && pd.fixed_min.has_value() && pd.fixed_max.has_value() && p.id != 0) {
                        fixed = true;
                        fmin = pd.fixed_min.value();
                        fmax = pd.fixed_max.value();
                    }
                }
                for (const auto& pd : sv.desc->plots) {
                    if (pd.is_level) {
                        if (p.id != 0) {
                            lo = std::min(lo, pd.level);
                            hi = std::max(hi, pd.level);
                        }
                        continue;
                    }
                    if (pd.style == tc::PlotStyle::Shapes || pd.style == tc::PlotStyle::Characters) continue;
                    // Hidden plots (switched off in the script or the Style tab) do not scale the pane.
                    const auto so = l.style["plots"].toObject()[QString::number(pd.id.value())].toObject();
                    if (!so["visible"].toBool(pd.visible)) continue;
                    auto it = sv.model->plots.find(pd.id.value());
                    if (it == sv.model->plots.end()) continue;
                    const auto& vals = it->second.values;
                    for (int i = std::max(0, a - pd.offset); i <= b - pd.offset && i < int(vals.size()); ++i)
                        if (std::isfinite(vals[i])) {
                            lo = std::min(lo, vals[i]);
                            hi = std::max(hi, vals[i]);
                        }
                    if (pd.style == tc::PlotStyle::Histogram || pd.style == tc::PlotStyle::Columns || pd.style == tc::PlotStyle::Area) {
                        lo = std::min(lo, pd.histbase);
                        hi = std::max(hi, pd.histbase);
                    }
                }
            }
        }
        };
        scan(false);
        if (!fixed && !(std::isfinite(lo) && std::isfinite(hi))) scan(true);
        if (fixed) {
            p.vmin = fmin;
            p.vmax = fmax;
        } else if (std::isfinite(lo) && std::isfinite(hi)) {
            if (hi - lo < 1e-12) {
                const double d = std::max(std::fabs(hi) * 0.01, 1e-6);
                lo -= d;
                hi += d;
            }
            // Default 8% margins; after Reset Axis the data fills the pane's centre `fit` share.
            const double pad = p.fit > 0 && p.fit < 1 ? (hi - lo) * (1.0 / p.fit - 1.0) / 2.0 : (hi - lo) * 0.08;
            p.vmin = lo - pad;
            p.vmax = hi + pad;
            if (p.log && p.vmin <= 0) p.vmin = lo * 0.92;
        } else {
            p.vmin = 0;
            p.vmax = 1;
        }
        p.min = p.vmin;
        p.max = p.vmax;
    }
}

// ================================================================ painting
void ChartView::resizeEvent(QResizeEvent*) { cache_valid_ = false; }

void ChartView::paintEvent(QPaintEvent*) {
    const qreal dpr = devicePixelRatioF();
    if (!cache_valid_ || cache_.size() != size() * dpr) {
        cache_ = QImage(size() * dpr, QImage::Format_ARGB32_Premultiplied);
        cache_.setDevicePixelRatio(dpr);
        QPainter cp(&cache_);
        log_.clear();
        render(cp);
        cache_valid_ = true;
    }
    QPainter p(this);
    p.drawImage(0, 0, cache_);
    render_overlay(p);
}

void ChartView::render(QPainter& p) {
    p.fillRect(rect(), theme_.bg);
    trade_geo_ = TradesGeo{};  // filled again below only while the Trades layer is shown and drawn
    order_geo_.clear();
    order_axis_tags_.clear();
    order_axis_prices_.clear();
    layout_panes();
    compute_ranges();
    p.setRenderHint(QPainter::Antialiasing, true);
    if (bars_.isEmpty()) {
        p.setPen(theme_.text);
        QString msg = series_ ? (notice_text().isEmpty() ? QString("No data in the store yet") : notice_text()) : QString("Loading…");
        if (series_ && !series_->pending.isEmpty()) msg = "Fetching history…";
        else if (series_ && !empty_hint_.isEmpty()) msg = empty_hint_;  // why there is no data
        p.drawText(rect().adjusted(40, 0, -40 - axis_w_, -xaxis_h_), Qt::AlignCenter | Qt::TextWordWrap, msg);
        for (const auto& pane : panes_) render_y_axis(p, pane);
        render_x_axis(p);
        return;
    }
    QVector<const LayerState*> order;
    for (const auto& l : layers_) order.push_back(&l);
    std::stable_sort(order.begin(), order.end(), [](const LayerState* a, const LayerState* b) { return a->z < b->z; });
    for (const auto& pane : panes_) {
        p.save();
        p.setClipRect(pane.plot);
        render_grid(p, pane);
        if (pane.id == panes_.front().id) render_extended_hours(p, pane);
        // Fill items go under every indicator line of the pane, so they never cover a source line.
        bool fills_drawn = false;
        auto draw_fills = [&] {
            if (fills_drawn) return;
            fills_drawn = true;
            for (const auto* f : order) {
                if (!f->visible || !is_fill(*f) || f->pane != pane.id) continue;
                p.setOpacity(std::clamp(f->opacity, 0.0, 1.0));
                render_fill_item(p, pane, *f);
                p.setOpacity(1.0);
            }
        };
        for (const auto* l : order) {
            if (!l->visible) continue;
            const bool in_pane = l->kind == LayerKind::Trades ? pane.id == 0  // the main pane only (0016)
                                 : l->pane == pane.id || (l->kind == LayerKind::Drawings && pane.id == 0) ||
                                       (l->kind == LayerKind::Volume && l->pane == pane.id);
            if (!in_pane) continue;
            if (is_fill(*l)) continue;  // drawn by draw_fills()
            if (l->kind == LayerKind::Indicator) draw_fills();
            p.setOpacity(std::clamp(l->opacity, 0.0, 1.0));
            switch (l->kind) {
                case LayerKind::Chart: render_chart_layer(p, pane, *l); break;
                case LayerKind::Volume: render_volume_layer(p, pane, *l); break;
                case LayerKind::Indicator: render_indicator_layer(p, pane, *l, 0); break;
                case LayerKind::Trigger: render_trigger_layer(p, pane, *l); break;
                case LayerKind::Drawings: render_drawings_layer(p, pane, *l); break;
                case LayerKind::Trades: render_trades_layer(p, pane, *l); break;
            }
            p.setOpacity(1.0);
        }
        draw_fills();  // a pane whose fills reference only levels still gets them
        if (pane.id == panes_.front().id) render_order_lines(p, pane);  // above every layer (B5)
        // Pending (being created) drawing.
        if (pane.id == 0 && tool_ != DrawTool::None && !pending_.isEmpty() && mouse_in_) {
            Drawing d;
            d.tool = tool_;
            d.anchors = pending_;
            d.anchors.push_back(anchor_at(mouse_, magnet_));
            render_drawing(p, pane, d, true);
        }
        p.restore();
        render_y_axis(p, pane);
        if (pane.id != panes_.front().id) {
            p.setPen(theme_.border);
            p.drawLine(0, pane.plot.top() - 1, width(), pane.plot.top() - 1);
        }
    }
    render_gaps(p);
    render_x_axis(p);
}

bool ChartView::is_fill(const LayerState& l) { return l.kind == LayerKind::Indicator && l.config.contains("fill"); }

bool ChartView::chart_visible() const {
    for (const auto& l : layers_)
        if (l.kind == LayerKind::Chart) return l.visible;
    return true;
}

std::optional<ChartView::LineRef> ChartView::line_ref(const QJsonObject& ref) const {
    // A plotted line or a level of an indicator item, from {"item": id, "plot": plot id}.
    if (!lookup_) return std::nullopt;
    const QString item = ref["item"].toString();
    const auto plot = static_cast<std::uint64_t>(ref["plot"].toDouble());
    const StudyView sv = lookup_(item);
    if (!sv.desc || !sv.model) return std::nullopt;
    const tc::PlotDecl* pd = sv.desc->plot(trading::PlotId(plot));
    if (!pd) return std::nullopt;
    LineRef r;
    r.offset = pd->offset;
    if (pd->is_level) {
        r.level = pd->level;
        r.is_level = true;
        return r;
    }
    auto it = sv.model->plots.find(plot);
    if (it == sv.model->plots.end()) return std::nullopt;
    r.values = &it->second.values;
    return r;
}

double ChartView::LineRef::at(int display_index) const {
    if (is_level) return level;
    const int i = display_index - offset;
    return values && i >= 0 && i < int(values->size()) ? (*values)[i] : NAN;
}

void ChartView::render_fill_item(QPainter& p, const Pane& pane, const LayerState& f) {
    // Between a centre line and an outlier line: one colour where the outlier is above the centre,
    // another where it is below. Runs split exactly at crossings, so the two colours meet cleanly.
    const QJsonObject cfg = f.config["fill"].toObject();
    const auto centre = line_ref(cfg["centre"].toObject());
    const auto outlier = line_ref(cfg["outlier"].toObject());
    if (!centre || !outlier) return;
    const QColor above(cfg["above"].toString()), below(cfg["below"].toString());
    const auto [a, b] = visible_range();
    QPolygonF top, bottom;
    int sign = 0;
    auto flush = [&] {
        if (top.size() >= 2 && sign != 0) {
            QPolygonF poly = top;
            for (int k = bottom.size() - 1; k >= 0; --k) poly << bottom[k];
            p.setPen(Qt::NoPen);
            p.setBrush(sign > 0 ? above : below);
            p.drawPolygon(poly);
        }
        top.clear();
        bottom.clear();
        sign = 0;
    };
    double pc = NAN, po = NAN;
    int prev = -1;
    for (int j = std::max(0, a - 1); j <= b + 1; ++j) {
        const double c = centre->at(j), o = outlier->at(j);
        if (!std::isfinite(c) || !std::isfinite(o)) {
            flush();
            prev = -1;
            continue;
        }
        const int s = o > c ? 1 : o < c ? -1 : 0;
        if (prev >= 0 && sign != 0 && s != 0 && s != sign) {
            // Crossing between prev and j: close this run at the crossing and start the next there.
            const double d0 = po - pc, d1 = o - c;
            const double t = d0 / (d0 - d1);
            const double x = x_of(prev + t * (j - prev));
            const double y = y_of(pane, pc + t * (c - pc));
            top << QPointF(x, y);
            bottom << QPointF(x, y);
            flush();
            top << QPointF(x, y);
            bottom << QPointF(x, y);
        }
        if (sign == 0 && s != 0) sign = s;
        top << QPointF(x_of(j), y_of(pane, o));
        bottom << QPointF(x_of(j), y_of(pane, c));
        pc = c;
        po = o;
        prev = j;
    }
    flush();
    push_log(QString("pane %1 fill %2").arg(pane.id).arg(f.id));
}

void ChartView::render_grid(QPainter& p, const Pane& pane) {
    p.setPen(QPen(theme_.grid, 1));
    const double step = nice_step(pane.vmax - pane.vmin, std::max(2, pane.plot.height() / 60));
    for (double v = std::ceil(pane.vmin / step) * step; v <= pane.vmax; v += step) {
        const double y = y_of(pane, v);
        p.drawLine(QPointF(pane.plot.left(), y), QPointF(pane.plot.right(), y));
    }
    // Vertical grid at the x-axis label positions.
    const auto [a, b] = visible_range();
    const int every = std::max(1, int(110 / spacing_));
    for (int i = a; i <= b; ++i)
        if (i % every == 0) p.drawLine(QPointF(x_of(i), pane.plot.top()), QPointF(x_of(i), pane.plot.bottom()));
}

void ChartView::render_chart_layer(QPainter& p, const Pane& pane, const LayerState&) {
    const auto [a, b] = visible_range();
    if (a > b) return;
    push_log(QString("pane %1 chart %2 bars %3..%4").arg(pane.id).arg(chart_type_key(cfg_.type)).arg(a).arg(b));
    const double w = std::max(1.0, spacing_ * 0.7);
    const bool lod = spacing_ < 2.0 && cfg_.type != ChartType::Line && cfg_.type != ChartType::SteppedLine &&
                     cfg_.type != ChartType::Kagi;
    if (lod) {
        // Level of detail: one min/max line per pixel column (design §9.4).
        p.setRenderHint(QPainter::Antialiasing, false);
        int col = -1;
        double lo = 0, hi = 0;
        bool up = true;
        auto flush = [&] {
            if (col < 0) return;
            p.setPen(up ? cfg_.up : cfg_.down);
            p.drawLine(QPointF(col, y_of(pane, hi)), QPointF(col, y_of(pane, lo)));
        };
        for (int i = a; i <= b; ++i) {
            const auto& x = bars_[i];
            if (is_placeholder(x)) continue;
            const int c = int(x_of(i));
            if (c != col) {
                flush();
                col = c;
                lo = x.l;
                hi = x.h;
                up = x.c >= x.o;
            } else {
                lo = std::min(lo, x.l);
                hi = std::max(hi, x.h);
                up = x.c >= x.o;
            }
        }
        flush();
        p.setRenderHint(QPainter::Antialiasing, true);
        return;
    }
    double max_vol = 0;
    if (cfg_.type == ChartType::VolumeCandles)
        for (int i = a; i <= b; ++i)
            if (std::isfinite(bars_[i].v)) max_vol = std::max(max_vol, bars_[i].v);
    switch (cfg_.type) {
        case ChartType::Line:
        case ChartType::SteppedLine: {
            QPainterPath path;
            bool started = false;
            double prev_y = 0;
            for (int i = a; i <= b; ++i) {
                if (is_placeholder(bars_[i])) {
                    started = false;  // the line breaks across a slot without data
                    continue;
                }
                const double x = x_of(i), y = y_of(pane, source_value(bars_[i]));
                if (!started) {
                    path.moveTo(x, y);
                    started = true;
                } else if (cfg_.type == ChartType::SteppedLine) {
                    path.lineTo(x, prev_y);
                    path.lineTo(x, y);
                } else {
                    path.lineTo(x, y);
                }
                prev_y = y;
            }
            p.setPen(QPen(cfg_.line, 2));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
            break;
        }
        case ChartType::Kagi: {
            for (int i = a; i <= b; ++i) {
                const auto& k = bars_[i];
                const bool yang = k.status & 4;
                const QColor c = yang ? cfg_.up : cfg_.down;
                p.setPen(QPen(c, yang ? 3.0 : 1.2));
                const double x = x_of(i);
                p.drawLine(QPointF(x, y_of(pane, k.o)), QPointF(x, y_of(pane, k.c)));
                if (i + 1 <= b) p.drawLine(QPointF(x, y_of(pane, k.c)), QPointF(x_of(i + 1), y_of(pane, k.c)));
            }
            break;
        }
        default: {
            for (int i = a; i <= b; ++i) {
                const auto& x = bars_[i];
                if (is_placeholder(x)) continue;  // drawn as a band by render_gaps()
                const double cx = x_of(i);
                bool up = x.c >= x.o;
                if (cfg_.type == ChartType::HollowCandles && i > 0) {
                    int k = i - 1;
                    while (k > 0 && is_placeholder(bars_[k])) --k;
                    if (!is_placeholder(bars_[k])) up = x.c >= bars_[k].c;
                }
                const QColor body = up ? cfg_.up : cfg_.down;
                const QColor wick = up ? cfg_.wick_up : cfg_.wick_down;
                const double yo = y_of(pane, x.o), yc = y_of(pane, x.c), yh = y_of(pane, x.h), yl = y_of(pane, x.l);
                if (cfg_.type == ChartType::Bars) {
                    p.setPen(QPen(body, std::max(1.0, spacing_ / 8)));
                    p.drawLine(QPointF(cx, yh), QPointF(cx, yl));
                    p.drawLine(QPointF(cx - w / 2, yo), QPointF(cx, yo));
                    p.drawLine(QPointF(cx, yc), QPointF(cx + w / 2, yc));
                    continue;
                }
                if (cfg_.type == ChartType::Renko) {
                    p.setPen(QPen(up ? cfg_.border_up : cfg_.border_down, 1));
                    p.setBrush(body);
                    p.drawRect(QRectF(cx - spacing_ * 0.45, std::min(yo, yc), spacing_ * 0.9, std::max(1.0, std::fabs(yc - yo))));
                    continue;
                }
                double bw = w;
                if (cfg_.type == ChartType::VolumeCandles) {
                    if (std::isfinite(x.v) && max_vol > 0) bw = std::clamp(x.v / max_vol, 0.15, 1.0) * spacing_;
                    else {
                        p.setPen(QPen(theme_.text, 1));
                        p.drawLine(QPointF(cx - 2, yl + 4), QPointF(cx + 2, yl + 4));  // "no volume" tick
                    }
                }
                p.setPen(QPen(wick, 1));
                p.drawLine(QPointF(cx, yh), QPointF(cx, std::min(yo, yc)));
                p.drawLine(QPointF(cx, std::max(yo, yc)), QPointF(cx, yl));
                const QRectF r(cx - bw / 2, std::min(yo, yc), bw, std::max(1.0, std::fabs(yc - yo)));
                const bool hollow = cfg_.type == ChartType::HollowCandles && x.c > x.o;
                p.setPen(QPen(up ? cfg_.border_up : cfg_.border_down, 1));
                // Built from only part of the data: hatched, so it is never taken for a complete bar.
                p.setBrush(hollow ? QBrush(Qt::NoBrush) : (x.status & kBarIncomplete) ? QBrush(body, Qt::Dense4Pattern) : QBrush(body));
                p.drawRect(r);
            }
        }
    }
    // Last-price, previous-close and Pre/Post lines. On an extended-hours chart the Pre/Post line takes the last-price
    // line's place: both are at the newest price.
    const double ev = extended_value();
    const bool ext_line = std::isfinite(ev) && cfg_.extended_price_line;
    if (cfg_.last_price_line && last_real(bars_) && !(ext_line && ext_.on_chart)) {
        const auto& last = *last_real(bars_);
        const QColor c = last.c >= last.o ? cfg_.up : cfg_.down;
        p.setPen(QPen(c, 1, Qt::DotLine));
        const double y = y_of(pane, last.c);
        p.drawLine(QPointF(pane.plot.left(), y), QPointF(pane.plot.right(), y));
    }
    if (cfg_.prev_close_line && last_real(bars_, 1)) {
        p.setPen(QPen(theme_.crosshair, 1, Qt::DashLine));
        const double y = y_of(pane, last_real(bars_, 1)->c);
        p.drawLine(QPointF(pane.plot.left(), y), QPointF(pane.plot.right(), y));
    }
    if (ext_line) {
        p.setPen(QPen(extended_colour(), 1, Qt::DotLine));
        const double y = y_of(pane, ev);
        p.drawLine(QPointF(pane.plot.left(), y), QPointF(pane.plot.right(), y));
        push_log("extended line " + fmt::plain(ev, decimals_));
    }
}

void ChartView::render_volume_layer(QPainter& p, const Pane& pane, const LayerState& l) {
    const auto [a, b] = visible_range();
    if (a > b) return;
    const bool own_pane = l.pane != 0;
    QRect band = pane.plot;
    if (!own_pane) band.setTop(pane.plot.bottom() - int(pane.plot.height() * l.style["height"].toDouble(0.2)));
    double maxv = 0;
    for (int i = a; i <= b; ++i)
        if (std::isfinite(bars_[i].v)) maxv = std::max(maxv, bars_[i].v);
    if (!(maxv > 0)) return;
    push_log(QString("pane %1 volume %2..%3").arg(pane.id).arg(a).arg(b));
    auto vy = [&](double v) { return band.bottom() - v / (own_pane ? std::max(maxv, pane.vmax) : maxv) * band.height() * (own_pane ? 1.0 : 0.95); };
    const double w = std::max(1.0, spacing_ * 0.7);
    for (int i = a; i <= b; ++i) {
        const auto& x = bars_[i];
        if (!std::isfinite(x.v)) continue;  // missing volume draws no bar, never zero
        QColor c = x.c >= x.o ? cfg_.up : cfg_.down;
        c.setAlpha(140);
        const QRectF r(x_of(i) - w / 2, vy(x.v), w, band.bottom() - vy(x.v));
        if (is_provisional(x)) {
            p.fillRect(r, QBrush(c, Qt::BDiagPattern));  // provisional (partial volume until finalised)
            p.setPen(QPen(c, 1));
            p.setBrush(Qt::NoBrush);
            p.drawRect(r);
        } else {
            p.fillRect(r, c);
        }
    }
    // Optional volume moving average (local display aid, not an indicator layer).
    const int ma = l.style["ma"].toInt(20);
    if (l.style["show_ma"].toBool(true) && ma > 1) {
        QPainterPath path;
        bool started = false;
        for (int i = std::max(a, ma - 1); i <= b; ++i) {
            double s = 0;
            bool ok = true;
            for (int k = i - ma + 1; k <= i; ++k) {
                if (!std::isfinite(bars_[k].v)) {
                    ok = false;
                    break;
                }
                s += bars_[k].v;
            }
            if (!ok) {
                started = false;
                continue;
            }
            const QPointF pt(x_of(i), vy(s / ma));
            if (!started) {
                path.moveTo(pt);
                started = true;
            } else {
                path.lineTo(pt);
            }
        }
        p.setPen(QPen(QColor(255, 152, 0, 200), 1.2));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
}

void ChartView::render_indicator_layer(QPainter& p, const Pane& pane, const LayerState& l, int) {
    if (!lookup_) return;
    const StudyView sv = lookup_(l.id);
    if (!sv.model || !sv.desc) return;
    const auto& m = *sv.model;
    const auto& d = *sv.desc;
    const auto [a, b] = visible_range();
    const QJsonObject overrides = l.style["plots"].toObject();
    auto plot_visible = [&](const tc::PlotDecl& pd) {
        const auto o = overrides[QString::number(pd.id.value())].toObject();
        return o["visible"].toBool(pd.visible);
    };
    auto plot_color = [&](const tc::PlotDecl& pd) {
        const auto o = overrides[QString::number(pd.id.value())].toObject();
        const QColor c(o["color"].toString());
        return c.isValid() ? c : qc(pd.color);
    };
    auto plot_width = [&](const tc::PlotDecl& pd) {
        const auto o = overrides[QString::number(pd.id.value())].toObject();
        return o["width"].toDouble(pd.line_width);
    };
    // Backgrounds.
    if (!m.backgrounds.empty()) {
        for (auto it = m.backgrounds.lower_bound(a); it != m.backgrounds.end() && it->first <= b; ++it) {
            const double x = x_of(double(it->first));
            p.fillRect(QRectF(x - spacing_ / 2, pane.plot.top(), spacing_, pane.plot.height()), qc_packed(it->second));
        }
    }
    // Fills.
    for (const auto& f : d.fills) {
        const tc::PlotDecl* pa = d.plot(f.a);
        const tc::PlotDecl* pb = f.use_level ? nullptr : d.plot(f.b);
        if (!pa) continue;
        QColor fc = qc(f.color);
        p.setPen(Qt::NoPen);
        p.setBrush(fc);
        if (pa->is_level && (f.use_level || (pb && pb->is_level))) {
            const double y1 = y_of(pane, pa->level), y2 = y_of(pane, f.use_level ? f.level : pb->level);
            p.drawRect(QRectF(pane.plot.left(), std::min(y1, y2), pane.plot.width(), std::fabs(y2 - y1)));
            continue;
        }
        auto values = [&](const tc::PlotDecl* pd) -> const std::vector<double>* {
            if (!pd || pd->is_level) return nullptr;
            auto it = m.plots.find(pd->id.value());
            return it == m.plots.end() ? nullptr : &it->second.values;
        };
        const auto* va = values(pa);
        const auto* vb = values(pb);
        if (!va) continue;
        const int off = pa->offset;  // a fill follows its first plot's offset
        QPolygonF top, bottom;
        auto flush = [&] {
            if (top.size() >= 2) {
                QPolygonF poly = top;
                for (int k = bottom.size() - 1; k >= 0; --k) poly << bottom[k];
                p.drawPolygon(poly);
            }
            top.clear();
            bottom.clear();
        };
        for (int i = std::max(0, a - off); i <= b - off; ++i) {
            const double x1 = i < int(va->size()) ? (*va)[i] : NAN;
            const double x2 = f.use_level ? f.level : (pb && pb->is_level) ? pb->level : (vb && i < int(vb->size()) ? (*vb)[i] : NAN);
            if (!std::isfinite(x1) || !std::isfinite(x2)) {
                flush();
                continue;
            }
            top << QPointF(x_of(i + off), y_of(pane, x1));
            bottom << QPointF(x_of(i + off), y_of(pane, x2));
        }
        flush();
    }
    // Plots and levels.
    for (const auto& pd : d.plots) {
        if (!plot_visible(pd)) continue;
        const QColor col = plot_color(pd);
        const double lw = plot_width(pd);
        if (pd.is_level) {
            p.setPen(QPen(col, lw, ntf_pen(static_cast<std::uint32_t>(pd.line_style) + 1)));
            const double y = y_of(pane, pd.level);
            p.drawLine(QPointF(pane.plot.left(), y), QPointF(pane.plot.right(), y));
            continue;
        }
        auto it = m.plots.find(pd.id.value());
        if (it == m.plots.end()) continue;
        const auto& vals = it->second.values;
        const auto& pdat = it->second;
        push_log(QString("pane %1 layer %2 plot %3 %4").arg(pane.id).arg(l.id).arg(pd.id.value()).arg(QString::fromStdString(std::string(tc::to_string(pd.style)))));
        auto point_color = [&](int i) {
            if (pdat.any_color && i < int(pdat.colors.size()) && pdat.color_present[i]) return qc_packed(pdat.colors[i]);
            return col;
        };
        // A plot offset shifts the drawing by whole bars; values stay on their own bar.
        const int off = pd.offset;
        auto x_of = [this, off](double i) { return ChartView::x_of(i + off); };
        const int a = std::max(0, visible_range().first - off);
        const int last = std::min<int>(b - off, int(vals.size()) - 1);
        switch (pd.style) {
            case tc::PlotStyle::Line:
            case tc::PlotStyle::StepLine:
            case tc::PlotStyle::StepLineDiamond:
            case tc::PlotStyle::Area: {
                if (pdat.any_color && pd.style == tc::PlotStyle::Line) {
                    for (int i = std::max(a, 1); i <= last; ++i) {
                        if (!std::isfinite(vals[i]) || !std::isfinite(vals[i - 1])) continue;
                        p.setPen(QPen(point_color(i), lw));
                        p.drawLine(QPointF(x_of(i - 1), y_of(pane, vals[i - 1])), QPointF(x_of(i), y_of(pane, vals[i])));
                    }
                    break;
                }
                QPainterPath path;
                bool started = false;
                double py = 0;
                QPolygonF area;
                for (int i = a; i <= last; ++i) {
                    if (!std::isfinite(vals[i])) {
                        started = false;
                        continue;
                    }
                    const double x = x_of(i), y = y_of(pane, vals[i]);
                    if (!started) {
                        path.moveTo(pd.style == tc::PlotStyle::Line || pd.style == tc::PlotStyle::Area ? x : x - spacing_ / 2, y);
                        started = true;
                    } else if (pd.style == tc::PlotStyle::Line || pd.style == tc::PlotStyle::Area) {
                        path.lineTo(x, y);
                    } else {
                        path.lineTo(x - spacing_ / 2, py);
                        path.lineTo(x - spacing_ / 2, y);
                    }
                    if (pd.style == tc::PlotStyle::StepLine) path.lineTo(x + spacing_ / 2, y);
                    if (pd.style == tc::PlotStyle::Area) area << QPointF(x, y);
                    py = y;
                }
                if (pd.style == tc::PlotStyle::Area && area.size() >= 2) {
                    QPolygonF poly = area;
                    const double yb = y_of(pane, pd.histbase);
                    poly << QPointF(area.back().x(), yb) << QPointF(area.front().x(), yb);
                    QColor fc = col;
                    fc.setAlpha(50);
                    p.setPen(Qt::NoPen);
                    p.setBrush(fc);
                    p.drawPolygon(poly);
                }
                p.setPen(QPen(col, lw));
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);
                break;
            }
            case tc::PlotStyle::Histogram:
            case tc::PlotStyle::Columns: {
                const double yb = y_of(pane, pd.histbase);
                const double bw = pd.style == tc::PlotStyle::Columns ? std::max(1.0, spacing_ * 0.7) : std::max(1.0, lw);
                for (int i = a; i <= last; ++i) {
                    if (!std::isfinite(vals[i])) continue;
                    const double y = y_of(pane, vals[i]);
                    p.fillRect(QRectF(x_of(i) - bw / 2, std::min(y, yb), bw, std::max(1.0, std::fabs(yb - y))), point_color(i));
                }
                break;
            }
            case tc::PlotStyle::Circles:
            case tc::PlotStyle::Crosses: {
                for (int i = a; i <= last; ++i) {
                    if (!std::isfinite(vals[i])) continue;
                    draw_marker(p, pd.style == tc::PlotStyle::Circles ? "circle" : "cross", QPointF(x_of(i), y_of(pane, vals[i])),
                                std::max(2.0, lw * 1.5), point_color(i));
                }
                break;
            }
            case tc::PlotStyle::Shapes:
            case tc::PlotStyle::Characters: {
                const QString shape = QString::fromStdString(std::string(tc::to_string(pd.shape)));
                for (int i = a; i <= last; ++i) {
                    if (!std::isfinite(vals[i]) || i >= bars_.size() || is_placeholder(bars_[i])) continue;
                    double y;
                    switch (pd.location) {
                        case tc::Location::AboveBar: y = y_of(pane, bars_[i].h) - 10; break;
                        case tc::Location::BelowBar: y = y_of(pane, bars_[i].l) + 10; break;
                        case tc::Location::Top: y = pane.plot.top() + 10; break;
                        case tc::Location::Bottom: y = pane.plot.bottom() - 10; break;
                        default: y = y_of(pane, vals[i]);
                    }
                    if (pd.style == tc::PlotStyle::Characters) {
                        p.setPen(point_color(i));
                        p.drawText(QRectF(x_of(i) - 10, y - 8, 20, 16), Qt::AlignCenter, QString::fromStdString(pd.character));
                    } else {
                        draw_marker(p, shape, QPointF(x_of(i), y), std::max(3.0, std::min(7.0, spacing_ * 0.45)), point_color(i));
                    }
                }
                break;
            }
        }
    }
    // Price histograms (volume profile).
    for (const auto& [id, h] : m.histograms) {
        const auto& s = h.spec;
        if (s.rows.empty()) continue;
        const double x0 = x_of_time(s.time_start) - spacing_ / 2;
        const double x1 = x_of_time(s.time_end) - spacing_ / 2;
        if (!std::isfinite(x0) || !std::isfinite(x1) || x1 < pane.plot.left() || x0 > pane.plot.right()) continue;
        double maxv = 0;
        for (const auto& r : s.rows) maxv = std::max(maxv, r.value_a + r.value_b);
        if (!(maxv > 0)) continue;
        const double span = (x1 - x0) * s.width_fraction;
        if (s.value_area_low.has_value() && s.value_area_high.has_value()) {
            const double ya = y_of(pane, s.value_area_high.value()), yb = y_of(pane, s.value_area_low.value());
            p.fillRect(QRectF(x0, ya, x1 - x0, yb - ya), qc(s.value_area_color));
        }
        for (const auto& r : s.rows) {
            const double yt = y_of(pane, r.price_high), yb = y_of(pane, r.price_low);
            const double hgt = std::max(1.0, yb - yt - 1);
            const double wa = span * r.value_a / maxv, wb = span * r.value_b / maxv;
            if (s.grow_from_start) {
                p.fillRect(QRectF(x0, yt, wa, hgt), qc(s.color_a));
                p.fillRect(QRectF(x0 + wa, yt, wb, hgt), qc(s.color_b));
            } else {
                p.fillRect(QRectF(x1 - wa - wb, yt, wb, hgt), qc(s.color_b));
                p.fillRect(QRectF(x1 - wa, yt, wa, hgt), qc(s.color_a));
            }
        }
        if (s.poc_price.has_value()) {
            p.setPen(QPen(qc(s.poc_color), 1.5));
            const double y = y_of(pane, s.poc_price.value());
            p.drawLine(QPointF(x0, y), QPointF(x1, y));
        }
        push_log(QString("pane %1 layer %2 histogram rows %3").arg(pane.id).arg(l.id).arg(s.rows.size()));
    }
    // Script-owned drawing objects.
    for (const auto& [id, o] : m.drawings) {
        auto pt = [&](const tc::ChartPoint& cp) {
            const double x = cp.kind == tc::ChartPoint::Kind::BarIndex ? x_of(double(cp.bar)) : x_of_time(cp.time);
            return QPointF(x, y_of(pane, cp.price));
        };
        if (o.points.empty()) continue;
        switch (o.type) {
            case tc::ObjectType::Line:
            case tc::ObjectType::Polyline: {
                if (o.points.size() < 2) break;
                p.setPen(QPen(qc(o.color), o.line_width, ntf_pen(o.style)));
                QPointF a1 = pt(o.points[0]), a2 = pt(o.points[1]);
                if (o.extension & 1) a1.setX(pane.plot.left());
                if (o.extension & 2) a2.setX(pane.plot.right());
                p.drawLine(a1, a2);
                break;
            }
            case tc::ObjectType::Box: {
                if (o.points.size() < 2) break;
                const QRectF r(pt(o.points[0]), pt(o.points[1]));
                p.setPen(QPen(qc(o.color), o.line_width));
                p.setBrush(qc(o.fill));
                p.drawRect(r.normalized());
                if (!o.text.empty()) {
                    p.setPen(qc(o.text_color));
                    p.drawText(r.normalized(), Qt::AlignCenter, QString::fromStdString(o.text));
                }
                break;
            }
            case tc::ObjectType::Label: {
                const QPointF c = pt(o.points[0]);
                const QString text = QString::fromStdString(o.text);
                QFont f = font();
                if (o.font_size > 0) f.setPointSizeF(o.font_size);
                p.setFont(f);
                const QFontMetrics fm(f);
                QRectF r(0, 0, fm.horizontalAdvance(text) + 10, fm.height() + 4);
                if (o.style == 5 || o.halign == 1) r.moveTopLeft(QPointF(c.x() + 4, c.y() - r.height() / 2));
                else r.moveCenter(c);
                if (qc(o.fill).alpha() > 0) {
                    p.setPen(Qt::NoPen);
                    p.setBrush(qc(o.fill));
                    p.drawRoundedRect(r, 3, 3);
                }
                p.setPen(qc(o.text_color));
                p.drawText(r, Qt::AlignCenter, text);
                p.setFont(font());
                break;
            }
            default: {
                draw_marker(p, "circle", pt(o.points[0]), 4, qc(o.color));
            }
        }
    }
    // Tables, anchored to the pane corners.
    for (const auto& [id, t] : m.tables) {
        const auto& s = t.spec;
        const QFontMetrics fm(font());
        QVector<int> colw(int(s.columns), 30);
        for (const auto& c : s.cells)
            if (c.column < s.columns) colw[int(c.column)] = std::max(colw[int(c.column)], fm.horizontalAdvance(QString::fromStdString(c.text)) + 12);
        int tw = 0;
        for (int w : colw) tw += w;
        const int rh = fm.height() + 6, th = rh * int(s.rows);
        int x0 = pane.plot.left() + 8, y0 = pane.plot.top() + 8;
        const int an = static_cast<int>(s.anchor);
        if (an % 3 == 0) x0 = pane.plot.right() - tw - 8;
        else if (an % 3 == 2) x0 = pane.plot.center().x() - tw / 2;
        if (an >= 7) y0 = pane.plot.bottom() - th - 8;
        else if (an >= 4) y0 = pane.plot.center().y() - th / 2;
        p.setPen(QPen(qc(s.frame), s.frame_width));
        p.setBrush(qc(s.background));
        p.drawRect(QRect(x0, y0, tw, th));
        for (const auto& c : s.cells) {
            int cx = x0;
            for (int k = 0; k < int(c.column) && k < colw.size(); ++k) cx += colw[k];
            const QRect cr(cx, y0 + int(c.row) * rh, c.column < s.columns ? colw[int(c.column)] : 30, rh);
            if (qc(c.background).alpha() > 0) p.fillRect(cr, qc(c.background));
            p.setPen(qc(c.text_color));
            p.drawText(cr, Qt::AlignCenter, QString::fromStdString(c.text));
        }
    }
}

QVector<double> ChartView::operand_values(const Operand& op) const {
    QVector<double> v(bars_.size(), NAN);
    if (op.kind == "const") {
        v.fill(op.value);
        return v;
    }
    if (op.kind == "plot") {
        if (!lookup_) return v;
        const StudyView sv = lookup_(op.layer);
        if (!sv.model) return v;
        auto it = sv.model->plots.find(op.plot);
        if (it == sv.model->plots.end()) return v;
        for (int i = 0; i < v.size() && i < int(it->second.values.size()); ++i) v[i] = it->second.values[i];
        return v;
    }
    ChartConfig c = cfg_;
    for (int i = 0; i < bars_.size(); ++i) {
        const auto& b = bars_[i];
        v[i] = op.field == "open" ? b.o : op.field == "high" ? b.h : op.field == "low" ? b.l
               : op.field == "volume" ? b.v : op.field == "hl2" ? (b.h + b.l) / 2 : op.field == "hlc3" ? (b.h + b.l + b.c) / 3 : b.c;
    }
    return v;
}

void ChartView::trigger_marks(const LayerState& l, QVector<char>& marks, QVector<char>& holds) {
    const TriggerRule r = TriggerRule::from_json(l.config["rule"].toObject());
    marks = QVector<char>(bars_.size(), 0);
    holds = QVector<char>(bars_.size(), 0);
    if (r.source == "alert") {
        if (!lookup_) return;
        const StudyView sv = lookup_(r.alert_layer);
        if (!sv.model) return;
        for (const auto& a : sv.model->alerts)
            if (QString::fromStdString(a.key) == r.alert_key && a.bar_index >= 0 && a.bar_index < marks.size()) marks[int(a.bar_index)] = 1;
        return;
    }
    holds = evaluate_rule(r, operand_values(r.a), operand_values(r.b), operand_values(r.b2));
    if (r.op == TriggerOp::CrossesAbove || r.op == TriggerOp::CrossesBelow) marks = holds;
    else marks = edges(holds);
    // Once per bar close: the live (unconfirmed) bar is not marked.
    if (r.frequency == "once_per_bar_close" && series_ && !series_->tail.isEmpty() && !marks.isEmpty()) marks.back() = 0;
}

QVector<TriggerHit> ChartView::trigger_hits(const QString& layer_id) {
    QVector<TriggerHit> out;
    for (const auto& l : layers_) {
        if (l.id != layer_id || l.kind != LayerKind::Trigger) continue;
        QVector<char> marks, holds;
        trigger_marks(l, marks, holds);
        const TriggerRule r = TriggerRule::from_json(l.config["rule"].toObject());
        for (int i = 0; i < marks.size(); ++i)
            if (marks[i]) out.push_back({l.id, i, i < times_.size() ? times_[i] : 0, r.message});
    }
    return out;
}

void ChartView::render_trigger_layer(QPainter& p, const Pane& pane, const LayerState& l) {
    if (pane.id != 0) return;
    QVector<char> marks, holds;
    trigger_marks(l, marks, holds);
    const TriggerRule r = TriggerRule::from_json(l.config["rule"].toObject());
    const auto [a, b] = visible_range();
    int count = 0;
    for (int i = a; i <= b && i < marks.size(); ++i) {
        if (r.background && holds.value(i)) {
            QColor c = r.color;
            c.setAlpha(35);
            p.fillRect(QRectF(x_of(i) - spacing_ / 2, pane.plot.top(), spacing_, pane.plot.height()), c);
        }
        if (!marks[i]) continue;
        ++count;
        const auto& bar = bars_[i];
        if (is_placeholder(bar)) continue;
        double y = r.position == "above" ? y_of(pane, bar.h) - 12 : r.position == "price" ? y_of(pane, bar.c) : y_of(pane, bar.l) + 12;
        draw_marker(p, r.marker, QPointF(x_of(i), y), std::max(4.0, std::min(8.0, spacing_ * 0.5)), r.color);
        if (r.label && spacing_ >= 6) {
            p.setPen(r.color);
            p.drawText(QPointF(x_of(i) + 6, y + (r.position == "above" ? -4 : 12)), l.name);
        }
    }
    push_log(QString("pane 0 trigger %1 markers %2").arg(l.id).arg(count));
}

QVector<QPointF> ChartView::drawing_points(const Pane& pane, const Drawing& d) const {
    QVector<QPointF> pts;
    for (const auto& a : d.anchors) {
        double price = a.price;
        if (convert_) price = convert_(a.t, a.price);
        const double x = x_of_time(a.t);
        pts.push_back(QPointF(x, std::isfinite(price) ? y_of(pane, price) : NAN));
    }
    return pts;
}

void ChartView::render_drawing(QPainter& p, const Pane& pane, const Drawing& d, bool selected) {
    const auto pts = drawing_points(pane, d);
    if (pts.isEmpty()) return;
    for (const auto& q : pts)
        if (!std::isfinite(q.y())) return;  // no conversion rate for an anchor
    QPen pen(d.color, d.width, pen_style(d.line_style));
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    const QRect r = pane.plot;
    auto extend = [&](QPointF a, QPointF b, bool both) -> QLineF {
        if (std::fabs(b.x() - a.x()) < 1e-6) return QLineF(a.x(), r.top(), a.x(), r.bottom());
        const double k = (b.y() - a.y()) / (b.x() - a.x());
        const double xr = b.x() >= a.x() ? r.right() : r.left();
        QPointF end(xr, a.y() + k * (xr - a.x()));
        if (!both) return QLineF(a, end);
        const double xl = b.x() >= a.x() ? r.left() : r.right();
        return QLineF(QPointF(xl, a.y() + k * (xl - a.x())), end);
    };
    switch (d.tool) {
        case DrawTool::TrendLine:
            if (pts.size() >= 2) p.drawLine(pts[0], pts[1]);
            break;
        case DrawTool::Ray:
            if (pts.size() >= 2) p.drawLine(extend(pts[0], pts[1], false));
            break;
        case DrawTool::ExtendedLine:
            if (pts.size() >= 2) p.drawLine(extend(pts[0], pts[1], true));
            break;
        case DrawTool::HorizontalLine:
            p.drawLine(QPointF(r.left(), pts[0].y()), QPointF(r.right(), pts[0].y()));
            p.drawText(QPointF(r.right() - 70, pts[0].y() - 3), fmt::price(d.anchors[0].price, decimals_));
            break;
        case DrawTool::HorizontalRay:
            p.drawLine(pts[0], QPointF(r.right(), pts[0].y()));
            break;
        case DrawTool::VerticalLine:
            p.drawLine(QPointF(pts[0].x(), r.top()), QPointF(pts[0].x(), r.bottom()));
            break;
        case DrawTool::Rectangle:
            if (pts.size() >= 2) {
                p.setBrush(d.fill);
                p.drawRect(QRectF(pts[0], pts[1]).normalized());
            }
            break;
        case DrawTool::ParallelChannel:
            if (pts.size() >= 2) {
                p.drawLine(pts[0], pts[1]);
                if (pts.size() >= 3) {
                    const QPointF off = pts[2] - pts[0];
                    const QPointF d2 = QPointF(0, off.y() - (pts[1].y() - pts[0].y()) * (pts[2].x() - pts[0].x()) / std::max(1e-6, pts[1].x() - pts[0].x()));
                    p.drawLine(pts[0] + d2, pts[1] + d2);
                    QPolygonF poly{pts[0], pts[1], pts[1] + d2, pts[0] + d2};
                    p.setPen(Qt::NoPen);
                    p.setBrush(d.fill);
                    p.drawPolygon(poly);
                }
            }
            break;
        case DrawTool::Fibonacci:
            if (pts.size() >= 2) {
                // Level f is at second point + f x (first - second). Bands between consecutive
                // levels (in level order) are shaded in the lower level's colour when filling is on
                // for the drawing and that level; the lines and labels go on top in each level's colour.
                const double p0 = d.anchors[0].price, p1 = d.anchors[1].price;
                const double xl = std::min(pts[0].x(), pts[1].x()), xr = r.right();
                QVector<FibLevel> levels = d.fib_levels;
                std::sort(levels.begin(), levels.end(), [](const FibLevel& a, const FibLevel& b) { return a.value < b.value; });
                auto price_of = [&](double f) { return p1 + (p0 - p1) * f; };
                auto y_at = [&](double f) {
                    const double price = price_of(f);
                    return y_of(pane, convert_ ? convert_(d.anchors[1].t, price) : price);
                };
                if (d.fib_fill) {
                    p.setPen(Qt::NoPen);
                    for (int i = 0; i + 1 < levels.size(); ++i) {
                        if (!levels[i].fill) continue;
                        QColor c = levels[i].color;
                        c.setAlphaF(c.alphaF() * std::clamp(d.fib_fill_opacity, 0, 100) / 100.0);
                        p.setBrush(c);
                        const double ya = y_at(levels[i].value), yb = y_at(levels[i + 1].value);
                        p.drawRect(QRectF(QPointF(xl, std::min(ya, yb)), QPointF(xr, std::max(ya, yb))));
                    }
                    p.setBrush(Qt::NoBrush);
                }
                for (const auto& lv : levels) {
                    const double y = y_at(lv.value);
                    p.setPen(QPen(lv.color, d.width, pen_style(d.line_style)));
                    p.drawLine(QPointF(xl, y), QPointF(xr, y));
                    p.drawText(QPointF(xl + 4, y - 3),
                               QString("%1  (%2)").arg(fmt::number(lv.value, 3), fmt::price(price_of(lv.value), decimals_)));
                }
                p.setPen(QPen(d.color, 1, Qt::DashLine));
                p.drawLine(pts[0], pts[1]);
                push_log(QString("fib levels %1 fill %2").arg(levels.size()).arg(d.fib_fill ? "on" : "off"));
            }
            break;
        case DrawTool::Text: {
            QFont f = font();
            f.setPointSize(d.font_size);
            p.setFont(f);
            p.setPen(d.color);
            p.drawText(pts[0], d.text.isEmpty() ? QStringLiteral("Text") : d.text);
            p.setFont(font());
            break;
        }
        case DrawTool::Arrow:
            if (pts.size() >= 2) {
                p.drawLine(pts[0], pts[1]);
                const QLineF ln(pts[1], pts[0]);
                const double ang = std::atan2(-ln.dy(), ln.dx());
                const QPointF a1 = pts[1] + QPointF(std::cos(ang + 0.4) * 12, -std::sin(ang + 0.4) * 12);
                const QPointF a2 = pts[1] + QPointF(std::cos(ang - 0.4) * 12, -std::sin(ang - 0.4) * 12);
                p.setBrush(d.color);
                p.drawPolygon(QPolygonF{pts[1], a1, a2});
            }
            break;
        case DrawTool::Measure:
            if (pts.size() >= 2) {
                const QRectF box = QRectF(pts[0], pts[1]).normalized();
                const double dp = d.anchors[1].price - d.anchors[0].price;
                QColor c = dp >= 0 ? cfg_.up : cfg_.down;
                c.setAlpha(45);
                p.fillRect(box, c);
                p.setPen(dp >= 0 ? cfg_.up : cfg_.down);
                const double pct = d.anchors[0].price != 0 ? 100.0 * dp / d.anchors[0].price : NAN;
                const int bars = int(std::round(index_at(pts[1].x()) - index_at(pts[0].x())));
                p.drawText(box.adjusted(4, 4, -4, -4), Qt::AlignCenter,
                           QString("%1 (%2%)\n%3 bars").arg(fmt::price(dp, decimals_)).arg(fmt::number(pct, 2)).arg(bars));
            }
            break;
        case DrawTool::None: break;
    }
    if (selected) {
        p.setPen(QPen(theme_.accent, 1));
        p.setBrush(theme_.bg);
        for (const auto& q : pts) p.drawEllipse(q, 4, 4);
    }
}

void ChartView::render_drawings_layer(QPainter& p, const Pane& pane, const LayerState& l) {
    if (pane.id != 0) return;
    QVector<const Drawing*> ds;
    for (const auto& d : drawings_)
        if (d.layer == l.id && d.visible_on(interval_)) ds.push_back(&d);
    std::stable_sort(ds.begin(), ds.end(), [](const Drawing* a, const Drawing* b) { return a->z < b->z; });
    for (const auto* d : ds) render_drawing(p, pane, *d, d->uid == selected_);
    push_log(QString("pane 0 drawings %1 count %2").arg(l.id).arg(ds.size()));
}

// ================================================================ trades (decision 0016, C3)
namespace {

constexpr double kTradeMarkHit = 8.0;  // px beyond a marker's edge that still finds its trade (O10)
constexpr double kTradeLineHit = 5.0;  // px from a line, an open line or a tick (O10)
constexpr int kTradeSlots = 3;         // marks drawn on one side of a bar; the rest are a "+N" chip (CV2)
constexpr qint64 kTradeBeforeFirstBar = 12 * 3600000LL;  // a fill this close before the first bar goes on it (CV1)

double seg_distance(QPointF p, QPointF a, QPointF b) {
    const QPointF d = b - a;
    const double len2 = d.x() * d.x() + d.y() * d.y();
    const double u = len2 > 0 ? std::clamp(((p.x() - a.x()) * d.x() + (p.y() - a.y()) * d.y()) / len2, 0.0, 1.0) : 0.0;
    const QPointF q = a + d * u;
    return std::hypot(p.x() - q.x(), p.y() - q.y());
}

bool same_number(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }

// Whether two overlays draw the same picture: everything but the cards' text (an open trade's mark and unrealised P&L).
bool same_drawing(const TradeOverlay& a, const TradeOverlay& b) {
    if (a.trades.size() != b.trades.size() || a.marks.size() != b.marks.size() || a.links.size() != b.links.size() ||
        a.badges.size() != b.badges.size() || a.open_lines.size() != b.open_lines.size())
        return false;
    for (int i = 0; i < a.trades.size(); ++i) {
        const auto &x = a.trades[i], &y = b.trades[i];
        if (x.id != y.id || x.result != y.result || x.option != y.option || x.open != y.open) return false;
    }
    for (int i = 0; i < a.marks.size(); ++i) {
        const auto &x = a.marks[i], &y = b.marks[i];
        if (x.trade != y.trade || x.leg != y.leg || x.time != y.time || !same_number(x.price, y.price) || x.option != y.option ||
            x.buy != y.buy || x.opening != y.opening || x.expiry != y.expiry || x.above != y.above || x.ring != y.ring ||
            x.label != y.label || x.filled_et != y.filled_et)
            return false;
    }
    for (int i = 0; i < a.links.size(); ++i)
        if (a.links[i].trade != b.links[i].trade || a.links[i].from != b.links[i].from || a.links[i].to != b.links[i].to) return false;
    for (int i = 0; i < a.badges.size(); ++i)
        if (a.badges[i].trade != b.badges[i].trade || a.badges[i].mark != b.badges[i].mark || a.badges[i].text != b.badges[i].text ||
            a.badges[i].role != b.badges[i].role)
            return false;
    for (int i = 0; i < a.open_lines.size(); ++i)
        if (a.open_lines[i].trade != b.open_lines[i].trade || a.open_lines[i].from != b.open_lines[i].from ||
            !same_number(a.open_lines[i].price, b.open_lines[i].price))
            return false;
    return true;
}

}  // namespace

QColor ChartView::trade_colour(TradeColourRole r) const {
    // O6: the side in blue or magenta, P&L in the chart's up and down colours, open trades in amber; per theme.
    const bool dark = theme_.dark;
    switch (r) {
        case TradeColourRole::Buy: return dark ? QColor(66, 133, 244) : QColor(21, 101, 192);
        case TradeColourRole::Sell: return dark ? QColor(224, 64, 251) : QColor(170, 0, 170);
        case TradeColourRole::Win: return cfg_.up;
        case TradeColourRole::Loss: return cfg_.down;
        case TradeColourRole::Scratch: return theme_.text;
        case TradeColourRole::Open: return dark ? QColor(255, 179, 0) : QColor(230, 126, 0);
    }
    return theme_.text;
}

// ---------------------------------------------------------------- order lines (bracket plan B5)
void ChartView::set_order_overlay(OrderOverlay o) {
    if (o == orders_) return;
    orders_ = std::move(o);
    // The last paint's geometry is of the old lines: nothing is hit until the new ones are painted.
    order_geo_.clear();
    close_pressed_.clear();
    // A drag whose line went away, or can't be dragged any more, ends: a draft discarded or sent (B6), a working order that
    // filled, ended or changed under the pointer (B7). Nothing more is emitted for it.
    if (drag_ == Drag::OrderLine &&
        std::none_of(orders_.lines.cbegin(), orders_.lines.cend(), [&](const OrderLine& l) { return (l.draft || l.grip) && l.order_ref == drag_ref_; })) {
        drag_ = Drag::None;
        drag_ref_.clear();
        drag_armed_ = false;
        setCursor(Qt::ArrowCursor);
    }
    invalidate();
}

void ChartView::set_bracket_tool(bool on) {
    if (bracket_tool_ == on) return;
    bracket_tool_ = on;
    if (on && tool_ != DrawTool::None) set_tool(DrawTool::None);
    Q_EMIT bracket_tool_changed(on);
    setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
    update();
}

std::optional<double> ChartView::price_at(const QPoint& pt) const {
    const Pane* main = pane(0);
    if (!main || convert_ || bars_.isEmpty() || !main->plot.contains(pt)) return std::nullopt;
    const double v = value_at(*main, pt.y());
    if (!std::isfinite(v)) return std::nullopt;
    return v;
}

const ChartView::OrderGeo* ChartView::order_geo(int line) const {
    for (const auto& g : order_geo_)
        if (g.line == line) return &g;
    return nullptr;
}

QRectF ChartView::order_tag_rect(int line) const {
    const auto* g = order_geo(line);
    return g ? g->tag : QRectF();
}
QRectF ChartView::order_grip_rect(int line) const {
    const auto* g = order_geo(line);
    return g ? g->grip : QRectF();
}
QRectF ChartView::order_close_rect(int line) const {
    const auto* g = order_geo(line);
    return g ? g->close : QRectF();
}

ChartView::OrderHit ChartView::order_at(const QPoint& pt) const {
    // Nothing under the trade card, which is drawn over the tags.
    if (hover_ >= 0 && !card_rect_.isEmpty() && card_rect_.contains(pt)) return {};
    // The topmost first: lines drawn later are on top.
    for (auto it = order_geo_.crbegin(); it != order_geo_.crend(); ++it) {
        if (!it->close.isEmpty() && it->close.contains(pt)) return {it->line, it->order_ref, OrderPart::Close};
        if (!it->grip.isEmpty() && it->grip.contains(pt)) return {it->line, it->order_ref, OrderPart::Grip};
        if (it->tag.contains(pt)) return {it->line, it->order_ref, OrderPart::Tag};
    }
    for (auto it = order_geo_.crbegin(); it != order_geo_.crend(); ++it)
        if (std::abs(pt.y() - it->y) <= 4 && pt.x() >= it->seg.x1() && pt.x() <= it->seg.x2())
            return {it->line, it->order_ref, OrderPart::Line};
    return {};
}

void ChartView::render_order_lines(QPainter& p, const Pane& pane) {
    // Each line across the plot to its tag at the right: [grip] text  P&L  state [×], and its flag under it. An outside
    // order's is dimmed, with no grip and no ×. A draft line (B6) is a dashed line alone, across the whole plot, with its
    // price on the axis: the ticket beside it shows its order, P&L and estimates, and a tag hid the bars under it. A line
    // off the visible range isn't drawn.
    const QRect plot = pane.plot;
    const QFontMetricsF fm(font());
    QFont small = font();
    small.setPointSizeF(small.pointSizeF() * 0.85);
    const QFontMetricsF sfm(small);
    const double h = line_h_ + 4;
    const Millis at = bars_.isEmpty() ? 0 : bars_.back().t;
    for (int i = 0; i < orders_.lines.size(); ++i) {
        const OrderLine& l = orders_.lines[i];
        double v = l.price;
        if (convert_ && std::isfinite(v)) v = convert_(at, v);
        if (!std::isfinite(v)) continue;
        const double y = y_of(pane, v);
        if (y < plot.top() || y > plot.bottom()) {
            push_log(QString("order line %1 off").arg(l.order_ref.left(8)));
            continue;
        }
        QColor c = trade_colour(l.colour);
        if (l.outside) c.setAlpha(110);
        // The tag's parts, right to left.
        QStringList parts;
        for (const QString& t : {l.text, l.pnl, l.state})
            if (!t.isEmpty()) parts << t;
        const QString body = parts.join("  ");
        const double gw = l.grip ? 12 : 0, cw = l.cancellable ? 16 : 0;
        const double w = gw + fm.horizontalAdvance(body) + cw + 12;
        const bool tagged = !l.draft;
        OrderGeo g;
        g.line = i;
        g.order_ref = l.order_ref;
        g.y = y;
        if (tagged) {
            g.tag = QRectF(plot.right() - 6 - w, y - h / 2, w, h);
            if (l.grip) g.grip = QRectF(g.tag.left(), g.tag.top(), gw + 4, h);
            if (l.cancellable) g.close = QRectF(g.tag.right() - cw - 2, g.tag.top(), cw + 2, h);
            // What is hit is what shows: a tag near the plot's edge is clipped there.
            g.tag &= QRectF(plot);
            g.grip &= QRectF(plot);
            g.close &= QRectF(plot);
        }
        g.seg = QLineF(QPointF(plot.left(), y), QPointF(tagged ? g.tag.left() : double(plot.right()), y));
        QPen pen(c, 1.5, l.draft || l.role == OrderLineRole::Position ? Qt::DashLine : Qt::SolidLine);
        p.setPen(pen);
        p.drawLine(g.seg);
        // Where a moved line was (B7): a faint dotted line and its text ("old stop 582.50"), until the broker confirms.
        if (std::isfinite(l.was)) {
            double wv = l.was;
            if (convert_) wv = convert_(at, wv);
            const double wy = std::isfinite(wv) ? y_of(pane, wv) : NAN;
            if (std::isfinite(wy) && wy >= plot.top() && wy <= plot.bottom()) {
                QColor faint = c;
                faint.setAlpha(120);
                p.setPen(QPen(faint, 1, Qt::DotLine));
                p.drawLine(QPointF(plot.left(), wy), QPointF(plot.right() - 6, wy));
                if (!l.was_text.isEmpty()) {
                    p.setFont(small);
                    const double tw = sfm.horizontalAdvance(l.was_text) + 8;
                    const QRectF tr(plot.left() + plot.width() * 0.3, wy - sfm.height() / 2, tw, sfm.height());
                    p.fillRect(tr, theme_.bg);
                    p.setPen(faint);
                    p.drawText(tr, Qt::AlignCenter, l.was_text);
                    p.setFont(font());
                }
                push_log(QString("order ghost %1 %2").arg(l.order_ref.left(8), fmt::plain(l.was, decimals_)));
            }
        }
        order_axis_tags_.push_back({y, i});
        order_axis_prices_.push_back(v);
        push_log(QString("order line %1 role %2 %3 %4%5%6%7")
                     .arg(l.order_ref.left(8))
                     .arg(int(l.role))
                     .arg(fmt::plain(l.price, decimals_))
                     .arg(l.outside ? "outside" : "app")
                     .arg(l.draft ? " draft" : "")
                     .arg(l.grip ? " grip" : "")
                     .arg(l.cancellable ? " close" : ""));
        order_geo_.push_back(g);
        if (!tagged) continue;
        // The tag: filled in the line's colour (an outside order's outlined), text in the theme's background.
        QPainterPath path;
        path.addRoundedRect(g.tag, 3, 3);
        if (l.outside) {
            p.fillPath(path, theme_.bg);
            p.setPen(QPen(c, 1));
            p.setBrush(Qt::NoBrush);  // the outline only: the brush is whatever the layers left
            p.drawPath(path);
        } else {
            p.fillPath(path, c);
        }
        const QColor ink = l.outside ? c : (theme_.dark ? QColor(16, 18, 22) : QColor(Qt::white));
        p.setPen(ink);
        if (l.grip) {
            // Two columns of dots: the grip (dragging comes in B7).
            for (int r = -1; r <= 1; ++r)
                for (int k = 0; k < 2; ++k) p.drawPoint(QPointF(g.tag.left() + 5 + k * 3, y + r * 3));
        }
        p.drawText(QRectF(g.tag.left() + gw + 6, g.tag.top(), fm.horizontalAdvance(body) + 2, h), Qt::AlignLeft | Qt::AlignVCenter, body);
        if (l.cancellable) {
            const QPointF m = g.close.center();
            p.setPen(QPen(ink, 1.5));
            p.drawLine(m + QPointF(-3.5, -3.5), m + QPointF(3.5, 3.5));
            p.drawLine(m + QPointF(-3.5, 3.5), m + QPointF(3.5, -3.5));
        }
        if (!l.flag.isEmpty()) {
            // The flag under the tag (the exits are more than the position; they expire at the close), on a plate in the
            // open-position amber with the tags' ink: bare amber text was hard to read over the bars, above all in the
            // light theme (B8).
            p.setFont(small);
            const double fw = sfm.horizontalAdvance(l.flag) + 10;
            const QRectF fr(g.tag.right() - fw, g.tag.bottom() + 2, fw, sfm.height() + 2);
            QPainterPath plate;
            plate.addRoundedRect(fr, 2, 2);
            p.fillPath(plate, trade_colour(TradeColourRole::Open));
            p.setPen(theme_.dark ? QColor(16, 18, 22) : QColor(Qt::white));
            p.drawText(fr, Qt::AlignCenter, l.flag);
            p.setFont(font());
        }
    }
}

void ChartView::set_trade_overlay(TradeOverlay o) {
    const QString hovered = hover_ >= 0 && hover_ < trades_.trades.size() ? trades_.trades[hover_].id : QString();
    const bool same = same_drawing(trades_, o);
    trades_ = std::move(o);
    hover_ = -1;
    if (!hovered.isEmpty())
        for (int i = 0; i < trades_.trades.size(); ++i)
            if (trades_.trades[i].id == hovered) hover_ = i;
    if (same) {
        update();  // only a card changed: the cached chart and its geometry stay
        return;
    }
    // The last paint's geometry names the old overlay's marks and trades: nothing is found until the next paint.
    trade_geo_ = TradesGeo{};
    invalidate();
}

QRectF ChartView::trade_label_rect(int gi, bool left) const {
    const MarkGeo& mg = trade_geo_.marks[gi];
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 0.85);
    const QFontMetricsF fm(f);
    const QString& text = trades_.marks[mg.mark].label;
    const double w = fm.horizontalAdvance(text) + 2, h = fm.height();
    return QRectF(left ? mg.c.x() - mg.s - 3 - w : mg.c.x() + mg.s + 3, mg.c.y() - h / 2, w, h);
}

void ChartView::draw_trade_mark(QPainter& p, int gi) {
    const MarkGeo& mg = trade_geo_.marks[gi];
    const TradeMark& m = trades_.marks[mg.mark];
    const QColor c = trade_colour(m.buy ? TradeColourRole::Buy : TradeColourRole::Sell);
    const double s = mg.s, x = mg.c.x(), y = mg.c.y();
    QPolygonF poly;
    if (m.option) poly << QPointF(x, y - s) << QPointF(x + s, y) << QPointF(x, y + s) << QPointF(x - s, y);
    else if (mg.above) poly << QPointF(x, y + s) << QPointF(x - s, y - s * 0.8) << QPointF(x + s, y - s * 0.8);  // points down
    else poly << QPointF(x, y - s) << QPointF(x - s, y + s * 0.8) << QPointF(x + s, y + s * 0.8);                // points up
    if (m.opening && !m.expiry) {
        p.setPen(QPen(c, 1.2));
        p.setBrush(c);
    } else {
        // Closing: hollow. The estimated close at expiry (D3, D17): hollow and dashed.
        p.setPen(QPen(c, 1.6, m.expiry ? Qt::DashLine : Qt::SolidLine));
        p.setBrush(Qt::NoBrush);
    }
    p.drawPolygon(poly);
    if (m.ring) {  // an open option trade's opening fill (O8)
        p.setPen(QPen(trade_colour(TradeColourRole::Open), 1.6));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(mg.c, s + 3, s + 3);
    }
}

void ChartView::render_trades_layer(QPainter& p, const Pane& pane, const LayerState& l) {
    if (pane.id != 0) return;
    TradesGeo& g = trade_geo_;
    g = TradesGeo{};
    g.cfg = TradesConfig::from_json(l.config);
    g.opacity = std::clamp(l.opacity, 0.0, 1.0);
    push_log(QString("trades layer z %1 opacity %2").arg(l.z).arg(g.opacity));
    if (!time_axis_) {  // Renko and Kagi: no time axis to place a fill on
        push_log("trades off: not time-based");
        return;
    }
    g.shown = true;
    const auto& marks = trades_.marks;
    const int n = bars_.size();
    const double s = std::clamp(spacing_ * 0.5, 4.0, 8.0);
    const double step = 2 * s + 4;  // one stack slot: a marker's height and 4 px (CV2)
    const qint64 nominal = std::max<qint64>(60000, interval_nominal_ms(interval_));
    const QRectF plot(pane.plot);
    // A placeholder bar (a slot without data) takes the nearest real bar's high and low.
    auto real_bar = [&](int i) -> const BarRec* {
        for (int d = 0; d < n; ++d) {
            if (i - d >= 0 && i - d < n && !is_placeholder(bars_[i - d])) return &bars_[i - d];
            if (i + d >= 0 && i + d < n && !is_placeholder(bars_[i + d])) return &bars_[i + d];
        }
        return nullptr;
    };
    auto end_of = [&](int i) { return bars_[i].t_end > bars_[i].t ? bars_[i].t_end : bars_[i].t + nominal; };
    // The bar whose span holds a time (CV1), else the nearer of the bars around it, measured to each one's span (O9). A time
    // less than 12 hours before the first bar goes on it (CV1: a pre-market fill on the first loaded day of an RTH chart,
    // at most 5.5 hours before; the evening before ends 13.5 hours before). An earlier time has no bar: it is placed by
    // extrapolation, so its lines come in from the left edge and older trades don't pile up on the first bar.
    struct Place {
        int bar{-1};
        bool outside{false};
        double x{0};
    };
    auto place = [&](Millis t) {
        Place pl;
        if (t < times_.front()) {
            if (times_.front() - t < kTradeBeforeFirstBar) {
                pl.bar = 0;
                pl.outside = true;
                pl.x = x_of(0);
            } else {
                pl.x = x_of(index_of_time(t));
            }
            return pl;
        }
        int i = int(std::upper_bound(times_.begin(), times_.end(), t) - times_.begin()) - 1;
        if (t >= end_of(i)) {
            pl.outside = true;
            if (i + 1 < n && times_[i + 1] - t < t - end_of(i) + 1) ++i;
        }
        pl.bar = i;
        pl.x = x_of(i);
        return pl;
    };
    auto slot_key = [](int bar, bool above) { return (qint64(bar) << 1) | (above ? 1 : 0); };
    auto price_y = [&](Millis t, double price) {
        if (convert_) price = convert_(t, price);
        return std::isfinite(price) ? y_of(pane, price) : NAN;
    };

    // Place every mark, in time order: its bar, its slot in the bar's stack on its side, and where lines join it.
    QVector<int> order(marks.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return marks[a].time < marks[b].time; });
    g.by_mark = QVector<int>(marks.size(), -1);
    QHash<qint64, int> stack;  // (bar, side) -> marks placed there
    for (int mi : order) {
        const TradeMark& m = marks[mi];
        if (m.trade < 0 || m.trade >= trades_.trades.size()) continue;
        const Place pl = place(m.time);
        const BarRec* bar = real_bar(pl.bar >= 0 ? pl.bar : 0);
        if (!bar) continue;  // no real bar to stand on
        MarkGeo mg;
        mg.mark = mi;
        mg.bar = pl.bar;
        mg.above = m.above;
        mg.s = s;
        mg.outside = pl.outside;
        const int k = pl.bar >= 0 ? stack[slot_key(pl.bar, m.above)]++ : 0;
        mg.off = 8 + std::min(k, kTradeSlots) * step;
        const double y = m.above ? y_of(pane, bar->h) - mg.off - s : y_of(pane, bar->l) + mg.off + s;
        mg.c = QPointF(pl.x, y);
        const double ty = m.option ? NAN : price_y(m.time, m.price);
        mg.end = std::isfinite(ty) ? QPointF(pl.x, ty) : mg.c;  // a stock's tick, else the marker (or its "+N" chip)
        mg.shown = pl.bar >= 0 && k < kTradeSlots && pl.x >= plot.left() - s && pl.x <= plot.right() + s;
        g.by_mark[mi] = g.marks.size();
        g.marks.push_back(mg);
    }

    // 1. Open stock trades: an amber dashed line at the average open price to the right edge, and an axis tag (O8).
    const QColor amber = trade_colour(TradeColourRole::Open);
    int open_drawn = 0;
    for (const auto& ol : trades_.open_lines) {
        if (ol.trade < 0 || ol.trade >= trades_.trades.size()) continue;
        const double y = price_y(ol.from, ol.price);
        if (!std::isfinite(y)) continue;
        const QLineF line(QPointF(place(ol.from).x, y), QPointF(plot.right(), y));
        p.setPen(QPen(amber, 1.5, Qt::DashLine));
        p.drawLine(line);
        g.open_lines.push_back({ol.trade, line});
        if (y >= plot.top() && y <= plot.bottom()) {
            double price = ol.price;
            if (convert_) price = convert_(ol.from, price);
            g.axis_tags.push_back({y, price});
        }
        ++open_drawn;
    }
    // 2. Lines: each FIFO match, from the opening fill to the closing fill, in the trade's P&L colour.
    int links_drawn = 0;
    if (g.cfg.lines)
        for (const auto& lk : trades_.links) {
            const int a = g.by_mark.value(lk.from, -1), b = g.by_mark.value(lk.to, -1);
            if (a < 0 || b < 0 || lk.trade < 0 || lk.trade >= trades_.trades.size()) continue;
            QColor c = trade_colour(trades_.trades[lk.trade].result);
            c.setAlpha(140);
            p.setPen(QPen(c, 1.5, Qt::DashLine));
            p.drawLine(g.marks[a].end, g.marks[b].end);
            g.links.push_back({lk.trade, g.marks[a].end, g.marks[b].end});
            ++links_drawn;
        }
    // 3. A stock fill's tick across its bar at the fill price (every fill, stacked or not).
    const double tick = std::max(4.0, spacing_ * 0.5);
    for (const auto& mg : g.marks) {
        const TradeMark& m = marks[mg.mark];
        if (m.option || mg.bar < 0 || mg.end == mg.c) continue;
        p.setPen(QPen(trade_colour(m.buy ? TradeColourRole::Buy : TradeColourRole::Sell), 2));
        p.drawLine(QPointF(mg.end.x() - tick, mg.end.y()), QPointF(mg.end.x() + tick, mg.end.y()));
    }
    // 4. The marks.
    int drawn = 0;
    for (int gi = 0; gi < g.marks.size(); ++gi) {
        const MarkGeo& mg = g.marks[gi];
        if (!mg.shown) continue;
        draw_trade_mark(p, gi);
        ++drawn;
        const TradeMark& m = marks[mg.mark];
        if (m.ring) ++open_drawn;
        if (log_enabled_) {
            const QColor c = trade_colour(m.buy ? TradeColourRole::Buy : TradeColourRole::Sell);
            QString line = QString("trade mark %1 leg %2 bar %3 %4 %5 %6 %7 off %8 colour %9")
                               .arg(m.trade)
                               .arg(m.leg)
                               .arg(mg.bar)
                               .arg(m.option ? "diamond" : "triangle")
                               .arg(m.expiry ? "expiry" : m.opening ? "filled" : "hollow")
                               .arg(m.buy ? "buy" : "sell")
                               .arg(mg.above ? "above" : "below")
                               .arg(mg.off)
                               .arg(c.name());
            if (!m.option && std::isfinite(m.price)) line += " tick " + fmt::plain(m.price, decimals_);
            if (m.ring) line += " ring";
            if (mg.outside) line += " outside";
            push_log(line);
        }
    }
    // 5. "+N" past three marks on one side of a bar (the card lists every fill).
    QVector<QRectF> chips;
    {
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 0.8);
        p.setFont(f);
        const QFontMetricsF fm(f);
        for (auto it = stack.cbegin(); it != stack.cend(); ++it) {
            if (it.value() <= kTradeSlots) continue;
            // (QHash order: the chips don't overlap one another, so the order they are drawn in doesn't matter.)
            const int bar = int(it.key() >> 1);
            const bool above = it.key() & 1;
            const BarRec* b = real_bar(bar);
            const double x = x_of(bar);
            if (!b || x < plot.left() - 20 || x > plot.right() + 20) continue;
            const QString text = QString("+%1").arg(it.value() - kTradeSlots);
            const double off = 8 + kTradeSlots * step;
            const double w = std::max(2 * s, fm.horizontalAdvance(text) + 6), h = std::max(2 * s, fm.height());
            const double cy = above ? y_of(pane, b->h) - off - s : y_of(pane, b->l) + off + s;
            const QRectF r(x - w / 2, cy - h / 2, w, h);
            chips << r;
            QColor bg = theme_.bg;
            bg.setAlpha(220);
            QColor border = theme_.text;
            border.setAlpha(140);
            p.setPen(QPen(border, 1));
            p.setBrush(bg);
            p.drawRoundedRect(r, 3, 3);
            p.setPen(theme_.text);
            p.drawText(r, Qt::AlignCenter, text);
            push_log(QString("trade more bar %1 %2 %3").arg(bar).arg(above ? "above" : "below", text));
        }
        p.setFont(font());
    }
    // 6. Labels, with Text "always" and room for them: right of the mark, else left of it, inside the plot and clear of the
    // other marks, the "+N" chips and the labels already drawn; else none (the card lists every fill).
    QVector<QRectF> mark_rects(g.marks.size());  // empty for a mark not drawn
    for (int gi = 0; gi < g.marks.size(); ++gi)
        if (g.marks[gi].shown) {
            const MarkGeo& mg = g.marks[gi];
            mark_rects[gi] = QRectF(mg.c.x() - mg.s, mg.c.y() - mg.s, 2 * mg.s, 2 * mg.s);
        }
    QVector<QRectF> taken = chips;  // the marks, the chips and the drawn labels: what a badge keeps clear of
    for (const auto& r : mark_rects)
        if (!r.isEmpty()) taken << r;
    int labels_drawn = 0;
    if (!g.cfg.text_hover && spacing_ >= 7) {
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 0.85);
        p.setFont(f);
        QVector<QRectF> labels;
        auto clear = [&](int gi, const QRectF& r) {
            if (r.left() < plot.left() || r.right() > plot.right()) return false;
            for (int j = 0; j < mark_rects.size(); ++j)
                if (j != gi && mark_rects[j].intersects(r)) return false;
            auto hits = [&](const QRectF& o) { return o.intersects(r); };
            return std::none_of(chips.cbegin(), chips.cend(), hits) && std::none_of(labels.cbegin(), labels.cend(), hits);
        };
        for (int gi = 0; gi < g.marks.size(); ++gi) {
            MarkGeo& mg = g.marks[gi];
            const TradeMark& m = marks[mg.mark];
            if (!mg.shown || m.label.isEmpty()) continue;
            bool left = false;
            QRectF r = trade_label_rect(gi);
            if (!clear(gi, r)) {
                left = true;
                r = trade_label_rect(gi, true);
                if (!clear(gi, r)) continue;
            }
            p.setPen(trade_colour(m.buy ? TradeColourRole::Buy : TradeColourRole::Sell));
            p.drawText(r, Qt::AlignLeft | Qt::AlignVCenter, m.label);
            mg.label = r;
            labels << r;
            taken << r;
            ++labels_drawn;
            if (log_enabled_) push_log(QString("trade label %1 leg %2 %3").arg(m.trade).arg(m.leg).arg(left ? "left" : "right"));
        }
        p.setFont(font());
    }
    push_log(QString("trades labels %1").arg(labels_drawn));
    // 7. Badges: the net and hold beside the last closing fill (O7). Their places are worked out whatever the Text setting
    // (the hover pass draws the hovered trade's), and drawn here with Text "always".
    {
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 0.85);
        const QFontMetricsF fm(f);
        p.setFont(f);
        for (const auto& b : trades_.badges) {
            const int gi = g.by_mark.value(b.mark, -1);
            if (gi < 0 || b.trade < 0 || b.trade >= trades_.trades.size()) continue;
            const MarkGeo& mg = g.marks[gi];
            if (mg.bar < 0) continue;  // before the loaded bars
            const BarRec* bar = real_bar(mg.bar);
            if (!bar) continue;
            const double w = fm.horizontalAdvance(b.text) + 10, h = fm.height() + 4;
            const double y_hi = y_of(pane, bar->h), y_lo = y_of(pane, bar->l);
            const int used = std::min(stack.value(slot_key(mg.bar, mg.above)), kTradeSlots + 1);
            const double out = 8 + used * step;  // past the bar's stack on that side
            QVector<QRectF> tries;
            for (int k = 0; k < 3; ++k) {
                const double d = out + k * (line_h_ + 2);
                tries << QRectF(mg.c.x() - w / 2, mg.above ? y_hi - d - h : y_lo + d, w, h);
            }
            tries << QRectF(mg.c.x() + mg.s + 4, mg.c.y() - h / 2, w, h) << QRectF(mg.c.x() - mg.s - 4 - w, mg.c.y() - h / 2, w, h);
            tries << QRectF(mg.c.x() - w / 2, mg.above ? y_lo + 8 : y_hi - 8 - h, w, h);  // the bar's other side
            QRectF r = tries.front();
            for (const auto& t : tries)
                if (std::none_of(taken.cbegin(), taken.cend(), [&](const QRectF& o) { return o.intersects(t); })) {
                    r = t;
                    break;
                }
            taken << r;
            g.badges.push_back({b.trade, r, b.text, b.role});
            if (g.cfg.text_hover) continue;
            const QColor c = trade_colour(b.role);
            QColor bg = theme_.bg;
            bg.setAlpha(220);
            p.setPen(QPen(c, 1));
            p.setBrush(bg);
            p.drawRoundedRect(r, 3, 3);
            p.setPen(c);
            p.drawText(r, Qt::AlignCenter, b.text);
        }
        p.setFont(font());
    }
    const int badges_drawn = g.cfg.text_hover ? 0 : g.badges.size();
    push_log(QString("trades marks %1 links %2 badges %3 open %4").arg(drawn).arg(links_drawn).arg(badges_drawn).arg(open_drawn));
}

QStringList ChartView::trade_outside_notes(int trade) const {
    QStringList out;
    for (const auto& mg : trade_geo_.marks) {
        if (mg.mark < 0 || mg.mark >= trades_.marks.size()) continue;
        const TradeMark& m = trades_.marks[mg.mark];
        if (m.trade != trade || !mg.outside || m.filled_et.isEmpty()) continue;
        const QString note = QString("Filled %1 ET, outside this chart's session").arg(m.filled_et);
        if (!out.contains(note)) out << note;
    }
    return out;
}

QStringList ChartView::trade_card_text(int trade) const {
    if (trade < 0 || trade >= trades_.trades.size()) return {};
    const TradeCard& c = trades_.trades[trade].card;
    auto plain = [](QString s) { return s.replace('\t', "  ").trimmed(); };
    QStringList out{c.title, c.account};
    if (!c.fill_header.isEmpty()) out << plain(c.fill_header);
    for (const auto& f : c.fills) out << plain(f);
    out += c.figures;
    out += c.notes;
    out += trade_outside_notes(trade);
    return out;
}

int ChartView::trade_at(const QPoint& pos) const {
    const TradesGeo& g = trade_geo_;
    const Pane* main = pane(0);
    if (!g.shown || !main || !main->plot.contains(pos)) return -1;
    const QPointF pt(pos);
    int best = -1;
    double bd = kTradeMarkHit;
    for (const auto& mg : g.marks) {
        if (!mg.shown || mg.mark < 0 || mg.mark >= trades_.marks.size()) continue;
        const double d = std::hypot(pt.x() - mg.c.x(), pt.y() - mg.c.y()) - mg.s;
        if (d <= bd) {
            bd = d;
            best = trades_.marks[mg.mark].trade;
        }
    }
    if (best >= 0) return best;
    bd = kTradeLineHit;
    auto near = [&](QPointF a, QPointF b, int trade) {
        const double d = seg_distance(pt, a, b);
        if (d <= bd) {
            bd = d;
            best = trade;
        }
    };
    for (const auto& l : g.links) near(l.a, l.b, l.trade);
    for (const auto& ol : g.open_lines) near(ol.second.p1(), ol.second.p2(), ol.first);
    const double tick = std::max(4.0, spacing_ * 0.5);
    for (const auto& mg : g.marks)
        if (mg.bar >= 0 && mg.end != mg.c && mg.mark >= 0 && mg.mark < trades_.marks.size())
            near(mg.end - QPointF(tick, 0), mg.end + QPointF(tick, 0), trades_.marks[mg.mark].trade);
    if (best >= 0) return best;
    if (!g.cfg.text_hover)  // a badge is found only where it is drawn
        for (const auto& b : g.badges)
            if (b.r.contains(pt)) return b.trade;
    return -1;
}

void ChartView::render_trade_hover(QPainter& p) {
    overlay_log_.clear();
    card_rect_ = QRect();
    const TradesGeo& g = trade_geo_;
    const Pane* main = pane(0);
    const int t = hover_;
    if (t < 0 || t >= trades_.trades.size() || !g.shown || !main) return;
    // The hovered trade on top: halos, solid lines, its labels at any spacing and its badge (O10). Nothing else changes.
    p.save();
    p.setClipRect(main->plot);
    p.setOpacity(g.opacity);
    QColor halo = theme_.bg;
    halo.setAlpha(150);
    auto line = [&](QLineF l, const QColor& c) {
        p.setPen(QPen(halo, 5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(l);
        p.setPen(QPen(c, 2.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(l);
    };
    const QColor result = trade_colour(trades_.trades[t].result);
    for (const auto& l : g.links)
        if (l.trade == t) line(QLineF(l.a, l.b), result);
    for (const auto& ol : g.open_lines)
        if (ol.first == t) line(ol.second, trade_colour(TradeColourRole::Open));
    const double tick = std::max(4.0, spacing_ * 0.5);
    QFont lf = font();
    lf.setPointSizeF(lf.pointSizeF() * 0.85);
    int labels = 0;
    for (int gi = 0; gi < g.marks.size(); ++gi) {
        const MarkGeo& mg = g.marks[gi];
        if (mg.mark < 0 || mg.mark >= trades_.marks.size()) continue;
        const TradeMark& m = trades_.marks[mg.mark];
        if (m.trade != t || mg.bar < 0) continue;
        const QColor c = trade_colour(m.buy ? TradeColourRole::Buy : TradeColourRole::Sell);
        if (mg.end != mg.c) line(QLineF(mg.end - QPointF(tick, 0), mg.end + QPointF(tick, 0)), c);
        if (!mg.shown) continue;
        QColor glow = c;
        glow.setAlpha(70);
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawEllipse(mg.c, mg.s + 4, mg.s + 4);
        draw_trade_mark(p, gi);
        if (m.label.isEmpty()) continue;
        // Where the chart drew it, else right of the mark, or left of it at the plot's right edge.
        QRectF r = mg.label;
        if (r.isEmpty()) {
            r = trade_label_rect(gi);
            if (r.right() > main->plot.right()) r = trade_label_rect(gi, true);
        }
        QColor bg = theme_.bg;
        bg.setAlpha(200);
        p.fillRect(r, bg);
        p.setFont(lf);
        p.setPen(c);
        p.drawText(r, Qt::AlignLeft | Qt::AlignVCenter, m.label);
        p.setFont(font());
        ++labels;
    }
    int badge = 0;
    for (const auto& b : g.badges) {
        if (b.trade != t) continue;
        const QColor c = trade_colour(b.role);
        QColor bg = theme_.bg;
        bg.setAlpha(235);
        p.setFont(lf);
        p.setPen(QPen(c, 1.5));
        p.setBrush(bg);
        p.drawRoundedRect(b.r, 3, 3);
        p.setPen(c);
        p.drawText(b.r, Qt::AlignCenter, b.text);
        p.setFont(font());
        badge = 1;
    }
    p.restore();
    overlay_log_ << QString("hover trade %1 labels %2 badge %3").arg(t).arg(labels).arg(badge);
    render_trade_card(p, t, main->plot);
}

void ChartView::render_trade_card(QPainter& p, int t, const QRect& plot) {
    // The card: the trade's contract, account, fills, figures and notes, beside the pointer and inside the chart. The
    // label colours of the theme (dark in both themes), white text, amber notes.
    const TradeCard& c = trades_.trades[t].card;
    QFont bold = font();
    bold.setBold(true);
    const QFontMetricsF fm(font()), bm(bold);
    const double pad = 8, gap = 10, lh = fm.lineSpacing() + 1;
    const QStringList notes = c.notes + trade_outside_notes(t);
    // A card taller than the plot shows the first fills and says how many more there are (a scaled trade can have dozens).
    const int fixed = 2 + (c.fill_header.isEmpty() ? 0 : 1) + c.figures.size() + notes.size();
    const double extra = 2 * pad + (c.figures.isEmpty() ? 0 : 6) + (c.fills.isEmpty() ? 0 : 4);
    const int fit = int((plot.height() - 8 - extra) / lh);
    int fills = c.fills.size();
    if (fixed + fills > fit) fills = std::clamp(fit - fixed - 1, 1, int(c.fills.size()));
    const QString more = fills < c.fills.size() ? QString::fromUtf8("… %1 more fills").arg(c.fills.size() - fills) : QString();
    QVector<QStringList> table;
    if (!c.fill_header.isEmpty()) table << c.fill_header.split('\t');
    for (int i = 0; i < fills; ++i) table << c.fills[i].split('\t');
    QVector<double> col;
    for (const auto& row : table)
        for (int i = 0; i < row.size(); ++i) {
            if (col.size() <= i) col << 0;
            col[i] = std::max(col[i], fm.horizontalAdvance(row[i]));
        }
    double table_w = 0;
    for (double w : col) table_w += w + (w > 0 ? gap : 0);
    double w = std::max({bm.horizontalAdvance(c.title), fm.horizontalAdvance(c.account), table_w, fm.horizontalAdvance(more)});
    for (const auto& s : c.figures) w = std::max(w, fm.horizontalAdvance(s));
    for (const auto& s : notes) w = std::max(w, fm.horizontalAdvance(s));
    const int lines = 2 + table.size() + (more.isEmpty() ? 0 : 1) + c.figures.size() + notes.size();
    const double h = lines * lh + 2 * pad + (c.figures.isEmpty() ? 0 : 6) + (table.isEmpty() ? 0 : 4);
    w += 2 * pad;
    double x = mouse_.x() + 16, y = mouse_.y() + 16;
    if (x + w > plot.right() - 4) x = mouse_.x() - 16 - w;
    if (y + h > plot.bottom() - 4) y = mouse_.y() - 16 - h;
    x = std::max(double(plot.left()) + 4, std::min(x, plot.right() - 4 - w));
    y = std::max(double(plot.top()) + 4, std::min(y, plot.bottom() - 4 - h));
    const QRectF r(x, y, w, h);
    card_rect_ = r.toAlignedRect();
    p.save();
    p.setClipRect(plot);
    QColor bg = theme_.label_bg;
    bg.setAlpha(240);
    p.setPen(QPen(QColor(255, 255, 255, 40), 1));
    p.setBrush(bg);
    p.drawRoundedRect(r, 5, 5);
    const QColor text(255, 255, 255), dim(255, 255, 255, 165), amber(255, 179, 0);
    double ty = y + pad + fm.ascent();
    p.setFont(bold);
    p.setPen(text);
    p.drawText(QPointF(x + pad, ty), c.title);
    p.setFont(font());
    ty += lh;
    p.setPen(dim);
    p.drawText(QPointF(x + pad, ty), c.account);
    ty += lh + (table.isEmpty() ? 0 : 4);
    for (int row = 0; row < table.size(); ++row) {
        double cx = x + pad;
        const bool header = row == 0 && !c.fill_header.isEmpty();
        for (int i = 0; i < table[row].size(); ++i) {
            const QString& cell = table[row][i];
            // Quantity and price right-aligned; the role and the underlying's "—" dimmed; the side in its colour.
            const bool right = i == 3 || i == 4;
            const double cw = col.value(i);
            const double at = right ? cx + cw - fm.horizontalAdvance(cell) : cx;
            p.setPen(header || i == 0 || cell.startsWith(QStringLiteral("—")) ? dim
                     : cell == "BUY"                                           ? QColor(66, 133, 244)
                     : cell == "SELL"                                          ? QColor(224, 64, 251)
                                                                               : text);
            p.drawText(QPointF(at, ty), cell);
            cx += cw + (cw > 0 ? gap : 0);
        }
        ty += lh;
    }
    if (!more.isEmpty()) {
        p.setPen(dim);
        p.drawText(QPointF(x + pad, ty), more);
        ty += lh;
    }
    overlay_log_ << QString("card fills %1 of %2").arg(fills).arg(c.fills.size());
    if (!c.figures.isEmpty()) {
        p.setPen(QPen(QColor(255, 255, 255, 50), 1));
        p.drawLine(QPointF(x + pad, ty - fm.ascent() + 1), QPointF(x + w - pad, ty - fm.ascent() + 1));
        ty += 6;
        p.setPen(text);
        for (const auto& s : c.figures) {
            p.drawText(QPointF(x + pad, ty), s);
            ty += lh;
        }
    }
    p.setPen(amber);
    for (const auto& s : notes) {
        p.drawText(QPointF(x + pad, ty), s);
        ty += lh;
    }
    p.restore();
}

void ChartView::render_y_axis(QPainter& p, const Pane& pane) {
    p.fillRect(pane.axis, theme_.axis_bg);
    p.setPen(theme_.border);
    p.drawLine(pane.axis.topLeft(), pane.axis.bottomLeft());
    p.setPen(theme_.text);
    const double step = nice_step(pane.vmax - pane.vmin, std::max(2, pane.plot.height() / 60));
    int dec = decimals_;
    if (pane.id != 0) dec = step >= 1 ? 0 : step >= 0.1 ? 1 : 2;
    if (step > 0) {
        for (double v = std::ceil(pane.vmin / step) * step; v <= pane.vmax; v += step) {
            const double y = y_of(pane, v);
            if (y < pane.plot.top() + 6 || y > pane.plot.bottom() - 6) continue;
            QString label = fmt::price(v, dec);
            if (pane.id != 0 && std::fabs(v) >= 1e6) label = fmt::number(v / 1e6, 1) + "M";
            p.drawText(QRectF(pane.axis.left() + 4, y - line_h_ / 2.0, axis_w_ - 6, line_h_), Qt::AlignLeft | Qt::AlignVCenter, label);
        }
    }
    // An open stock trade's average price (0016 O8): amber tags in the last-price tag's style, under it.
    if (pane.id == 0)
        for (const auto& [ty, price] : trade_geo_.axis_tags) {
            const QRectF r(pane.axis.left(), ty - line_h_ / 2.0 - 1, axis_w_, line_h_ + 2);
            p.fillRect(r, trade_colour(TradeColourRole::Open));
            p.setPen(Qt::black);
            p.drawText(r.adjusted(4, 0, -2, 0), Qt::AlignLeft | Qt::AlignVCenter, fmt::price(price, decimals_));
            push_log("trade axis tag " + fmt::plain(price, decimals_));
        }
    // Order lines' axis tags (B5), in each line's colour.
    if (pane.id == 0)
        for (int k = 0; k < order_axis_tags_.size(); ++k) {
            const auto [ty, li] = order_axis_tags_[k];
            const OrderLine& l = orders_.lines[li];
            const QRectF r(pane.axis.left(), ty - line_h_ / 2.0 - 1, axis_w_, line_h_ + 2);
            QColor c = trade_colour(l.colour);
            if (l.outside) c.setAlpha(110);
            p.fillRect(r, c);
            p.setPen(theme_.dark ? QColor(16, 18, 22) : QColor(Qt::white));
            p.drawText(r.adjusted(4, 0, -2, 0), Qt::AlignLeft | Qt::AlignVCenter, fmt::price(order_axis_prices_[k], decimals_));
            push_log("order axis tag " + fmt::plain(order_axis_prices_[k], decimals_));
        }
    const double ev = extended_value();
    const bool ext_tag = pane.id == 0 && last_real(bars_) && std::isfinite(ev) && chart_visible();
    // On an extended-hours chart the Pre/Post tag takes the last-price tag's place: both are at the newest price.
    if (pane.id == 0 && last_real(bars_) && cfg_.last_price_line && chart_visible() && !(ext_tag && ext_.on_chart)) {  // part of the chart layer
        const auto& last = *last_real(bars_);
        const double y = y_of(pane, last.c);
        const QColor c = last.c >= last.o ? cfg_.up : cfg_.down;
        p.fillRect(QRectF(pane.axis.left(), y - line_h_ / 2.0 - 1, axis_w_, line_h_ + 2), c);
        p.setPen(Qt::white);
        p.drawText(QRectF(pane.axis.left() + 4, y - line_h_ / 2.0 - 1, axis_w_ - 6, line_h_ + 2), Qt::AlignLeft | Qt::AlignVCenter, fmt::price(last.c, decimals_));
        push_log("last price tag " + fmt::plain(last.c, decimals_));
    }
    // The Pre/Post price: an orange tag with its Pre or Post tab just inside the plot, drawn last as the newest price.
    if (ext_tag) {
        const double y = y_of(pane, ev);
        if (y >= pane.plot.top() && y <= pane.plot.bottom()) {
            const QColor c = extended_colour();
            const QRectF r(pane.axis.left(), y - line_h_ / 2.0 - 1, axis_w_, line_h_ + 2);
            const QString word = ext_.phase == ExtendedPhase::Pre ? QStringLiteral("Pre") : QStringLiteral("Post");
            QFont f = font();
            f.setBold(true);
            f.setPointSizeF(f.pointSizeF() * 0.85);
            const double tw = QFontMetricsF(f).horizontalAdvance(word) + 10;
            QPainterPath tab;
            tab.addRoundedRect(QRectF(r.left() - tw, r.top(), tw + 4, r.height()), 3, 3);  // square right end: under the box
            p.fillPath(tab, c);
            p.fillRect(r, c);
            p.setPen(Qt::black);
            p.drawText(r.adjusted(4, 0, -2, 0), Qt::AlignLeft | Qt::AlignVCenter, fmt::price(ev, decimals_));
            p.setFont(f);
            p.drawText(QRectF(r.left() - tw, r.top(), tw, r.height()), Qt::AlignCenter, word);
            p.setFont(font());
            push_log(QString("extended tag %1 %2%3").arg(word, fmt::plain(ev, decimals_), ext_.on_chart ? " on chart" : ""));
        }
    }
    if (pane.id == 0 && !currency_label_.isEmpty()) {
        p.setPen(theme_.text);
        QFont f = font();
        f.setPointSizeF(f.pointSizeF() * 0.85);
        p.setFont(f);
        p.drawText(QRectF(pane.axis.left() + 2, pane.plot.bottom() - line_h_, axis_w_ - 4, line_h_ - 2), Qt::AlignCenter, currency_label_);
        p.setFont(font());
    }
    if (!pane.auto_scale) {
        p.setPen(theme_.accent);
        p.drawText(QRectF(pane.axis.left() + 2, pane.plot.top() + 2, axis_w_ - 4, line_h_), Qt::AlignRight, "M");
    }
}

void ChartView::render_x_axis(QPainter& p) {
    const QRect r(0, height() - xaxis_h_, width(), xaxis_h_);
    p.fillRect(r, theme_.axis_bg);
    p.setPen(theme_.border);
    p.drawLine(r.topLeft(), r.topRight());
    if (times_.isEmpty()) return;
    p.setPen(theme_.text);
    const auto [a, b] = visible_range();
    const int every = std::max(1, int(110 / spacing_));
    QDate prev_day;
    for (int i = a; i <= b; ++i) {
        if (i % every != 0) continue;
        const Millis t = times_[i];
        const QDateTime dt = QDateTime::fromMSecsSinceEpoch(t, QTimeZone::systemTimeZone());
        QString label;
        bool emphasise = false;
        if (!time_axis_) label = fmt_time(t, interval_, false);
        else if (interval_intraday(interval_)) {
            if (dt.date() != prev_day) {
                label = dt.toString("dd MMM");
                emphasise = true;
            } else {
                label = dt.toString("HH:mm");
            }
            prev_day = dt.date();
        } else if (interval_ == Interval::MN1) {
            label = dt.toString(dt.date().month() == 1 ? "yyyy" : "MMM");
            emphasise = dt.date().month() == 1;
        } else {
            label = dt.toString(dt.date().day() <= 7 && dt.date().month() == 1 ? "yyyy" : "dd MMM");
        }
        QFont f = font();
        f.setBold(emphasise);
        p.setFont(f);
        p.drawText(QRectF(x_of(i) - 40, r.top() + 4, 80, r.height() - 6), Qt::AlignHCenter | Qt::AlignTop, label);
    }
    p.setFont(font());
    if (series_ && series_->clock_aligned) {
        p.setPen(theme_.accent);
        p.drawText(QRectF(4, r.top() + 4, 4 + QFontMetrics(font()).horizontalAdvance("clock-aligned 1h source"), line_h_), Qt::AlignLeft, "clock-aligned 1h source");
    }
}

void ChartView::render_overlay(QPainter& p) {
    p.setRenderHint(QPainter::Antialiasing, true);
    // Legend: symbol line + per-layer values at the crosshair (or the last bar).
    int idx = bars_.size() - 1;
    if (mouse_in_ && !bars_.isEmpty()) idx = std::clamp(int(std::lround(index_at(mouse_.x()))), 0, int(bars_.size()) - 1);
    const Pane* main = pane(0);
    if (!main) return;
    int y = main->plot.top() + line_h_;
    p.setPen(theme_.text);
    QFont bold = font();
    bold.setBold(true);
    p.setFont(bold);
    // The badges sit at the right of the first line; the text before them is cut short with "…"
    // rather than run under them (large interface fonts, narrow charts).
    int badges_left = width() - axis_w_ - 8;
    for (const auto& badge : badges_) badges_left -= QFontMetrics(font()).horizontalAdvance(badge) + 12 + 6;
    const int text_limit = badges_left - 4;
    // No title (the watchlist's chart, whose own header names the symbol and interval): the values start the line.
    int hx = 8;
    if (!title_.isEmpty()) {
        QString head = title_ + "  ·  " + interval_name(interval_);
        head = QFontMetrics(bold).elidedText(head, Qt::ElideRight, std::max(0, text_limit - 8));
        p.drawText(QPointF(8, y), head);
        hx += QFontMetrics(bold).horizontalAdvance(head) + 10;
    }
    p.setFont(font());
    const auto fit = [&](const QString& t) { return QFontMetrics(font()).elidedText(t, Qt::ElideRight, std::max(0, text_limit - hx)); };
    if (idx >= 0 && idx < bars_.size() && is_placeholder(bars_[idx])) {
        const auto& b = bars_[idx];
        (void)b;
        p.setPen(QColor(150, 150, 160));
        p.drawText(QPointF(hx, y), fit("No data from the provider for this slot, though the market was open"));
    } else if (idx >= 0 && idx < bars_.size()) {
        const auto& b = bars_[idx];
        // The day's change (since the previous session's close) at this bar, ahead of the OHLC values.
        if (double pct = day_change(idx); std::isfinite(pct)) {
            pct = std::round(pct * 100.0) / 100.0;  // as shown, so -0.001 % reads +0.00 %, not -0.00 %
            const QString change = fmt::number_signed(pct, 2) + "%";
            p.setPen(pct >= 0 ? cfg_.up : cfg_.down);
            p.drawText(QPointF(hx, y), fit(change));
            hx += QFontMetrics(font()).horizontalAdvance(change) + 10;
        }
        const QColor c = b.c >= b.o ? cfg_.up : cfg_.down;
        p.setPen(c);
        QString ohlc = QString("O %1  H %2  L %3  C %4").arg(fmt::price(b.o, decimals_), fmt::price(b.h, decimals_),
                                                               fmt::price(b.l, decimals_), fmt::price(b.c, decimals_));
        if (std::isfinite(b.v)) ohlc += QString("  V %1").arg(fmt::number(b.v, 0));
        // Bars built from the live feed: the stream carries only part of the market's trades, so
        // their volume may differ from the provider's history bars.
        const bool live_bar = series_ && time_axis_ && !series_->tail.isEmpty() && idx >= series_->count() - series_->tail.size();
        if (live_bar) ohlc += "  (live: stream volume)";
        else if (is_provisional(b)) ohlc += "  (provisional)";
        if (b.status & kBarExtended) ohlc += "  (extended hours)";
        if (b.status & kBarIncomplete) ohlc += "  (incomplete: part of its data is missing)";
        p.drawText(QPointF(hx, y), fit(ohlc));
    }
    int bx = width() - axis_w_ - 8;
    for (const auto& badge : badges_) {
        const int w = QFontMetrics(font()).horizontalAdvance(badge) + 12;
        bx -= w;
        QRectF br(bx, main->plot.top() + 4, w, line_h_ + 2);
        p.setPen(Qt::NoPen);
        p.setBrush(badge.contains("synthetic", Qt::CaseInsensitive) || badge.contains("DEMO") ? QColor(156, 39, 176, 200)
                   : badge.contains("Live off") || badge.contains("Snapshots")              ? QColor(255, 152, 0, 200)
                                                                                             : QColor(41, 98, 255, 200));
        p.drawRoundedRect(br, 4, 4);
        p.setPen(Qt::white);
        p.drawText(br, Qt::AlignCenter, badge);
        bx -= 6;
    }
    // Indicator legends in each pane, like commercial apps': name and main input values, then each
    // visible plot's value in its colour. Hovering a row shows eye / settings / remove buttons;
    // double-clicking it opens the settings. Hidden indicators stay listed, dimmed.
    legend_rows_.clear();
    QHash<int, int> pane_y;
    const QFontMetrics fm(font());
    // Indicators computed with incomplete data say so (design §6.4): slots without data or bars built
    // from part of their data in view, or in the 200 bars before it that indicator windows reach into.
    int holes_in_reach = 0;
    {
        const auto [va, vb] = visible_range();
        for (int i = std::max(0, va - 200); i <= vb && i < bars_.size(); ++i)
            if (is_placeholder(bars_[i]) || (bars_[i].status & kBarIncomplete)) ++holes_in_reach;
    }
    for (const auto& l : layers_) {
        if (l.kind != LayerKind::Indicator || !lookup_ || is_fill(l)) continue;
        const Pane* pn = pane(l.pane);
        if (!pn) continue;
        int& ly = pane_y[pn->id];
        if (ly == 0) ly = pn->plot.top() + (pn->id == 0 ? 2 * line_h_ + 2 : line_h_);
        const StudyView sv = lookup_(l.id);
        QColor dim = theme_.text;
        dim.setAlpha(110);
        const QColor base = !sv.error.isEmpty() ? QColor(239, 83, 80) : l.visible ? theme_.text : dim;
        double x = 8;
        auto put = [&](const QString& s, const QColor& c) {
            p.setPen(c);
            p.drawText(QPointF(x, ly), s);
            x += fm.horizontalAdvance(s);
        };
        QString head = l.name;
        if (sv.desc) {
            const QString sum = input_summary(*sv.desc, l.inputs);
            if (!sum.isEmpty()) head += " " + sum;
        }
        put(head, base);
        const int text_right = int(x);
        if (sv.desc && sv.model && l.visible) {
            const QJsonObject so = l.style["plots"].toObject();
            for (const auto& pd : sv.desc->plots) {
                if (pd.is_level || pd.style == tc::PlotStyle::Shapes || pd.style == tc::PlotStyle::Characters) continue;
                const auto o = so[QString::number(pd.id.value())].toObject();
                if (!o["visible"].toBool(pd.visible)) continue;
                auto it = sv.model->plots.find(pd.id.value());
                const int vi = idx - pd.offset;  // the value drawn at the crosshair's bar
                if (it == sv.model->plots.end() || vi < 0 || vi >= int(it->second.values.size())) continue;
                const double v = it->second.values[vi];
                QColor c(o["color"].toString());
                if (!c.isValid()) c = qc(pd.color);
                c.setAlpha(255);
                put("  " + (std::isfinite(v) ? fmt::price(v, pn->id == 0 ? decimals_ : 2) : QStringLiteral("—")), c);
            }
        }
        QString tail;
        if (sv.suspended) tail = "  [suspended]";
        else if (!sv.error.isEmpty()) tail = "  [error]";
        else if (!sv.notices.isEmpty()) tail = "  ⚠ " + sv.notices.back();
        else if (sv.running && (!sv.model || sv.model->plots.empty()) && sv.desc && !sv.desc->plots.empty()) tail = "  …";
        if (!tail.isEmpty()) put(tail, base);
        if (holes_in_reach > 0 && l.visible && sv.error.isEmpty() && !sv.suspended) {
            put(QString("  ⚠ incomplete data (%1 bar%2 without full data)").arg(holes_in_reach).arg(holes_in_reach == 1 ? "" : "s"),
                QColor(255, 152, 0));
            push_log(QString("legend %1 incomplete %2").arg(l.id).arg(holes_in_reach));
        }
        LegendRow row;
        row.item = l.id;
        row.text = QRect(4, ly - fm.ascent() - 1, text_right - 4 + 4, fm.height() + 2);
        const int s = fm.height();
        const int bx = int(x) + 8, by = ly - fm.ascent();
        if (!legend_ro_) {  // a read-only legend has no buttons: their rectangles stay empty, so nothing hits them
            row.eye = QRect(bx, by, s, s);
            row.gear = QRect(bx + s + 4, by, s, s);
            row.close = QRect(bx + 2 * (s + 4), by, s, s);
        }
        const QRect whole = row.text.united(row.close).adjusted(0, -1, 4, 1);
        if (!legend_ro_ && mouse_in_ && whole.contains(mouse_)) {
            // Buttons on hover.
            p.setPen(Qt::NoPen);
            QColor bg = theme_.label_bg;
            bg.setAlpha(170);
            p.setBrush(bg);
            p.drawRoundedRect(QRectF(row.eye.left() - 3, by - 1, row.close.right() - row.eye.left() + 7, s + 2), 3, 3);
            QPen pen(theme_.text, 1.3);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            const QRectF e = QRectF(row.eye).adjusted(1, s * 0.25, -1, -s * 0.25);
            p.drawEllipse(e);  // eye
            p.setBrush(theme_.text);
            p.drawEllipse(e.center(), s * 0.13, s * 0.13);
            if (!l.visible) p.drawLine(QPointF(row.eye.left(), row.eye.bottom()), QPointF(row.eye.right(), row.eye.top()));
            p.setBrush(Qt::NoBrush);
            const QPointF gc = QRectF(row.gear).center();  // gear: a ring with eight teeth
            for (int t = 0; t < 8; ++t) {
                const double a = t * 0.78539816339744831;  // 45 degrees
                p.drawLine(gc + QPointF(std::cos(a), std::sin(a)) * (s * 0.28), gc + QPointF(std::cos(a), std::sin(a)) * (s * 0.45));
            }
            p.drawEllipse(gc, s * 0.26, s * 0.26);
            const QRectF c = QRectF(row.close).adjusted(s * 0.22, s * 0.22, -s * 0.22, -s * 0.22);  // remove: a cross
            p.drawLine(c.topLeft(), c.bottomRight());
            p.drawLine(c.topRight(), c.bottomLeft());
        }
        legend_rows_.push_back(row);
        ly += line_h_;
    }
    if (drawings_ro_) {
        p.setPen(QColor(255, 152, 0));
        p.drawText(QPointF(8, height() - xaxis_h_ - 8), "Drawings are read-only in base-currency mode");
    }
    if (const QString n = notice_text(); !n.isEmpty() && !bars_.isEmpty()) {
        p.setPen(QColor(255, 152, 0));
        p.drawText(QPointF(8, height() - xaxis_h_ - 8 - line_h_), n);
    }
    if (series_ && !series_->pending.isEmpty() && !bars_.isEmpty()) {
        p.setPen(theme_.accent);
        p.drawText(QPointF(8, height() - xaxis_h_ - 8 - 2 * line_h_), "Fetching history…");
    }
    if (!mouse_in_ || bars_.isEmpty()) {
        render_trade_hover(p);  // clears what the last hover drew (nothing is hovered without the pointer)
        return;
    }
    // Crosshair spans all panes.
    p.setPen(QPen(theme_.crosshair, 1, Qt::DashLine));
    const double cx = x_of(std::round(index_at(mouse_.x())));
    p.drawLine(QPointF(cx, 0), QPointF(cx, height() - xaxis_h_));
    if (const Pane* pn = pane_at(mouse_)) {
        p.drawLine(QPointF(0, mouse_.y()), QPointF(width() - axis_w_, mouse_.y()));
        const double v = value_at(*pn, mouse_.y());
        p.fillRect(QRectF(width() - axis_w_, mouse_.y() - line_h_ / 2.0 - 1, axis_w_, line_h_ + 2), theme_.label_bg);
        p.setPen(Qt::white);
        p.drawText(QRectF(width() - axis_w_ + 4, mouse_.y() - line_h_ / 2.0 - 1, axis_w_ - 6, line_h_ + 2), Qt::AlignLeft | Qt::AlignVCenter,
                   fmt::price(v, pn->id == 0 ? decimals_ : 2));
    }
    if (idx >= 0 && idx < times_.size()) {
        const QString tl = fmt_time(times_[idx], interval_, true);
        const int w = QFontMetrics(font()).horizontalAdvance(tl) + 12;
        const QRectF tr(cx - w / 2.0, height() - xaxis_h_, w, xaxis_h_);
        p.fillRect(tr, theme_.label_bg);
        p.setPen(Qt::white);
        p.drawText(tr, Qt::AlignCenter, tl);
    }
    render_trade_hover(p);  // the hovered trade and its card, above the crosshair (0016 O10)
    render_bracket_ghost(p);  // after the hover, which starts the overlay pass's log
}

void ChartView::render_bracket_ghost(QPainter& p) {
    // The Bracket tool's ghost entry (B6): a dashed line in the buy colour at the pointer, with its price.
    if (!bracket_tool_) return;
    const auto v = price_at(mouse_);
    const Pane* main = pane(0);
    if (!v || !main) return;
    const QColor c = trade_colour(TradeColourRole::Buy);
    p.setPen(QPen(c, 1.5, Qt::DashLine));
    p.drawLine(QPointF(main->plot.left(), mouse_.y()), QPointF(main->plot.right(), mouse_.y()));
    const QString text = "Bracket " + fmt::price(*v, decimals_);
    const double w = QFontMetricsF(font()).horizontalAdvance(text) + 12;
    const QRectF r(main->plot.right() - w - 4, mouse_.y() - line_h_ - 4, w, line_h_ + 2);
    p.fillRect(r, c);
    p.setPen(Qt::white);
    p.drawText(r, Qt::AlignCenter, text);
    overlay_log_ << "bracket ghost " + fmt::plain(*v, decimals_);
}

QString ChartView::input_summary(const tc::StudyDescriptor& desc, const QJsonObject& inputs) {
    QStringList parts;
    QString off_group;  // a group whose switch-like option is "None"/"Off": the rest of it says nothing
    for (const auto& in : desc.inputs) {
        const QString type = QString::fromStdString(in.type);
        const QString group = QString::fromStdString(in.group);
        if (type != "int" && type != "float" && type != "source" && type != "enum") continue;
        if (group == "Style" || group == "Appearance" || group == "Lines" || group == "Labels" || group == "Fixed range" ||
            group == "Levels" || group == "Bands Settings")
            continue;
        if (!group.isEmpty() && group == off_group) continue;
        const QJsonValue v = inputs.value(QString::fromStdString(in.key));
        QString text;
        if (type == "int") {
            const int n = v.isDouble() ? v.toInt() : int(in.default_value.get<std::int64_t>());
            if (in.key == "offset" && n == 0) continue;  // a zero offset says nothing
            text = QString::number(n);
        } else if (type == "float") {
            text = fmt::decimal(v.isDouble() ? v.toDouble() : in.default_value.get<double>(), 0, 6);
        } else {
            const QString k = v.isString() ? v.toString() : QString::fromStdString(in.default_value.get<std::string>());
            if (type == "enum" && (k == "none" || k == "off")) {  // switched off: nothing to show
                off_group = group;
                continue;
            }
            text = k;
            if (type == "enum")
                for (const auto& [key, label] : in.options)
                    if (QString::fromStdString(key) == k) {
                        text = QString::fromStdString(label);
                        const int paren = text.indexOf(" (");  // "Session (regular, ...)" -> "Session"
                        if (paren > 0) text = text.left(paren);
                    }
        }
        parts << text;
        if (parts.size() >= 5) break;
    }
    return parts.join(' ');
}

QPair<QString, ChartView::LegendPart> ChartView::legend_at(const QPoint& pt) const {
    // A button's rectangle is empty on a read-only legend: never padded into a hit at the corner.
    const auto hit = [&](const QRect& b) { return !b.isEmpty() && b.adjusted(-2, -2, 2, 2).contains(pt); };
    for (const auto& r : legend_rows_) {
        if (hit(r.eye)) return {r.item, LegendPart::Eye};
        if (hit(r.gear)) return {r.item, LegendPart::Settings};
        if (hit(r.close)) return {r.item, LegendPart::Remove};
        if (r.text.contains(pt)) return {r.item, LegendPart::Text};
    }
    return {QString(), LegendPart::None};
}

QString ChartView::hit_indicator_plot(const QPoint& pt) const {
    if (!lookup_ || bars_.isEmpty()) return {};
    const Pane* pn = nullptr;
    for (const auto& p : panes_)
        if (pt.y() >= p.plot.top() && pt.y() <= p.plot.bottom()) pn = &p;
    if (!pn) return {};
    const int idx = int(std::lround(index_at(pt.x())));
    for (int k = layers_.size() - 1; k >= 0; --k) {
        const auto& l = layers_[k];
        if (l.kind != LayerKind::Indicator || !l.visible || l.pane != pn->id) continue;
        const StudyView sv = lookup_(l.id);
        if (!sv.desc || !sv.model) continue;
        const QJsonObject so = l.style["plots"].toObject();
        for (const auto& pd : sv.desc->plots) {
            if (pd.is_level || pd.style == tc::PlotStyle::Shapes || pd.style == tc::PlotStyle::Characters) continue;
            if (!so[QString::number(pd.id.value())].toObject()["visible"].toBool(pd.visible)) continue;
            auto it = sv.model->plots.find(pd.id.value());
            if (it == sv.model->plots.end()) continue;
            const int vi = idx - pd.offset;
            if (vi < 0 || vi >= int(it->second.values.size()) || !std::isfinite(it->second.values[vi])) continue;
            if (std::fabs(y_of(*pn, it->second.values[vi]) - pt.y()) <= 5) return l.id;
        }
    }
    return {};
}

// ================================================================ interaction
Anchor ChartView::anchor_at(const QPoint& pt, bool snap) const {
    Anchor a;
    const Pane* main = pane(0);
    if (!main) return a;
    double idx = index_at(pt.x());
    a.t = time_at(pt.x());
    a.price = value_at(*main, pt.y());
    const int i = int(std::lround(idx));
    if (snap && i >= 0 && i < bars_.size()) {
        // The magnet snaps to what is visible in the main pane: the bar's open, high, low and
        // close while the chart layer is shown, and the values of visible indicator lines and
        // levels at that bar. Hidden layers and hidden plots are never snapped to.
        QVector<double> targets;
        if (chart_visible() && !is_placeholder(bars_[i])) {
            const auto& b = bars_[i];
            targets << b.o << b.h << b.l << b.c;
        }
        if (lookup_) {
            for (const auto& l : layers_) {
                if (l.kind != LayerKind::Indicator || !l.visible || l.pane != 0 || is_fill(l)) continue;
                const StudyView sv = lookup_(l.id);
                if (!sv.desc || !sv.model) continue;
                const QJsonObject so = l.style["plots"].toObject();
                for (const auto& pd : sv.desc->plots) {
                    if (!so[QString::number(pd.id.value())].toObject()["visible"].toBool(pd.visible)) continue;
                    if (pd.is_level) {
                        targets << pd.level;
                        continue;
                    }
                    if (pd.style == tc::PlotStyle::Shapes || pd.style == tc::PlotStyle::Characters) continue;
                    auto it = sv.model->plots.find(pd.id.value());
                    const int vi = i - pd.offset;
                    if (it != sv.model->plots.end() && vi >= 0 && vi < int(it->second.values.size()))
                        targets << it->second.values[vi];
                }
            }
        }
        double best = a.price, dist = INFINITY;
        for (double v : targets) {
            if (!std::isfinite(v)) continue;
            const double d = std::fabs(y_of(*main, v) - pt.y());
            if (d < dist && d < 14) {
                dist = d;
                best = v;
            }
        }
        a.price = best;
        a.t = times_[i];  // the bar's time: bars are the time axis, shown or not
    }
    if (convert_ && std::isfinite(a.price)) {
        // Anchors are stored in the quoted price domain; this only happens in Actual mode.
    }
    return a;
}

QString ChartView::hit_drawing(const QPoint& pt, int* handle) const {
    const Pane* main = pane(0);
    if (!main) return {};
    for (int k = drawings_.size() - 1; k >= 0; --k) {
        const auto& d = drawings_[k];
        if (!d.visible_on(interval_)) continue;
        bool layer_visible = false;
        for (const auto& l : layers_)
            if (l.kind == LayerKind::Drawings && l.visible && l.id == d.layer) layer_visible = true;
        if (!layer_visible) continue;
        const auto pts = drawing_points(*main, d);
        for (int h = 0; h < pts.size(); ++h)
            if (QLineF(pts[h], pt).length() < 7) {
                if (handle) *handle = h;
                return d.uid;
            }
        if (handle) *handle = -1;
        auto seg_dist = [](QPointF p, QPointF a, QPointF b) {
            const QPointF ab = b - a;
            const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
            double t = len2 > 0 ? QPointF::dotProduct(p - a, ab) / len2 : 0;
            t = std::clamp(t, 0.0, 1.0);
            return QLineF(p, a + t * ab).length();
        };
        switch (d.tool) {
            case DrawTool::HorizontalLine:
            case DrawTool::HorizontalRay:
                if (std::fabs(pts[0].y() - pt.y()) < 5 && (d.tool == DrawTool::HorizontalLine || pt.x() >= pts[0].x())) return d.uid;
                break;
            case DrawTool::VerticalLine:
                if (std::fabs(pts[0].x() - pt.x()) < 5) return d.uid;
                break;
            case DrawTool::Rectangle:
            case DrawTool::Measure:
                if (pts.size() >= 2 && QRectF(pts[0], pts[1]).normalized().adjusted(-4, -4, 4, 4).contains(pt)) return d.uid;
                break;
            case DrawTool::Text:
                if (QRectF(pts[0].x(), pts[0].y() - 16, 120, 20).contains(pt)) return d.uid;
                break;
            case DrawTool::Fibonacci:
                if (pts.size() >= 2 && pt.y() >= std::min(pts[0].y(), pts[1].y()) - 4 && pt.y() <= std::max(pts[0].y(), pts[1].y()) + 4 &&
                    pt.x() >= std::min(pts[0].x(), pts[1].x()))
                    return d.uid;
                break;
            default:
                if (pts.size() >= 2 && seg_dist(pt, pts[0], pts[1]) < 5) return d.uid;
        }
    }
    return {};
}

void ChartView::cancel_order_drag() {
    if (drag_ != Drag::OrderLine) return;
    drag_ = Drag::None;
    drag_ref_.clear();
    drag_armed_ = false;
    setCursor(Qt::ArrowCursor);
}

void ChartView::mousePressEvent(QMouseEvent* e) {
    setFocus();
    // Another button during an order line's drag ends it, with nothing sent (B7): its release, and the menu, do nothing.
    if (drag_ == Drag::OrderLine && e->button() != Qt::LeftButton) {
        const QString ref = drag_ref_;
        cancel_order_drag();
        menu_blocked_ = true;
        Q_EMIT order_drag_cancelled(ref);
        return;
    }
    if (e->button() == Qt::LeftButton) menu_blocked_ = false;
    press_pos_ = e->pos();
    press_offset_ = right_offset_;
    press_spacing_ = spacing_;
    if (e->button() != Qt::LeftButton) return;
    // Indicator legend buttons.
    if (tool_ == DrawTool::None) {
        const auto [item, part] = legend_at(e->pos());
        if (part == LegendPart::Eye) Q_EMIT item_visibility_toggled(item);
        else if (part == LegendPart::Settings) Q_EMIT item_settings_requested(item);
        else if (part == LegendPart::Remove) Q_EMIT item_remove_requested(item);
        if (part != LegendPart::None) return;
    }
    // × on an order line's tag (B5): cancel through the window. Any other part of a tag takes the click (no pan from it).
    // × acts on release over the same × (mouseReleaseEvent); a press just after a cancel was asked for is ignored.
    // The Bracket tool (B6): a click on the main pane drops the entry there.
    if (bracket_tool_ && tool_ == DrawTool::None) {
        if (const auto v = price_at(e->pos())) Q_EMIT bracket_tool_clicked(*v);
        return;
    }
    if (tool_ == DrawTool::None) {
        const OrderHit hit = order_at(e->pos());
        const OrderLine* line = hit.line >= 0 && hit.line < orders_.lines.size() && orders_.lines[hit.line].order_ref == hit.order_ref
                                    ? &orders_.lines[hit.line]
                                    : nullptr;
        // A draft line (B6), which has no tag, is dragged by the line, at once.
        if (line && line->draft && hit.part != OrderPart::None && hit.part != OrderPart::Close) {
            drag_ = Drag::OrderLine;
            drag_ref_ = hit.order_ref;
            drag_armed_ = true;
            setCursor(Qt::SizeVerCursor);
            return;
        }
        // A working line with a grip (B7) by its tag or its grip, once the pointer has moved; else it was a click.
        if (line && line->grip && (hit.part == OrderPart::Tag || hit.part == OrderPart::Grip)) {
            drag_ = Drag::OrderLine;
            drag_ref_ = hit.order_ref;
            drag_armed_ = false;
            setCursor(Qt::SizeVerCursor);
            return;
        }
        if (hit.part == OrderPart::Close) {
            if (QDateTime::currentMSecsSinceEpoch() - close_sent_at_ > 600) close_pressed_ = hit.order_ref;
            return;
        }
        if (hit.part == OrderPart::Tag || hit.part == OrderPart::Grip) {
            if (line && !line->outside) tag_pressed_ = hit.order_ref;  // a click on it: order_clicked on release
            return;
        }
    }
    // Separator drag (between panes).
    for (int i = 1; i < panes_.size(); ++i)
        if (std::abs(e->pos().y() - panes_[i].plot.top()) <= 3 && e->pos().x() < width() - axis_w_) {
            drag_ = Drag::Separator;
            sep_index_ = i;
            return;
        }
    if (tool_ != DrawTool::None) {
        const bool snap = magnet_ != bool(e->modifiers() & Qt::ShiftModifier);
        pending_.push_back(anchor_at(e->pos(), snap));
        if (pending_.size() >= draw_tool_points(tool_)) {
            Drawing d;
            d.uid = new_uid("d");
            d.tool = tool_;
            d.anchors = pending_;
            d.interval = interval_name(interval_);
            d.layer = drawing_target_;  // the window checks and assigns the owning layer
            pending_.clear();
            tool_ = DrawTool::None;
            setCursor(Qt::ArrowCursor);
            Q_EMIT drawing_created(d);
            Q_EMIT tool_finished();
        }
        invalidate();
        return;
    }
    if (e->pos().y() >= height() - xaxis_h_) {
        drag_ = Drag::XAxis;
        return;
    }
    if (e->pos().x() >= width() - axis_w_) {
        if (Pane* pn = pane_at(e->pos())) {
            drag_ = Drag::YAxis;
            drag_pane_ = pn->id;
            press_min_ = pn->vmin;
            press_max_ = pn->vmax;
        }
        return;
    }
    int h = -1;
    const QString hit = drawings_ro_ ? QString() : hit_drawing(e->pos(), &h);
    if (!hit.isEmpty()) {
        selected_ = hit;
        for (const auto& d : drawings_)
            if (d.uid == hit) drag_orig_ = d;
        bool locked = drag_orig_.locked;
        for (const auto& l : layers_)
            if (l.id == drag_orig_.layer && l.locked) locked = true;
        drag_ = locked ? Drag::None : (h >= 0 ? Drag::Handle : Drag::MoveDrawing);
        handle_ = h;
        invalidate();
        return;
    }
    if (!selected_.isEmpty()) {
        selected_.clear();
        invalidate();
    }
    drag_ = Drag::Pan;
    drag_pane_ = -1;
    if (Pane* pn = pane_at(e->pos())) {
        drag_pane_ = pn->id;
        press_min_ = pn->vmin;
        press_max_ = pn->vmax;
    }
    setCursor(Qt::ClosedHandCursor);
}

void ChartView::mouseMoveEvent(QMouseEvent* e) {
    mouse_ = e->pos();
    mouse_in_ = true;
    const QPoint d = e->pos() - press_pos_;
    switch (drag_) {
        case Drag::Pan: {
            // The bars follow the pointer: right shows earlier bars, down shows higher prices.
            right_offset_ = press_offset_ - d.x() / spacing_;
            if (Pane* pn = pane(drag_pane_)) {
                if (pn->auto_scale && std::abs(d.y()) >= kVerticalPanThreshold) {
                    // A clear vertical drag takes the pane off auto-scale, starting from the range it
                    // shows now (double-click the price axis to go back to auto-scale).
                    pn->auto_scale = false;
                    press_min_ = pn->vmin;
                    press_max_ = pn->vmax;
                }
                if (!pn->auto_scale) {
                    const double frac = double(d.y()) / std::max(1, pn->plot.height());
                    if (pn->log && press_min_ > 0 && press_max_ > 0) {
                        const double k = std::exp((std::log(press_max_) - std::log(press_min_)) * frac);
                        pn->min = press_min_ * k;
                        pn->max = press_max_ * k;
                    } else {
                        const double dv = (press_max_ - press_min_) * frac;
                        pn->min = press_min_ + dv;
                        pn->max = press_max_ + dv;
                    }
                }
            }
            if (index_at(0) < 20 && backfill_timer_.elapsed() > 1500) {
                backfill_timer_.restart();
                Q_EMIT needs_backfill();
            }
            invalidate();
            Q_EMIT view_changed();
            break;
        }
        case Drag::XAxis: {
            spacing_ = std::clamp(press_spacing_ * std::exp(-d.x() / 200.0), 1.0, 60.0);
            invalidate();
            Q_EMIT view_changed();
            break;
        }
        case Drag::YAxis: {
            if (Pane* pn = pane(drag_pane_)) {
                pn->auto_scale = false;
                const double mid = (press_max_ + press_min_) / 2, half = (press_max_ - press_min_) / 2 * std::exp(d.y() / 150.0);
                pn->min = mid - half;
                pn->max = mid + half;
                invalidate();
            }
            break;
        }
        case Drag::Separator: {
            if (sep_index_ > 0 && sep_index_ < panes_.size()) {
                auto& a = panes_[sep_index_ - 1];
                auto& b = panes_[sep_index_];
                const double total_px = a.plot.height() + b.plot.height();
                const double total_w = a.weight + b.weight;
                const double ya = std::clamp(double(e->pos().y() - a.plot.top()), 30.0, total_px - 30.0);
                a.weight = total_w * ya / total_px;
                b.weight = total_w - a.weight;
                invalidate();
            }
            break;
        }
        case Drag::OrderLine: {
            // A working line moves only once the pointer has gone kOrderDragStart px: a shaky click isn't a modify (B7).
            if (!drag_armed_) {
                if (std::abs(e->pos().y() - press_pos_.y()) < kOrderDragStart) break;
                drag_armed_ = true;
            }
            // The price under the pointer, kept inside the plot.
            if (const Pane* main = pane(0)) {
                const int y = std::clamp(e->pos().y(), main->plot.top(), main->plot.bottom());
                const double v = value_at(*main, y);
                if (std::isfinite(v) && !convert_) Q_EMIT order_drag_moved(drag_ref_, v);
            }
            break;
        }
        case Drag::MoveDrawing:
        case Drag::Handle: {
            const Pane* main = pane(0);
            if (!main) break;
            for (auto& dr : drawings_) {
                if (dr.uid != selected_) continue;
                const Anchor now = anchor_at(e->pos(), false);
                const Anchor start = anchor_at(press_pos_, false);
                if (drag_ == Drag::Handle && handle_ >= 0 && handle_ < dr.anchors.size()) {
                    dr.anchors[handle_] = anchor_at(e->pos(), magnet_ != bool(e->modifiers() & Qt::ShiftModifier));
                } else {
                    // Move along the shared axes: by bars (or bricks) in X and by price in Y.
                    const double didx = index_at(e->pos().x()) - index_at(press_pos_.x());
                    for (int k = 0; k < dr.anchors.size(); ++k) {
                        dr.anchors[k] = drag_orig_.anchors[k];
                        dr.anchors[k].price += now.price - start.price;
                        dr.anchors[k].t = time_of_index(index_of_time(drag_orig_.anchors[k].t) + didx);
                    }
                }
            }
            invalidate();
            break;
        }
        case Drag::None:
            if (tool_ != DrawTool::None && !pending_.isEmpty()) invalidate();
            else {
                bool on_sep = false;
                for (int i = 1; i < panes_.size(); ++i)
                    if (std::abs(e->pos().y() - panes_[i].plot.top()) <= 3) on_sep = true;
                const auto part = legend_at(e->pos()).second;
                const bool on_button = part == LegendPart::Eye || part == LegendPart::Settings || part == LegendPart::Remove;
                const auto ohit = tool_ == DrawTool::None && !bracket_tool_ ? order_at(e->pos()) : OrderHit{};
                const OrderLine* ol = ohit.line >= 0 && ohit.line < orders_.lines.size() ? &orders_.lines[ohit.line] : nullptr;
                const bool on_draft = ol && ohit.part != OrderPart::None && ohit.part != OrderPart::Close &&
                                      (ol->draft || (ol->grip && ohit.part != OrderPart::Line));
                const bool on_tag = ol && !ol->outside && (ohit.part == OrderPart::Tag || ohit.part == OrderPart::Close);
                if (bracket_tool_) setCursor(Qt::CrossCursor);
                else if (tool_ == DrawTool::None)
                    setCursor(on_draft  ? Qt::SizeVerCursor
                              : on_button || on_tag ? Qt::PointingHandCursor
                              : on_sep  ? Qt::SplitVCursor
                              : e->pos().x() >= width() - axis_w_ ? Qt::SizeVerCursor
                                                                  : Qt::ArrowCursor);
                update();
            }
            break;
    }
    // The trade under the pointer (O10): a change repaints the overlay pass only; the cached chart stays.
    const bool idle = drag_ == Drag::None && tool_ == DrawTool::None;
    const int h = idle ? trade_at(e->pos()) : -1;
    if (h >= 0) setCursor(Qt::PointingHandCursor);
    if (h != hover_) {
        hover_ = h;
        update();
    }
    if (!bars_.isEmpty()) {
        const int idx = std::clamp(int(std::lround(index_at(e->pos().x()))), 0, int(bars_.size()) - 1);
        Q_EMIT crosshair_moved(idx, times_.value(idx));
    }
}

void ChartView::mouseReleaseEvent(QMouseEvent* e) {
    if (drag_ == Drag::OrderLine) {
        if (e->button() != Qt::LeftButton) return;  // only the button that started the drag ends it
        drag_ = Drag::None;
        const QString ref = std::exchange(drag_ref_, QString());
        const bool moved = std::exchange(drag_armed_, false);
        setCursor(Qt::ArrowCursor);
        if (moved) Q_EMIT order_drag_finished(ref);
        else Q_EMIT order_clicked(ref);  // a working line pressed and released in place (B7)
        return;
    }
    if (!tag_pressed_.isEmpty()) {
        const QString ref = std::exchange(tag_pressed_, QString());
        const OrderHit hit = order_at(e->pos());
        if (e->button() == Qt::LeftButton && hit.order_ref == ref && (hit.part == OrderPart::Tag || hit.part == OrderPart::Grip))
            Q_EMIT order_clicked(ref);
        return;
    }
    if (!close_pressed_.isEmpty()) {
        const QString ref = std::exchange(close_pressed_, QString());
        const OrderHit hit = order_at(e->pos());
        if (e->button() == Qt::LeftButton && hit.part == OrderPart::Close && hit.order_ref == ref) {
            close_sent_at_ = QDateTime::currentMSecsSinceEpoch();
            Q_EMIT order_cancel_requested(ref);
        }
        return;
    }
    if ((drag_ == Drag::MoveDrawing || drag_ == Drag::Handle) && !selected_.isEmpty()) {
        for (const auto& d : drawings_)
            if (d.uid == selected_ && d.to_json() != drag_orig_.to_json()) Q_EMIT drawing_modified(d, drag_orig_);
    }
    drag_ = Drag::None;
    if (tool_ == DrawTool::None) setCursor(Qt::ArrowCursor);
}

void ChartView::set_legend_read_only(bool on) {
    if (on == legend_ro_) return;
    legend_ro_ = on;
    invalidate();
}

void ChartView::mouseDoubleClickEvent(QMouseEvent* e) {
    // A double click on an order's tag does nothing more: not the settings of whatever is under it.
    if (const auto part = order_at(e->pos()).part; part != OrderPart::None && part != OrderPart::Line) return;
    if (e->pos().x() >= width() - axis_w_) {
        if (Pane* pn = pane_at(e->pos())) {
            pn->auto_scale = true;
            invalidate();
        }
        return;
    }
    const QString hit = hit_drawing(e->pos(), nullptr);
    if (!hit.isEmpty()) {
        Q_EMIT drawing_edit_requested(hit);
        return;
    }
    // An indicator's settings: double-click its legend row or one of its plotted lines (never on a read-only legend).
    if (legend_ro_) return;
    const auto [item, part] = legend_at(e->pos());
    if (part == LegendPart::Text) {
        Q_EMIT item_settings_requested(item);
        return;
    }
    const QString ind = hit_indicator_plot(e->pos());
    if (!ind.isEmpty()) Q_EMIT item_settings_requested(ind);
}

void ChartView::zoom(double factor, double anchor_x) {
    if (anchor_x < 0) anchor_x = width() - axis_w_;
    const double idx = index_at(anchor_x);
    spacing_ = std::clamp(spacing_ * factor, 1.0, 60.0);
    // Keep the bar under the anchor fixed.
    const double right = width() - axis_w_;
    right_offset_ = (right - anchor_x - spacing_ / 2.0) / spacing_ - (bars_.size() - 1 - idx);
    invalidate();
    Q_EMIT view_changed();
    if (index_at(0) < 20 && backfill_timer_.elapsed() > 1500) {
        backfill_timer_.restart();
        Q_EMIT needs_backfill();
    }
}

void ChartView::wheelEvent(QWheelEvent* e) {
    const double steps = e->angleDelta().y() / 120.0;
    const QPointF pos = e->position();
    if (pos.x() >= width() - axis_w_ || (e->modifiers() & Qt::ControlModifier)) {
        if (Pane* pn = pane_at(pos.toPoint())) {
            pn->auto_scale = false;
            const double mid = value_at(*pn, pos.y());
            const double f = std::pow(0.9, steps);
            pn->min = mid - (mid - pn->vmin) * f;
            pn->max = mid + (pn->vmax - mid) * f;
            invalidate();
        }
        return;
    }
    if (e->modifiers() & Qt::ShiftModifier) {
        right_offset_ -= steps * 5;
        invalidate();
        return;
    }
    zoom(std::pow(1.15, steps), pos.x());
}

void ChartView::keyPressEvent(QKeyEvent* e) {
    switch (e->key()) {
        case Qt::Key_Plus:
        case Qt::Key_Equal: zoom(1.2); break;
        case Qt::Key_Minus: zoom(1 / 1.2); break;
        case Qt::Key_Left:
            right_offset_ -= 5;
            invalidate();
            if (index_at(0) < 20) Q_EMIT needs_backfill();
            break;
        case Qt::Key_Right:
            right_offset_ += 5;
            invalidate();
            break;
        case Qt::Key_End: reset_axes(); break;
        case Qt::Key_Escape:
        {
            // Esc does one thing: it leaves a drawing tool, or clears the selection, or else goes to the window, which
            // leaves the Bracket tool or discards the draft (B6). An order line's drag ends here first: the window's Esc
            // undoes a working line's move or discards the draft, and the drag must not carry on after it (B7).
            cancel_order_drag();
            const bool used = tool_ != DrawTool::None || !selected_.isEmpty();
            if (tool_ != DrawTool::None) set_tool(DrawTool::None);
            selected_.clear();
            invalidate();
            if (!used) Q_EMIT escape_pressed();
            break;
        }
        case Qt::Key_Delete:
            if (!selected_.isEmpty() && !drawings_ro_) {
                const QString uid = selected_;
                selected_.clear();
                Q_EMIT drawing_deleted(uid);
            }
            break;
        default: QWidget::keyPressEvent(e);
    }
}

void ChartView::leaveEvent(QEvent*) {
    mouse_in_ = false;
    hover_ = -1;
    update();
}

void ChartView::contextMenuEvent(QContextMenuEvent* e) {
    if (std::exchange(menu_blocked_, false)) return;
    if (drag_ == Drag::OrderLine) return;
    QString layer;
    const QString hit = hit_drawing(e->pos(), nullptr);
    if (!hit.isEmpty()) {
        selected_ = hit;
        invalidate();
        layer = "drawing:" + hit;
    }
    Q_EMIT context_menu(e->globalPos(), layer);
}

void ChartView::scroll_to_latest() {
    right_offset_ = 5;
    invalidate();
    Q_EMIT view_changed();
}

void ChartView::reset_axes() {
    spacing_ = kDefaultSpacing;  // zoom 1
    right_offset_ = 5;           // the latest bar at the right, with the usual margin
    for (auto& p : panes_) {
        p.auto_scale = true;     // panes with a fixed scale (e.g. RSI 0-100) keep it
        if (p.id == 0) p.fit = kResetFit;  // visible bars in the centre 75% of the main pane
    }
    invalidate();
    Q_EMIT view_changed();
    if (index_at(0) < 20 && backfill_timer_.elapsed() > 1500) {
        backfill_timer_.restart();
        Q_EMIT needs_backfill();
    }
}

void ChartView::go_to_time(Millis t) {
    if (times_.isEmpty()) return;
    auto it = std::lower_bound(times_.begin(), times_.end(), t);
    const int i = std::clamp(int(it - times_.begin()), 0, int(times_.size()) - 1);
    // Centre the bar.
    const double visible = (width() - axis_w_) / spacing_;
    right_offset_ = visible / 2.0 - (times_.size() - 1 - i);
    invalidate();
    if (i < 20) Q_EMIT needs_backfill();
}

QJsonObject ChartView::view_state() const {
    QJsonArray ps;
    for (const auto& p : panes_)
        ps.append(QJsonObject{{"id", p.id}, {"weight", p.weight}, {"auto", p.auto_scale}, {"fit", p.fit}, {"log", p.log}, {"min", p.min}, {"max", p.max}});
    return QJsonObject{{"spacing", spacing_}, {"panes", ps}};
}

void ChartView::restore_view_state(const QJsonObject& o) {
    spacing_ = std::clamp(o["spacing"].toDouble(kDefaultSpacing), 1.0, 60.0);
    for (const auto& v : o["panes"].toArray()) {
        const auto j = v.toObject();
        const int id = j["id"].toInt();
        Pane* p = pane(id);
        if (!p) {
            panes_.push_back(Pane{id, 1.0});
            p = &panes_.back();
        }
        p->weight = j["weight"].toDouble(p->weight);
        p->auto_scale = j["auto"].toBool(true);
        p->fit = std::clamp(j["fit"].toDouble(0), 0.0, 1.0);
        p->log = j["log"].toBool(false);
        p->min = j["min"].toDouble();
        p->max = j["max"].toDouble();
    }
    invalidate();
}

}  // namespace swa::chart
