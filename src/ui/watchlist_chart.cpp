// SPDX-License-Identifier: Apache-2.0
#include "ui/watchlist_chart.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QVBoxLayout>

#include <algorithm>

#include "base/format.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_feed.hpp"
#include "ui/chart_prefs.hpp"
#include "ui/chart_studies.hpp"

namespace swa::ui {

namespace {

// The Chart and Volume layers a chart has without a default setup (as a new chart window's, less its Drawings and Trades).
chart::LayerState chart_layer() {
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    c.name = "Chart";
    c.icon = "chart";
    return c;
}

chart::LayerState volume_layer() {
    chart::LayerState v;
    v.id = "volume";
    v.kind = chart::LayerKind::Volume;
    v.name = "Volume";
    v.icon = "volume";
    v.z = -10;
    v.style = QJsonObject{{"height", 0.2}, {"show_ma", true}, {"ma", 20}};
    return v;
}

bool kept_kind(chart::LayerKind k) {
    // No trades, no triggers (alerts stay with chart windows) and no drawings (they belong to a chart window's symbol).
    return k != chart::LayerKind::Trades && k != chart::LayerKind::Trigger && k != chart::LayerKind::Drawings;
}

}  // namespace

WatchlistChart::WatchlistChart(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    // A slim header: the symbol, the company name (dropped first when narrow) and the interval (D4).
    head_ = new QWidget(this);
    auto* h = new QHBoxLayout(head_);
    h->setContentsMargins(6, 1, 4, 1);
    h->setSpacing(6);
    symbol_ = new QLabel(head_);
    QFont bold = symbol_->font();
    bold.setBold(true);
    symbol_->setFont(bold);
    name_ = new QLabel(head_);
    name_->setForegroundRole(QPalette::PlaceholderText);
    name_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // takes what is left, and is elided to it
    name_->installEventFilter(this);
    interval_ = new QComboBox(head_);
    interval_->setToolTip("Interval");
    for (auto iv : all_intervals()) interval_->addItem(interval_name(iv), int(iv));
    h->addWidget(symbol_);
    h->addWidget(name_, 1);
    h->addWidget(interval_);
    v->addWidget(head_);
    view_ = new chart::ChartView(this);
    view_->set_legend_read_only(true);  // D5b
    // A chart window's view is at least 320 x 220; this one fits the watchlist: 120 px with its header (D8), and a narrow
    // side column. Its panes share whatever height it has.
    view_->setMinimumSize(120, 60);
    v->addWidget(view_, 1);
    setMinimumHeight(120);  // D8

    feed_ = new ChartFeed(ctx_, view_, this);
    feed_->header_title = [] { return QString(); };  // the slim header names the symbol and the interval
    feed_->set_live_user("Watchlist chart");  // named in the Live symbols panel
    studies_ = new ChartStudies(ctx_.indicators, kStudyPrefix, view_, this);
    view_->set_study_lookup([this](const QString& item) { return studies_->view(item); });

    // D4: Settings -> Charts' default timeframe, regular hours. A saved workspace sets its own.
    if (ctx_.user) {
        const ChartPrefs prefs = load_chart_prefs(*ctx_.user);
        iv_ = prefs.default_interval;
        view_->set_show_outside_hours(prefs.show_outside_hours);
    }
    interval_->setCurrentIndex(interval_->findData(int(iv_)));
    connect(interval_, &QComboBox::currentIndexChanged, this, [this](int i) { set_interval(Interval(interval_->itemData(i).toInt())); });

    connect(feed_, &ChartFeed::series_changed, this, [this](bool, bool recovered) {
        if (recovered) update_badges();
        if (view_->config().type == chart::ChartType::Renko) attach_studies();  // the study bricks follow the chart's
    });
    connect(feed_, &ChartFeed::feed_state_changed, this, &WatchlistChart::update_badges);
    connect(feed_, &ChartFeed::muted_changed, this, [this] {
        const bool m = feed_->muted(in_);
        if (m == muted_) return;
        muted_ = m;
        update_demand();
        feed_->refresh();
        update_badges();
    });
    connect(studies_, &ChartStudies::outputs_changed, feed_, &ChartFeed::request_repaint);
    connect(studies_, &ChartStudies::status_changed, view_, [this] { view_->invalidate(); });
    connect(studies_, &ChartStudies::inputs_pruned, this, [this](const QString& item_id, const QJsonObject& kept) {
        for (auto& l : layers_)
            for (auto& it : l.items)
                if (it.id == item_id) it.inputs = kept;  // in memory only: the default setup is never written from here
        apply_layers();
    });
    connect(view_, &chart::ChartView::needs_backfill, feed_, &ChartFeed::extend_back);
    connect(view_, &chart::ChartView::context_menu, this, [this](QPoint global, const QString&) {
        auto m = make_menu(this);
        m->exec(global);
    });
    // The badges follow the market opening and closing.
    market_clock_.setInterval(30000);
    connect(&market_clock_, &QTimer::timeout, this, &WatchlistChart::update_badges);
    market_clock_.start();
    apply_layers();
    update_header();
    view_->set_empty_hint("Select a symbol in the watchlist");
}

WatchlistChart::~WatchlistChart() {
    studies_->detach_all();
    feed_->close();
    // The view was made before the feed and the studies: they go first (ChartFeed and ChartStudies need it).
    delete studies_;
    studies_ = nullptr;
    delete feed_;
    feed_ = nullptr;
}

QString WatchlistChart::study_uid(const QString& item_id) const { return studies_->uid(item_id); }

bool WatchlistChart::holds_demand() const { return feed_->holds_demand(); }

QString WatchlistChart::header_symbol() const { return symbol_->text(); }

void WatchlistChart::set_on(bool on) {
    if (on == on_) return;
    on_ = on;
    if (on) {
        read_default_setup();
        apply_setup();
        reopen();
    } else {
        feed_->update_demand(in_, iv_, false);
        studies_->detach_all();
        feed_->close();  // the quote hold goes too
        view_->set_series(nullptr, false);
        view_->set_badges({});
    }
}

void WatchlistChart::show_row(const Instrument& row, const Instrument& target) {
    row_ = row;
    const bool same = target.valid() && in_.valid() && target.id == in_.id;
    in_ = target;
    if (same && !stale_ && (feed_->is_open() || !on_)) {
        update_header();  // e.g. an option row of the same underlying
        return;
    }
    view_->auto_scale_all();  // a price range belongs to the old symbol
    if (on_) reopen();
    else update_header();
}

void WatchlistChart::take_interval(Interval iv) {
    iv_ = iv;
    interval_->blockSignals(true);
    interval_->setCurrentIndex(interval_->findData(int(iv)));
    interval_->blockSignals(false);
    view_->auto_scale_all();  // a range fits the old interval's bars
}

void WatchlistChart::take_chart_type(chart::ChartType t) {
    type_ = t;
    auto c = view_->config();
    c.type = t;
    view_->set_config(c);
}

void WatchlistChart::set_interval(Interval iv) {
    if (iv == iv_) return;
    take_interval(iv);
    if (on_ && in_.valid()) reopen();
    else update_header();
    Q_EMIT state_changed();
}

void WatchlistChart::set_chart_type(chart::ChartType t) {
    if (t == type_) return;
    take_chart_type(t);
    if (on_) attach_studies();  // Renko and Kagi studies compute on the chart's own bricks
    update_badges();
    Q_EMIT state_changed();
}

void WatchlistChart::set_volume(bool on) {
    if (on == volume_) return;
    volume_ = on;
    apply_layers();
    Q_EMIT state_changed();
}

void WatchlistChart::restore(Interval iv, chart::ChartType t, bool volume) {
    const bool reopen_needed = iv != iv_ || t != type_;  // Volume is only a layer's visibility
    if (iv != iv_) take_interval(iv);
    if (t != type_) take_chart_type(t);
    if (volume != volume_) {
        volume_ = volume;
        apply_layers();
    }
    if (on_ && reopen_needed) stale_ = true;
    update_header();
    update_badges();
}

void WatchlistChart::set_live(bool on) {
    if (on == live_) return;
    live_ = on;
    update_demand();
    feed_->refresh();
    update_badges();
}

void WatchlistChart::update_demand() {
    // On screen only (D7): a chart switched off, the watchlist's Hide, a closed dock or a background tab, and the Trade
    // history view all leave it hidden.
    feed_->update_demand(in_, iv_, on_ && live_ && !muted_ && isVisible());
}

void WatchlistChart::set_theme(const chart::Theme& t) { view_->set_theme(t); }

void WatchlistChart::set_show_outside_hours(bool on) { view_->set_show_outside_hours(on); }

void WatchlistChart::default_setup_saved() {
    if (!on_) return;  // read when it is switched on
    read_default_setup();
    studies_->detach_all();
    apply_setup();
    attach_studies();
}

void WatchlistChart::scripts_reloaded(const QString& script_id) {
    if (on_ && in_.valid()) studies_->reattach(layers_, script_id, in_, iv_, SessionMode::Regular);
}

void WatchlistChart::read_default_setup() {
    ++setup_reads_;
    setup_ = ctx_.user ? ctx_.user->layout_template(QString()) : std::nullopt;
}

void WatchlistChart::apply_setup() {
    QVector<chart::LayerState> layers;
    if (setup_) {
        for (const auto& l : read_layers((*setup_)["layers"].toArray(), nullptr))
            if (kept_kind(l.kind)) layers.push_back(l);
    } else {
        layers = {chart_layer()};
    }
    if (std::none_of(layers.cbegin(), layers.cend(), [](const chart::LayerState& l) { return l.kind == chart::LayerKind::Volume; }))
        layers.push_back(volume_layer());
    layers_ = layers;
    // The setup's chart settings apply, except the chart type, which is this chart's own (D4).
    chart::ChartConfig c = setup_ && setup_->contains("chart") ? chart::ChartConfig::from_json((*setup_)["chart"].toObject()) : chart::ChartConfig{};
    c.type = type_;
    view_->set_config(c);
    apply_layers();
}

void WatchlistChart::apply_layers() {
    auto shown = layers_;
    for (auto& l : shown)
        if (l.kind == chart::LayerKind::Volume) l.visible = l.visible && volume_;  // the menu's Volume (D9)
    view_->layers() = flatten_layers(shown);
    view_->layers_changed();
}

void WatchlistChart::reopen() {
    stale_ = false;
    update_header();
    if (!in_.valid()) {
        feed_->update_demand(in_, iv_, false);
        studies_->detach_all();
        feed_->close();
        view_->set_series(nullptr, false);
        view_->set_badges({});
        view_->set_empty_hint(empty_reason());
        return;
    }
    feed_->open(in_, iv_, SessionMode::Regular);  // closes the last symbol's series first
    muted_ = feed_->muted(in_);
    attach_studies();
    update_demand();
    update_badges();
}

void WatchlistChart::attach_studies() {
    if (!on_ || !in_.valid()) return;
    ++study_attaches_;
    studies_->attach_all(layers_, in_, iv_, SessionMode::Regular);
    view_->invalidate();
}

QString WatchlistChart::empty_reason() const {
    if (row_.valid() && row_.is_option()) return "No chart for " + row_.display_name() + ": its underlying stock isn't known";
    return "Select a symbol in the watchlist";
}

void WatchlistChart::update_header() {
    if (!in_.valid()) {
        symbol_->setText(row_.valid() ? row_.display_name() : QString("No symbol"));
        symbol_->setForegroundRole(row_.valid() ? QPalette::WindowText : QPalette::PlaceholderText);
        full_name_.clear();
    } else {
        symbol_->setText(in_.display_name());
        symbol_->setForegroundRole(QPalette::WindowText);
        // An option row shows its underlying, and says so (D3).
        full_name_ = row_.valid() && row_.is_option() ? "underlying of " + row_.display_name() : in_.name;
    }
    update_name_text();
}

void WatchlistChart::update_name_text() {
    const QString shown = name_->fontMetrics().elidedText(full_name_, Qt::ElideRight, name_->width());
    name_->setText(shown == QStringLiteral("…") ? QString() : shown);
    name_->setToolTip(full_name_);
}

void WatchlistChart::update_badges() {
    if (!on_ || !in_.valid()) {
        view_->set_badges({});
        return;
    }
    QStringList b = feed_->badges(in_, SessionMode::Regular, live_, muted_);
    const auto t = view_->config().type;
    if (t == chart::ChartType::HeikinAshi || t == chart::ChartType::Renko || t == chart::ChartType::Kagi)
        b << chart::chart_type_name(t) + ": synthetic" + (t == chart::ChartType::Renko ? QString(" (box %1)").arg(fmt::price(view_->renko_box(), -1)) : QString());
    view_->set_badges(b);
}

std::unique_ptr<QMenu> WatchlistChart::make_menu(QWidget* parent) {
    // D9: no Trade…, Buy, Sell or bracket items, no drawing tools and no indicator items.
    auto m = std::make_unique<QMenu>(parent);
    auto* open = m->addAction("Open in active window", [this] { Q_EMIT open_symbol(in_, false); });
    auto* open_new = m->addAction("Open in new window", [this] { Q_EMIT open_symbol(in_, true); });
    open->setEnabled(in_.valid());
    open_new->setEnabled(in_.valid());
    m->addSeparator();
    // The current value after a tab: QMenu draws it in the shortcut column, as the mockup's dimmed "5m ▸".
    auto* ivm = m->addMenu("Interval\t" + interval_name(iv_));
    for (auto iv : all_intervals()) {
        auto* a = ivm->addAction(interval_name(iv), [this, iv] { set_interval(iv); });
        a->setCheckable(true);
        a->setChecked(iv == iv_);
    }
    auto* tm = m->addMenu("Chart type\t" + chart::chart_type_name(type_));
    for (auto t : chart::all_chart_types()) {
        auto* a = tm->addAction(chart::chart_type_name(t), [this, t] { set_chart_type(t); });
        a->setCheckable(true);
        a->setChecked(t == type_);
    }
    auto* vol = m->addAction("Volume");
    vol->setCheckable(true);
    vol->setChecked(volume_);
    connect(vol, &QAction::toggled, this, [this](bool on) { set_volume(on); });
    m->addSeparator();
    m->addAction("Reset axis", [this] { view_->reset_axes(); });
    return m;
}

void WatchlistChart::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    update_demand();  // the bars missed while hidden come from the stream's gap fetch (the series stayed open)
    update_name_text();
}

void WatchlistChart::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    update_demand();  // hidden: no demand at once
}

bool WatchlistChart::eventFilter(QObject* o, QEvent* e) {
    if (o == name_ && e->type() == QEvent::Resize) update_name_text();
    return QWidget::eventFilter(o, e);
}

}  // namespace swa::ui
