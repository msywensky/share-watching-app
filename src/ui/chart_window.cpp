// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_window.hpp"
#include "ui/link_button.hpp"
#include "ui/chart_prefs.hpp"
#include "ui/chart_bracket.hpp"

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDateTimeEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QShortcut>
#include <QSlider>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTimeZone>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "base/base.hpp"
#include "history/history.hpp"
#include "indicators/indicators.hpp"
#include "market/market.hpp"
#include "market/registry.hpp"
#include "portfolio/portfolio.hpp"
#include "scripting/scripting.hpp"
#include "store/stores.hpp"
#include "trades/chart_trades.hpp"
#include "ui/chart_orders.hpp"
#include "ui/chart_trades.hpp"
#include "ui/dialogs.hpp"
#include "ui/flow_layout.hpp"
#include "ui/order_ticket.hpp"

namespace swa::ui {

namespace {

QToolButton* tbtn(const QString& text, const QString& tip, QWidget* parent, bool checkable = false) {
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setCheckable(checkable);
    b->setAutoRaise(true);
    return b;
}

}  // namespace

QStringList layer_icon_ids() {
    return {"chart", "volume", "moving_average", "vwap", "volatility", "momentum", "levels", "volume_profile", "trigger", "drawings", "trades", "other"};
}

QIcon layer_icon(const QString& id, const QColor& c) {
    QPixmap pm(18, 18);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(c, 1.6));
    p.setBrush(Qt::NoBrush);
    if (id == "chart") {
        p.setBrush(c);
        p.drawRect(4, 6, 3, 7);
        p.drawRect(11, 3, 3, 9);
        p.drawLine(5, 3, 5, 15);
        p.drawLine(12, 1, 12, 15);
    } else if (id == "volume") {
        p.setBrush(c);
        p.drawRect(2, 10, 3, 6);
        p.drawRect(7, 6, 3, 10);
        p.drawRect(12, 8, 3, 8);
    } else if (id == "moving_average" || id == "vwap") {
        QPainterPath path;
        path.moveTo(1, 14);
        path.cubicTo(6, 2, 11, 16, 17, 4);
        p.drawPath(path);
        if (id == "vwap") p.drawText(QRect(0, 0, 18, 18), Qt::AlignBottom | Qt::AlignRight, "v");
    } else if (id == "volatility") {
        p.drawPolyline(QPolygonF{QPointF(1, 9), QPointF(4, 3), QPointF(7, 15), QPointF(10, 4), QPointF(13, 14), QPointF(17, 8)});
    } else if (id == "momentum") {
        p.drawLine(1, 9, 17, 9);
        p.drawPolyline(QPolygonF{QPointF(1, 14), QPointF(6, 4), QPointF(11, 12), QPointF(17, 2)});
    } else if (id == "levels") {
        p.drawLine(1, 5, 17, 5);
        p.drawLine(1, 12, 17, 12);
    } else if (id == "volume_profile") {
        p.setBrush(c);
        p.drawRect(1, 2, 10, 3);
        p.drawRect(1, 7, 15, 3);
        p.drawRect(1, 12, 7, 3);
    } else if (id == "trigger") {
        p.setBrush(c);
        p.drawPolygon(QPolygonF{QPointF(9, 2), QPointF(2, 15), QPointF(16, 15)});
    } else if (id == "drawings") {
        p.drawLine(2, 16, 16, 2);
        p.drawEllipse(QPointF(2, 16), 1.5, 1.5);
        p.drawEllipse(QPointF(16, 2), 1.5, 1.5);
    } else if (id == "trades") {  // a buy below, a sell above (0016)
        p.setBrush(c);
        p.drawPolygon(QPolygonF{QPointF(5, 9), QPointF(1, 16), QPointF(9, 16)});
        p.setBrush(Qt::NoBrush);
        p.drawPolygon(QPolygonF{QPointF(13, 9), QPointF(9, 2), QPointF(17, 2)});
    } else {
        p.drawEllipse(3, 3, 12, 12);
    }
    return QIcon(pm);
}

namespace {
// Calls `f` when the row widget (or a label in it) is clicked, so a click anywhere on a row selects it.
class ClickFilter : public QObject {
public:
    ClickFilter(QObject* parent, std::function<void()> f) : QObject(parent), f_(std::move(f)) {}

protected:
    bool eventFilter(QObject*, QEvent* e) override {
        if (e->type() == QEvent::MouseButtonPress) f_();
        return false;
    }

private:
    std::function<void()> f_;
};

void on_click(QWidget* row, std::function<void()> f) {
    auto* filter = new ClickFilter(row, std::move(f));
    row->installEventFilter(filter);
    for (auto* l : row->findChildren<QLabel*>()) l->installEventFilter(filter);
}

QString kind_title(chart::LayerKind k) {
    switch (k) {
        case chart::LayerKind::Indicator: return "Indicators";
        case chart::LayerKind::Trigger: return "Triggers";
        case chart::LayerKind::Drawings: return "Drawings";
        case chart::LayerKind::Trades: return "Trades";
        case chart::LayerKind::Volume: return "Volume";
        case chart::LayerKind::Chart: return "Chart";
    }
    return "Layer";
}

QString kind_icon(chart::LayerKind k) {
    switch (k) {
        case chart::LayerKind::Indicator: return "moving_average";
        case chart::LayerKind::Trigger: return "trigger";
        case chart::LayerKind::Drawings: return "drawings";
        case chart::LayerKind::Trades: return "trades";
        case chart::LayerKind::Volume: return "volume";
        case chart::LayerKind::Chart: return "chart";
    }
    return "other";
}

bool holds_items(chart::LayerKind k) { return k == chart::LayerKind::Indicator || k == chart::LayerKind::Trigger; }
bool is_container(chart::LayerKind k) { return holds_items(k) || k == chart::LayerKind::Drawings; }

QString drawing_label(const chart::Drawing& d) {
    QString s = chart::draw_tool_name(d.tool);
    if (!d.text.isEmpty()) s += ": " + d.text.left(24);
    return s;
}

// The Trades layer as a new window, or layers saved before it existed, get it (0016 O5): shown, All, every switch on.
chart::LayerState default_trades_layer(const QString& id = "trades") {
    chart::LayerState l;
    l.id = id;
    l.kind = chart::LayerKind::Trades;
    l.name = "Trades";
    l.icon = "trades";
    l.z = 110;
    l.config = chart::TradesConfig{}.to_json();
    return l;
}

bool fixed_layer(chart::LayerKind k) {
    return k == chart::LayerKind::Chart || k == chart::LayerKind::Volume || k == chart::LayerKind::Trades;
}
}  // namespace

// ================================================================ layer manager
LayerManager::LayerManager(ChartWindow* w, QWidget* parent) : QWidget(parent), w_(w) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto* title = new QLabel("<b>Layers</b>", this);
    v->addWidget(title);
    auto* bar = new QHBoxLayout();
    auto* add_layer = tbtn("+ Layer", "Add an indicator, trigger or drawings layer", this);
    auto* lmenu = new QMenu(add_layer);
    lmenu->addAction(layer_icon("moving_average"), "Indicator layer…", [w] { w->add_layer_interactive(chart::LayerKind::Indicator); });
    lmenu->addAction(layer_icon("trigger"), "Trigger layer…", [w] { w->add_layer_interactive(chart::LayerKind::Trigger); });
    lmenu->addAction(layer_icon("drawings"), "Drawings layer…", [w] { w->add_layer_interactive(chart::LayerKind::Drawings); });
    add_layer->setMenu(lmenu);
    add_layer->setPopupMode(QToolButton::InstantPopup);
    auto* add_ind = tbtn("+ Indicator", "Add an indicator to the selected indicator layer", this);
    auto* add_fill = tbtn("+ Fill", "Fill between two lines in the selected indicator layer (a centre and an outlier line)", this);
    auto* add_trg = tbtn("+ Trigger", "Add a trigger to the selected trigger layer", this);
    save_ = tbtn("Save", "Save this window's chart settings and layers as the setup for this symbol", this);
    auto* smenu = new QMenu(save_);
    smenu->addAction("Save as default", [w] { w->save_default_setup(); });
    smenu->addAction("Load default", [w] { w->load_default_setup(); });
    save_->setMenu(smenu);
    save_->setPopupMode(QToolButton::MenuButtonPopup);
    bar->addWidget(add_layer);
    bar->addWidget(add_ind);
    bar->addWidget(add_fill);
    bar->addWidget(add_trg);
    bar->addStretch();
    bar->addWidget(save_);
    v->addLayout(bar);
    tree_ = new QTreeWidget(this);
    tree_->setHeaderHidden(true);
    tree_->setColumnCount(1);
    tree_->setIndentation(14);
    v->addWidget(tree_, 1);
    auto* hint = new QLabel("Click a layer to make it the target for new indicators, triggers or drawings.", this);
    hint->setWordWrap(true);
    hint->setStyleSheet("color: #888;");  // the interface font (Settings -> Display)
    v->addWidget(hint);
    connect(add_ind, &QToolButton::clicked, this, [this] {
        IndicatorCatalogDialog d(w_->ctx(), this);
        if (d.exec() == QDialog::Accepted && !d.selected().isEmpty()) w_->add_indicator(d.selected());
    });
    connect(add_fill, &QToolButton::clicked, this, [this] { w_->add_fill(); });
    connect(add_trg, &QToolButton::clicked, this, [this] { w_->add_trigger(); });
    connect(save_, &QToolButton::clicked, this, [this] { w_->save_symbol_setup(); });
    setMinimumWidth(320);
}

void LayerManager::set_dirty(bool dirty) {
    save_->setText(dirty ? "Save •" : "Save");
    save_->setToolTip(dirty ? "Unsaved changes. Save this window's chart settings and layers as the setup for this symbol"
                            : "Save this window's chart settings and layers as the setup for this symbol");
}

QMenu* LayerManager::move_menu(QWidget* parent, chart::LayerKind kind, const QString& from_layer, const std::function<void(QString)>& to) {
    auto* m = new QMenu("Move to layer", parent);
    for (const auto& l : w_->layers())
        if (l.kind == kind && l.id != from_layer) m->addAction(layer_icon(l.icon.isEmpty() ? kind_icon(kind) : l.icon), l.name, [to, id = l.id] { to(id); });
    if (!m->isEmpty()) m->addSeparator();
    m->addAction("New layer…", [to] { to(QString()); });
    return m;
}

QWidget* LayerManager::layer_row(const chart::LayerState& l) {
    auto* row = new QWidget();
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(2);
    auto* eye = new QCheckBox(row);
    eye->setChecked(l.visible);
    eye->setToolTip("Display / hide the layer and everything on it");
    auto* icon = new QToolButton(row);
    icon->setIcon(layer_icon(l.icon.isEmpty() ? kind_icon(l.kind) : l.icon));
    icon->setAutoRaise(true);
    icon->setToolTip("Choose icon");
    auto* imenu = new QMenu(icon);
    for (const auto& id : layer_icon_ids())
        imenu->addAction(layer_icon(id), id, [this, lid = l.id, id] {
            w_->change([this, lid, id] {
                if (auto* x = w_->layer(lid)) x->icon = id;
            });
        });
    icon->setMenu(imenu);
    icon->setPopupMode(QToolButton::InstantPopup);
    const bool active = is_container(l.kind) && w_->active_layer(l.kind) == l.id;
    int count = l.items.size();
    if (l.kind == chart::LayerKind::Drawings) {
        count = 0;
        for (const auto& d : w_->drawings()) count += d.layer == l.id;
    }
    auto* name = new QLabel((active ? "▸ " : "") + l.name.toHtmlEscaped() + (is_container(l.kind) ? QString(" <span style='color:#888'>(%1)</span>").arg(count) : QString()), row);
    name->setTextFormat(Qt::RichText);
    if (active) {
        QFont f = name->font();
        f.setBold(true);
        name->setFont(f);
    }
    name->setToolTip(is_container(l.kind) ? QString("%1 layer%2").arg(kind_title(l.kind), active ? QString(" — new %1 go here").arg(kind_title(l.kind).toLower()) : QString(" — click to make new %1 go here").arg(kind_title(l.kind).toLower()))
                                          : kind_title(l.kind) + " layer");
    auto* opacity = new QSlider(Qt::Horizontal, row);
    opacity->setRange(0, 100);
    opacity->setValue(int(std::round(l.opacity * 100)));
    opacity->setMaximumWidth(56);
    opacity->setToolTip("Opacity");
    auto* lock = new QToolButton(row);
    lock->setText(l.locked ? "\U0001F512" : "\U0001F513");
    lock->setCheckable(true);
    lock->setChecked(l.locked);
    lock->setAutoRaise(true);
    lock->setToolTip("Lock (drawings on a locked layer cannot be moved or edited)");
    h->addWidget(eye);
    h->addWidget(icon);
    h->addWidget(name, 1);
    h->addWidget(opacity);
    h->addWidget(lock);
    auto* more = new QToolButton(row);
    more->setText("⋮");
    more->setAutoRaise(true);
    more->setPopupMode(QToolButton::InstantPopup);
    more->setStyleSheet("QToolButton::menu-indicator { image: none; }");
    auto* m = new QMenu(more);
    if (l.kind == chart::LayerKind::Indicator)
        m->addAction("Add indicator here…", [this, id = l.id] {
            IndicatorCatalogDialog d(w_->ctx(), this);
            if (d.exec() == QDialog::Accepted && !d.selected().isEmpty()) w_->add_indicator(d.selected(), {}, id);
        });
    if (l.kind == chart::LayerKind::Indicator) m->addAction("Add fill here…", [this, id = l.id] { w_->add_fill(id); });
    if (l.kind == chart::LayerKind::Trigger) m->addAction("Add trigger here…", [this, id = l.id] { w_->add_trigger(id); });
    if (l.kind == chart::LayerKind::Volume) m->addAction("Settings…", [this] { w_->edit_volume_settings(); });
    if (l.kind == chart::LayerKind::Trades)
        m->addAction("Settings…", [this] {  // the Trades button's menu
            QMenu menu(this);
            w_->fill_trades_menu(&menu);
            menu.exec(QCursor::pos());
        });
    m->addAction("Rename…", [this, id = l.id, n = l.name] {
        bool ok = false;
        const QString nn = QInputDialog::getText(this, "Rename layer", "Name", QLineEdit::Normal, n, &ok);
        if (!ok || nn.isEmpty()) return;
        w_->change([this, id, nn] {
            if (auto* x = w_->layer(id)) x->name = nn;
        });
    });
    m->addAction("Move up", [this, id = l.id] { w_->move_layer(id, +1); });
    m->addAction("Move down", [this, id = l.id] { w_->move_layer(id, -1); });
    if (!fixed_layer(l.kind)) {  // the Chart, Volume and Trades layers are hidden, never duplicated or deleted
        m->addAction("Duplicate", [this, id = l.id] { w_->duplicate_layer(id); });
        m->addSeparator();
        m->addAction("Delete", [this, id = l.id] { w_->remove_layer(id); });
    }
    more->setMenu(m);
    h->addWidget(more);
    connect(eye, &QCheckBox::toggled, this, [this, id = l.id](bool on) {
        w_->change([this, id, on] {
            if (auto* x = w_->layer(id)) x->visible = on;
        });
    });
    connect(opacity, &QSlider::sliderPressed, this, [this] { w_->push_undo(); });
    connect(opacity, &QSlider::valueChanged, this, [this, id = l.id](int v) {
        w_->change_live([this, id, v] {
            if (auto* x = w_->layer(id)) x->opacity = v / 100.0;
        });
    });
    connect(lock, &QToolButton::toggled, this, [this, id = l.id](bool on) {
        w_->change([this, id, on] {
            if (auto* x = w_->layer(id)) x->locked = on;
        });
    });
    if (is_container(l.kind)) on_click(row, [this, id = l.id] { QTimer::singleShot(0, w_, [w = w_, id] { w->set_active_layer(id); }); });
    return row;
}

QWidget* LayerManager::item_row(const chart::LayerState& l, const chart::LayerItem& it) {
    auto* row = new QWidget();
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(2);
    auto* eye = new QCheckBox(row);
    eye->setChecked(it.visible);
    eye->setToolTip("Display / hide");
    auto* icon = new QLabel(row);
    icon->setPixmap(layer_icon(it.icon.isEmpty() ? kind_icon(l.kind) : it.icon).pixmap(16, 16));
    const bool fill = it.is_fill();
    const QString summary = l.kind == chart::LayerKind::Indicator ? w_->input_summary(it) : QString();
    auto* name = new QLabel(it.name.toHtmlEscaped() + (summary.isEmpty() ? QString() : " " + summary.toHtmlEscaped()) +
                                (it.pane != 0 && !fill ? QString("  <span style='color:#888'>· own pane</span>") : QString()),
                            row);
    name->setTextFormat(Qt::RichText);
    name->setToolTip(fill ? "Fill between a centre and an outlier line: one colour where the outlier is above, another below"
                     : l.kind == chart::LayerKind::Indicator
                         ? "Indicator — " + it.script + "\nInputs are changed in Settings (⚙) without rebuilding the script"
                         : "Trigger");
    h->addWidget(eye);
    h->addWidget(icon);
    h->addWidget(name, 1);
    const bool ind = l.kind == chart::LayerKind::Indicator && !fill;
    if (ind) {
        auto* es = new QToolButton(row);
        es->setText("</>");
        es->setAutoRaise(true);
        es->setToolTip("Edit the C++ script implementing this indicator");
        connect(es, &QToolButton::clicked, this, [this, id = it.id] { w_->edit_item_script(id); });
        h->addWidget(es);
    }
    auto* gear = new QToolButton(row);
    gear->setText("⚙");
    gear->setAutoRaise(true);
    gear->setToolTip(fill ? "Fill settings: lines and colours" : ind ? "Settings: inputs, style, visibility" : "Edit the trigger rule");
    connect(gear, &QToolButton::clicked, this, [this, id = it.id] { w_->edit_item_settings(id); });
    h->addWidget(gear);
    auto* more = new QToolButton(row);
    more->setText("⋮");
    more->setAutoRaise(true);
    more->setPopupMode(QToolButton::InstantPopup);
    more->setStyleSheet("QToolButton::menu-indicator { image: none; }");
    auto* m = new QMenu(more);
    m->addAction("Settings…", [this, id = it.id] { w_->edit_item_settings(id); });
    m->addAction("Rename…", [this, id = it.id, n = it.name] {
        bool ok = false;
        const QString nn = QInputDialog::getText(this, "Rename", "Name", QLineEdit::Normal, n, &ok);
        if (!ok || nn.isEmpty()) return;
        w_->change([this, id, nn] {
            if (auto* i = w_->item(id)) i->name = nn;
        });
    });
    m->addMenu(move_menu(m, l.kind, l.id, [this, id = it.id](const QString& to) { w_->move_item_to_layer(id, to); }));
    if (ind) {
        if (it.pane == 0) m->addAction("Move to its own pane", [this, id = it.id] { w_->move_item_to_pane(id, true); });
        else m->addAction("Move to main pane", [this, id = it.id] { w_->move_item_to_pane(id, false); });
    }
    m->addAction("Duplicate", [this, id = it.id] { w_->duplicate_item(id); });
    m->addSeparator();
    m->addAction("Delete", [this, id = it.id] { w_->remove_item(id); });
    more->setMenu(m);
    h->addWidget(more);
    connect(eye, &QCheckBox::toggled, this, [this, id = it.id](bool on) {
        w_->change([this, id, on] {
            if (auto* i = w_->item(id)) i->visible = on;
        });
    });
    return row;
}

QWidget* LayerManager::drawing_row(const chart::LayerState& l, const chart::Drawing& d) {
    auto* row = new QWidget();
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(4);
    auto* swatch = new QLabel(row);
    QPixmap pm(12, 12);
    pm.fill(d.color);
    swatch->setPixmap(pm);
    auto* name = new QLabel(drawing_label(d) + (d.locked ? "  \U0001F512" : ""), row);
    name->setToolTip("Click to select it on the chart; double-click the drawing on the chart to edit it");
    h->addSpacing(18);
    h->addWidget(swatch);
    h->addWidget(name, 1);
    auto* more = new QToolButton(row);
    more->setText("⋮");
    more->setAutoRaise(true);
    more->setPopupMode(QToolButton::InstantPopup);
    more->setStyleSheet("QToolButton::menu-indicator { image: none; }");
    auto* m = new QMenu(more);
    m->addAction("Edit…", [this, uid = d.uid] { w_->edit_drawing(uid); });
    m->addMenu(move_menu(m, chart::LayerKind::Drawings, l.id, [this, uid = d.uid](const QString& to) { w_->move_drawing_to_layer(uid, to); }));
    m->addAction("Duplicate", [this, uid = d.uid] { w_->duplicate_drawing(uid); });
    m->addSeparator();
    m->addAction("Delete", [this, uid = d.uid] { w_->delete_drawing(uid); });
    more->setMenu(m);
    h->addWidget(more);
    on_click(row, [this, uid = d.uid] { w_->view()->select_drawing(uid); });
    return row;
}

void LayerManager::refresh() {
    tree_->clear();
    QVector<const chart::LayerState*> list;
    for (const auto& l : w_->layers()) list.push_back(&l);
    std::stable_sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->z > b->z; });  // top of list = top of z-order
    for (const auto* lp : list) {
        const chart::LayerState l = *lp;
        auto* item = new QTreeWidgetItem(tree_);
        tree_->setItemWidget(item, 0, layer_row(l));
        for (const auto& it : l.items) {
            auto* child = new QTreeWidgetItem(item);
            tree_->setItemWidget(child, 0, item_row(l, it));
        }
        if (l.kind == chart::LayerKind::Drawings)
            for (const auto& d : w_->drawings())
                if (d.layer == l.id) {
                    auto* child = new QTreeWidgetItem(item);
                    tree_->setItemWidget(child, 0, drawing_row(l, d));
                }
    }
    tree_->expandAll();
    set_dirty(w_->dirty());
}

// ================================================================ chart window
ChartWindow::ChartWindow(AppContext& ctx, const QString& id, QWidget* parent) : QWidget(parent), ctx_(ctx), id_(id) {
    tzdata_dir = base::Paths::tzdata_dir();
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    auto* bar = new QWidget(this);
    build_toolbar(bar);
    v->addWidget(bar);
    split_ = new QSplitter(Qt::Horizontal, this);
    view_ = new chart::ChartView(split_);
    layers_panel_ = new LayerManager(this, split_);
    split_->addWidget(view_);
    split_->addWidget(layers_panel_);
    split_->setStretchFactor(0, 1);
    layers_panel_->hide();
    v->addWidget(split_, 1);
    view_->installEventFilter(this);
    view_->set_study_lookup([this](const QString& item) { return study_view(item); });
    factory_setup();
    apply_layers(false);
    if (ctx_.user) {
        // Settings -> Charts: a new window's timeframe and toolbar (a restored window then sets its own).
        const ChartPrefs prefs = load_chart_prefs(*ctx_.user);
        iv_ = prefs.default_interval;
        interval_->blockSignals(true);
        interval_->setCurrentIndex(interval_->findData(int(iv_)));
        interval_->blockSignals(false);
        session_btn_->setEnabled(interval_intraday(iv_));
        apply_chart_prefs(prefs);
    }
    if (ctx_.hub)
        muted_sub_ = ctx_.hub->subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
            muted_names_ = names;
            const bool m = in_.valid() && names.contains(in_.symbol());
            if (m == muted_) return;
            muted_ = m;
            update_live_demand();
            if (series_open_) view_->set_series(shown(ctx_.history->snapshot(open_key_)), true);
            update_badges();
        });
    // The badge follows the market opening and closing.
    auto* market_clock = new QTimer(this);
    market_clock->setInterval(30000);
    connect(market_clock, &QTimer::timeout, this, &ChartWindow::update_badges);
    market_clock->start();
    repaint_.setSingleShot(true);
    repaint_.setInterval(33);  // charts repaint at most ~30 Hz (design §4.4)
    connect(&repaint_, &QTimer::timeout, this, [this] {
        if (series_open_) view_->set_series(shown(ctx_.history->snapshot(open_key_)), true);
        view_->invalidate();
        check_triggers();
    });
    // Trades (0016 C3): the account shared by every chart, the service's changes, and the Portfolio panel's rows for the
    // cards of open trades (their mark and unrealised P&L), at most once a second.
    if (ctx_.user) trades_account_ = ctx_.user->setting("chart_trades_account", QString()).toString();
    trades_refresh_.setSingleShot(true);
    trades_refresh_.setInterval(1000);
    connect(&trades_refresh_, &QTimer::timeout, this, [this] { rebuild_trades(true); });
    trades_clock_.setInterval(60000);
    connect(&trades_clock_, &QTimer::timeout, this, [this] {
        if (shown_in_workspace()) rebuild_trades(true);
    });
    if (ctx_.trade_history) connect(ctx_.trade_history, &trades::TradeHistoryService::changed, this, [this] { rebuild_trades(); });
    // Order lines (B5): rebuilt when the orders or the accounts change, once per burst.
    ask = [this](const QString& title, const QString& text) {
        return QMessageBox::question(this, title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    orders_refresh_.setSingleShot(true);
    orders_refresh_.setInterval(0);
    connect(&orders_refresh_, &QTimer::timeout, this, &ChartWindow::rebuild_orders);
    if (ctx_.orders) {
        auto later = [this] {
            if (!orders_refresh_.isActive()) orders_refresh_.start();
        };
        connect(ctx_.orders, &orders::OrderService::orders_changed, this, later);
        connect(ctx_.orders, &orders::OrderService::order_changed, this, later);
        connect(ctx_.orders, &orders::OrderService::accounts_changed, this, later);
        connect(ctx_.orders, &orders::OrderService::positions_changed, this, later);  // the bracket's flag
        // A cancel or a modify this chart asked for that the router refused later: said here, not only in the Orders panel.
        connect(ctx_.orders, &orders::OrderService::dispatch_failed, this, [this](const QString& ref, const QString& message) {
            if (ref == cancel_sent_ref_) status_->setText(QString("Not cancelled: ") + message);
            // The bracket placed from this chart, refused after "sent": once. Only a leg whose placement the router never took
            // (not dispatched) and that the refusal ended (Rejected, or Unknown when the wait ran out first): a refused cancel
            // or modify leaves its leg working, and is said as its own.
            const auto* placed = placed_refs_.contains(ref) ? ctx_.orders->order(ref) : nullptr;
            if (placed && !placed->dispatched &&
                (placed->state == market::OrderState::Rejected || placed->state == market::OrderState::Unknown)) {
                placed_refs_.clear();
                status_->setText(QString("Bracket refused by the broker: ") + message + " See the Orders panel.");
            }
            if (!modify_ref_.isEmpty() && (ref == modify_ref_ || ref == modify_new_ref_)) {
                modify_ref_.clear();
                modify_new_ref_.clear();
                status_->setText(QString("Not modified: ") + message);
            }
            // Flatten (B7): a cancel refused stops it, unless the broker cancels the whole group with one order (Alpaca),
            // where another order's cancel may already have taken this one: then it waits for the broker's word.
            if (!flatten_id_.isEmpty() && flatten_sent_.contains(ref)) {
                const auto* o = ctx_.orders->order(ref);
                const auto* r = o ? ctx_.orders->router(o->broker) : nullptr;
                if (r && r->capabilities().cancel_cancels_bracket) flatten_refused_ = message;
                else stop_flatten(QString("Flatten stopped: a cancel was refused (%1). Nothing was sold.").arg(message) + flatten_exits_note());
            }
        });
    }
    // The chip's default follows the Trades layer's account (D1): its list loads later, or the owner picks another.
    if (ctx_.trade_history)
        connect(ctx_.trade_history, &trades::TradeHistoryService::changed, this, [this] {
            if (!orders_refresh_.isActive()) orders_refresh_.start();
        });
    connect(view_, &chart::ChartView::order_cancel_requested, this, &ChartWindow::cancel_from_chart);
    // Bracket drafts (B6): the tool's click, a dragged draft line, and Esc.
    connect(view_, &chart::ChartView::bracket_tool_clicked, this, [this](double price) {
        bracket_btn_->setChecked(false);
        start_bracket(market::Side::Buy, price);
    });
    connect(view_, &chart::ChartView::order_drag_moved, this, [this](const QString& ref, double price) {
        if (ref.startsWith("draft:")) {
            if (bracket_ticket_) bracket_ticket_->set_line_price(ref, price);
        } else {
            order_dragged(ref, price);  // a working line (B7)
        }
    });
    connect(view_, &chart::ChartView::order_drag_finished, this, [this](const QString& ref) {
        if (!ref.startsWith("draft:")) order_drag_done(ref);
    });
    connect(view_, &chart::ChartView::order_clicked, this, &ChartWindow::order_line_clicked);
    connect(view_, &chart::ChartView::order_drag_cancelled, this, [this](const QString& ref) {
        if (!move_ref_.isEmpty() && ref == move_ref_) undo_move("Move undone. Nothing was sent.");
    });
    // Working orders (B7): Flatten's wait, and the close warning's tick (the notice appears 15 minutes before the close).
    clock = [] { return QDateTime::currentMSecsSinceEpoch(); };
    session_close = calendar_close(ctx_.calendar);
    flatten_deadline_.setSingleShot(true);
    connect(&flatten_deadline_, &QTimer::timeout, this, [this] {
        if (flatten_id_.isEmpty()) return;
        QStringList open, unknown;
        for (const auto& ref : ctx_.orders->bracket_orders(flatten_id_))
            if (const auto* o = ctx_.orders->order(ref); o && may_fill(*o))
                (o->state == market::OrderState::Unknown ? unknown : open)
                    << (o->request.bracket_role == market::BracketRole::Entry        ? "entry"
                        : o->request.bracket_role == market::BracketRole::TakeProfit ? "take profit"
                                                                                      : "stop loss");
        auto are = [](const QStringList& l) { return l.size() > 1 ? QString("are") : QString("is"); };
        auto them = [](const QStringList& l) { return l.size() > 1 ? QString("them") : QString("it"); };
        QString why = "Flatten stopped: ";
        if (!open.isEmpty()) why += QString("the %1 %2 still open at the broker. ").arg(open.join(" and "), are(open));
        if (!unknown.isEmpty()) why += QString("the %1 %2 Unknown. ").arg(unknown.join(" and "), are(unknown));
        if (open.isEmpty() && unknown.isEmpty())
            why += "the broker's positions don't include the bracket's last fill yet, so the close can't be sized. ";
        why += "Nothing was sold." + flatten_exits_note();
        if (!open.isEmpty()) why += QString(" Cancel %1 from the Orders panel, then try again.").arg(them(open));
        // Never "mark it resolved": a resolved Unknown exit leaves every safeguard but may still be live at the broker (B8).
        if (!unknown.isEmpty()) why += QString(" Check %1 again in the Orders panel, then try again.").arg(them(unknown));
        if (open.isEmpty() && unknown.isEmpty()) why += " Try again once the Portfolio shows the position.";
        if (!flatten_refused_.isEmpty()) why += " (" + flatten_refused_ + ")";
        stop_flatten(why);
    });
    close_clock_.setInterval(30000);
    connect(&close_clock_, &QTimer::timeout, this, [this] {
        if (!view_->order_overlay().lines.isEmpty() || card_) rebuild_orders();
    });
    close_clock_.start();
    connect(view_, &chart::ChartView::bracket_tool_changed, this, [this](bool on) {
        if (!on && bracket_btn_->isChecked()) bracket_btn_->setChecked(false);  // a drawing tool took over
    });
    connect(view_, &chart::ChartView::escape_pressed, this, [this] {
        // Esc does one thing: leaves the Bracket tool, else undoes a move not sent (B7), else discards the draft, else closes
        // the bracket's card.
        if (bracket_btn_->isChecked()) bracket_btn_->setChecked(false);
        else if (!move_ref_.isEmpty()) undo_move("Move undone. Nothing was sent.");
        else if (bracket_ticket_ && !bracket_ticket_->sending()) discard_bracket();
        else if (card_) {
            card_->deleteLater();
            card_ = nullptr;
        }
    });
    if (ctx_.portfolio) {
        auto open_cards = [this] {
            const auto& o = view_->trade_overlay();
            const bool open = std::any_of(o.trades.cbegin(), o.trades.cend(), [](const chart::OverlayTrade& t) { return t.open; });
            if (open && !trades_refresh_.isActive()) trades_refresh_.start();
        };
        connect(ctx_.portfolio, &portfolio::BrokerPortfolioService::positions_changed, this, open_cards);
        connect(ctx_.portfolio, &portfolio::BrokerPortfolioService::row_changed, this, open_cards);
    }
    connect(ctx_.history, &history::HistoryService::series_updated, this, &ChartWindow::on_series);
    connect(ctx_.history, &history::HistoryService::series_live, this, [this](const SeriesKey& k) {
        if (series_open_ && k == open_key_ && !repaint_.isActive()) repaint_.start();
    });
    connect(ctx_.history, &history::HistoryService::fetch_failed, this, [this](const SeriesKey& k, const QString& msg) {
        if (!series_open_ || !(k == open_key_)) return;
        status_->setText("⚠ " + msg);
        last_fetch_error_ = msg;
        update_empty_hint();
    });
    connect(ctx_.indicators, &indicators::IndicatorHost::outputs_changed, this, [this](const QString& uid) {
        if (uid.startsWith(id_ + ":") && !repaint_.isActive()) repaint_.start();
    });
    connect(ctx_.indicators, &indicators::IndicatorHost::status_changed, this, [this](const QString& uid) {
        if (uid.startsWith(id_ + ":")) view_->invalidate();
    });
    connect(view_, &chart::ChartView::needs_backfill, this, [this] {
        if (series_open_) ctx_.history->extend_back(open_key_);
    });
    connect(view_, &chart::ChartView::drawing_created, this, [this](chart::Drawing d) {
        if (d.tool == chart::DrawTool::Text) {
            bool ok = false;
            d.text = QInputDialog::getText(this, "Text note", "Text", QLineEdit::Normal, "Note", &ok);
            if (!ok) return;
        }
        change([this, &d] {
            d.layer = target_layer(chart::LayerKind::Drawings, d.layer);
            if (auto* l = layer(d.layer)) l->visible = true;  // a new drawing is never hidden on arrival
            view_->drawings().push_back(d);
        });
    });
    connect(view_, &chart::ChartView::drawing_modified, this, [this](const chart::Drawing& d, const chart::Drawing& before) {
        // The view has already moved the drawing; the undo point holds it as it was.
        auto& ds = view_->drawings();
        for (auto& x : ds)
            if (x.uid == d.uid) x = before;
        push_undo();
        for (auto& x : ds)
            if (x.uid == d.uid) x = d;
        set_dirty(true);
        view_->drawings_changed();
        if (layers_panel_->isVisible()) layers_panel_->refresh();
    });
    // Indicator legend: settings (gear, or double-click the legend or a plotted line), show/hide, remove.
    connect(view_, &chart::ChartView::item_settings_requested, this, [this](const QString& id) {
        QTimer::singleShot(0, this, [this, id] { edit_item_settings(id); });
    });
    connect(view_, &chart::ChartView::item_visibility_toggled, this, [this](const QString& id) {
        change([this, id] {
            if (auto* x = item(id)) x->visible = !x->visible;
        });
    });
    connect(view_, &chart::ChartView::item_remove_requested, this, [this](const QString& id) {
        QTimer::singleShot(0, this, [this, id] { remove_item(id); });  // undo brings it back
    });
    // Saved input values the script no longer declares are dropped from the item as well.
    connect(ctx_.indicators, &indicators::IndicatorHost::inputs_pruned, this, [this](const QString& uid, const QJsonObject& kept) {
        if (!uid.startsWith(id_ + ":")) return;
        if (auto* x = item(uid.mid(id_.size() + 1))) {
            x->inputs = kept;
            apply_layers(false);
        }
    });
    connect(view_, &chart::ChartView::drawing_deleted, this, &ChartWindow::delete_drawing);
    connect(view_, &chart::ChartView::drawing_edit_requested, this, &ChartWindow::edit_drawing);
    connect(view_, &chart::ChartView::context_menu, this, &ChartWindow::context_menu);
    connect(view_, &chart::ChartView::view_changed, this, &ChartWindow::state_changed);
    auto* g = new QShortcut(QKeySequence("Ctrl+G"), this);
    connect(g, &QShortcut::activated, this, [this] {
        QDialog d(this);
        d.setWindowTitle("Go to date");
        auto* f = new QFormLayout(&d);
        auto* dt = new QDateTimeEdit(QDateTime::currentDateTime().addDays(-30), &d);
        dt->setCalendarPopup(true);
        f->addRow("Date", dt);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
        f->addRow(bb);
        connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
        if (d.exec() == QDialog::Accepted) go_to_time(dt->dateTime().toMSecsSinceEpoch());
    });
    auto* uz = new QShortcut(QKeySequence::Undo, this);
    connect(uz, &QShortcut::activated, this, &ChartWindow::undo);
    auto* ry = new QShortcut(QKeySequence("Ctrl+Y"), this);
    connect(ry, &QShortcut::activated, this, &ChartWindow::redo);
}

ChartWindow::~ChartWindow() {
    detach_studies();
    close_series();
}

bool ChartWindow::eventFilter(QObject* o, QEvent* e) {
    if (o == view_ && e->type() == QEvent::FocusIn) Q_EMIT focused(this);
    return QWidget::eventFilter(o, e);
}

void ChartWindow::build_toolbar(QWidget* bar) {
    auto* h = new FlowLayout(bar, 2);
    h->setContentsMargins(4, 2, 4, 2);
    link_btn_ = new LinkButton(bar);
    connect(link_btn_, &LinkButton::group_chosen, this, [this](int g) { set_link_group(g); });
    h->addWidget(link_btn_);
    symbol_ = new QLineEdit(bar);
    symbol_->setPlaceholderText("Symbol");
    symbol_->setMaximumWidth(150);
    symbol_->setToolTip("Type a symbol (e.g. AAPL) and press Enter, or click \U0001F50D to search");
    h->addWidget(symbol_);
    search_btn_ = tbtn("\U0001F50D", "Search symbols", bar);
    h->addWidget(search_btn_);
    interval_ = new QComboBox(bar);
    for (auto iv : all_intervals()) interval_->addItem(interval_name(iv), int(iv));
    interval_->setCurrentIndex(int(Interval::D1));
    h->addWidget(interval_);
    type_btn_ = tbtn("Candles", "Chart type", bar);
    auto* tm = new QMenu(type_btn_);
    for (auto t : chart::all_chart_types())
        tm->addAction(chart::chart_type_name(t), [this, t] { set_chart_type(t); });
    type_btn_->setMenu(tm);
    type_btn_->setPopupMode(QToolButton::InstantPopup);
    h->addWidget(type_btn_);
    auto* cfg = tbtn("⚙", "Chart settings (type options, colours, session)", bar);
    h->addWidget(cfg);
    session_btn_ = tbtn("RTH", "Session: Regular or Extended (intraday)", bar, true);
    h->addWidget(session_btn_);
    live_btn_ = tbtn("Live", "Live: stream where a line is free, else snapshots. Click to switch live updates off for this "
                             "window (frees its demand). See View > Live symbols.", bar, true);
    live_btn_->setChecked(true);
    connect(live_btn_, &QToolButton::toggled, this, [this](bool on) { set_live(on); });
    h->addWidget(live_btn_);
    ind_btn_ = tbtn("ƒx Indicators", "Add an indicator to the selected indicator layer", bar);
    h->addWidget(ind_btn_);
    draw_btn_ = tbtn("✎", "Drawing tools (new drawings go on the selected drawings layer)", bar);
    auto* dm = new QMenu(draw_btn_);
    // Filled when shown, so the magnet tick follows the chart (the right-click menu has the same entries).
    connect(dm, &QMenu::aboutToShow, this, [this, dm] {
        dm->clear();
        fill_drawing_menu(dm);
    });
    draw_btn_->setMenu(dm);
    draw_btn_->setPopupMode(QToolButton::InstantPopup);
    h->addWidget(draw_btn_);
    trades_btn_ = tbtn(QString::fromUtf8("⇅ Trades · All"), "Your trades on this chart: which ones, the account (shared by every chart), lines and text", bar);
    auto* trm = new QMenu(trades_btn_);
    connect(trm, &QMenu::aboutToShow, this, [this, trm] {  // filled when shown: it follows the layer and the account
        trm->clear();
        fill_trades_menu(trm);
    });
    trades_btn_->setMenu(trm);
    trades_btn_->setPopupMode(QToolButton::InstantPopup);
    h->addWidget(trades_btn_);
    // The trading account chip (B5): whose orders the lines show. Hidden without an order service.
    orders_btn_ = tbtn("Orders", "The trading account whose orders this chart draws", bar);
    orders_btn_->setObjectName("orders_account_chip");
    auto* om = new QMenu(orders_btn_);
    connect(om, &QMenu::aboutToShow, this, [this, om] {
        om->clear();
        fill_orders_menu(om);
    });
    orders_btn_->setMenu(om);
    orders_btn_->setPopupMode(QToolButton::InstantPopup);
    orders_btn_->setVisible(ctx_.orders != nullptr);
    h->addWidget(orders_btn_);
    // The Bracket tool (B6): a ghost entry follows the pointer; a click drops it and opens the draft ticket.
    bracket_btn_ = tbtn("Bracket", "Place a bracket order: click the chart at the entry price (Esc leaves)", bar, true);
    bracket_btn_->setObjectName("bracket_tool_button");
    bracket_btn_->setVisible(false);
    connect(bracket_btn_, &QToolButton::toggled, this, [this](bool on) { view_->set_bracket_tool(on && bracket_allowed()); });
    h->addWidget(bracket_btn_);
    layers_btn_ = tbtn("☰ Layers", "Layer manager", bar, true);
    h->addWidget(layers_btn_);
    status_ = new QLabel(bar);
    status_->setStyleSheet("color: #888; padding-left: 6px;");
    h->addWidget(status_);
    connect(symbol_, &QLineEdit::returnPressed, this, [this] {
        const QString s = symbol_->text().trimmed();
        if (s.isEmpty()) return;
        if (auto in = ctx_.master->resolve(s)) {
            if (set_instrument(*in)) Q_EMIT symbol_chosen(link_, in_);  // an option arrives as its underlying
        } else {
            choose_symbol();
        }
    });
    connect(search_btn_, &QToolButton::clicked, this, &ChartWindow::choose_symbol);
    connect(interval_, &QComboBox::currentIndexChanged, this, [this](int i) {
        const Interval iv = Interval(interval_->itemData(i).toInt());
        if (iv == iv_) return;
        set_interval(iv);
        Q_EMIT interval_chosen(link_, iv);
    });
    connect(cfg, &QToolButton::clicked, this, &ChartWindow::chart_settings);
    connect(session_btn_, &QToolButton::toggled, this, [this](bool ext) {
        session_ = ext ? SessionMode::Extended : SessionMode::Regular;
        session_btn_->setText(ext ? "ETH" : "RTH");
        view_->auto_scale_all();  // extended-hours prices can fall outside a range set on regular hours
        close_series(true);
        open_series();
        attach_studies();
        Q_EMIT state_changed();
    });
    connect(ind_btn_, &QToolButton::clicked, this, [this] {
        IndicatorCatalogDialog d(ctx_, this);
        if (d.exec() == QDialog::Accepted && !d.selected().isEmpty()) add_indicator(d.selected());
    });
    connect(layers_btn_, &QToolButton::toggled, this, [this](bool on) {
        layers_panel_->setVisible(on);
        if (on) layers_panel_->refresh();
    });
    set_link_group(0);
}

void ChartWindow::fill_drawing_menu(QMenu* dm) {
    for (int i = 1; i <= int(chart::DrawTool::Measure); ++i) {
        const auto t = chart::DrawTool(i);
        dm->addAction(chart::draw_tool_name(t), this, [this, t] {
            const QString lid = active_layer(chart::LayerKind::Drawings);
            if (const auto* l = layer(lid); l && l->locked) {
                QMessageBox::information(this, "Drawings", "The drawings layer '" + l->name + "' is locked. Unlock it, or click another drawings layer in the layer manager.");
                return;
            }
            view_->set_tool(t);
        });
    }
    dm->addSeparator();
    auto* magnet = dm->addAction("Magnet (snap to OHLC; Shift toggles)");
    magnet->setCheckable(true);
    magnet->setChecked(view_->magnet());
    connect(magnet, &QAction::toggled, this, [this](bool on) { view_->set_magnet(on); });
}

QToolButton* ChartWindow::toolbar_button(const QString& key) const {
    const QHash<QString, QToolButton*> buttons = {{"search", search_btn_}, {"type", type_btn_},     {"session", session_btn_},
                                                  {"live", live_btn_},     {"indicators", ind_btn_}, {"drawing", draw_btn_},
                                                  {"trades", trades_btn_}, {"layers", layers_btn_}};
    return buttons.value(key, nullptr);
}

void ChartWindow::apply_chart_prefs(const ChartPrefs& p) {
    for (const auto& b : chart_toolbar_buttons())
        if (auto* w = toolbar_button(b.key)) w->setVisible(p.button_shown(b.key));
    show_name_ = p.show_name;
    session_button_shown_ = p.button_shown("session");
    view_->set_show_outside_hours(p.show_outside_hours);
    if (in_.valid() && series_open_) {
        auto snap = ctx_.history->snapshot(open_key_);
        view_->set_header(header_title(), in_.currency, iv_, snap && last_real(snap->bars) ? auto_decimals(last_real(snap->bars)->c) : 2);
    }
    update_badges();
}

QString ChartWindow::header_title() const {
    return show_name_ && !in_.name.isEmpty() ? in_.display_name() + "  " + in_.name : in_.display_name();
}

QString ChartWindow::title() const {
    if (!in_.valid()) return "Chart";
    return in_.symbol() + " - " + interval_name(iv_);  // e.g. "ISPE.L - 1m"; also the dock tab's text
}


void ChartWindow::set_chart_type(chart::ChartType t) {
    auto c = view_->config();
    if (c.type == t) return;
    c.type = t;
    view_->set_config(c);
    type_btn_->setText(chart::chart_type_name(t));
    update_badges();
    attach_studies();  // Renko/Kagi studies compute on the same bricks as the chart
    set_dirty(true);
    rebuild_orders();  // no brackets on Renko or Kagi (B6)
}

void ChartWindow::set_link_group(int g) {
    link_ = std::clamp(g, 0, kLinkGroups - 1);
    link_btn_->set_group(link_);
    Q_EMIT state_changed();
}

SeriesKey ChartWindow::key() const {
    return SeriesKey{in_.id, iv_, interval_intraday(iv_) ? session_ : SessionMode::Regular};
}

void ChartWindow::close_series(bool keep_quote) {
    if (series_open_) ctx_.history->close(open_key_);
    series_open_ = false;
    quote_sub_.reset();
    if (!keep_quote) quote_hold_.release();  // else open_series takes a new hold before this one goes
    view_->set_previous_close({}, kNaN);
    view_->set_extended_price({});
}

void ChartWindow::apply_quote(const hub::QuoteSnapshot& q) {
    const QDate session = q.time > 0 && ctx_.calendar ? ctx_.calendar->trading_date(in_.exchange, q.time) : QDate();
    view_->set_previous_close(session, q.previous_close);
    chart::ExtendedPrice e;
    if (ctx_.calendar && std::isfinite(q.last) && q.time > 0) {
        // By the time of the last trade, not the clock: Friday's after-hours price stays until Monday's first trade.
        const auto phase = ctx_.calendar->session_phase(in_.exchange, q.time);
        if (phase == market::SessionPhase::PreMarket || phase == market::SessionPhase::AfterHours) {
            e.phase = phase == market::SessionPhase::PreMarket ? chart::ExtendedPhase::Pre : chart::ExtendedPhase::Post;
            e.price = q.last;
            e.time = q.time;
            e.on_chart = interval_intraday(iv_) && session_ == SessionMode::Extended;
        }
    }
    view_->set_extended_price(e);
}

void ChartWindow::update_empty_hint() {
    // Why an empty chart is empty, in the order the causes are checked.
    QString hint;
    if (in_.valid() && ctx_.demo && !in_.synthetic)
        hint = "Demo mode has data for the demo symbols only (DEMO1, DEMO2, DEMOETF). Real prices come from "
               "Interactive Brokers or Alpaca, which later versions connect.";
    else if (in_.valid() && !ctx_.demo && !(ctx_.history && ctx_.history->provider()))
        hint = "No data provider is connected, so only prices already in the cache are shown.";
    else if (!last_fetch_error_.isEmpty())
        hint = "Prices could not be loaded: " + last_fetch_error_;
    view_->set_empty_hint(hint);
}

void ChartWindow::open_series() {
    if (!in_.valid()) return;
    if (defer_load_) {
        load_pending_ = true;
        Q_EMIT title_changed(title());
        return;
    }
    last_fetch_error_.clear();
    update_empty_hint();
    open_key_ = key();
    series_open_ = true;
    muted_ = muted_names_.contains(in_.symbol());
    auto snap = ctx_.history->open(open_key_);
    view_->set_series(shown(snap), false);
    view_->set_header(header_title(), in_.currency, iv_,
                      snap && last_real(snap->bars) ? auto_decimals(last_real(snap->bars)->c) : 2);
    view_->set_drawings_read_only(false, {});
    view_->set_price_converter(nullptr);
    // The legend's day's change: trading dates from the market calendar, and the quote's previous close (what the
    // watchlist's Chg % uses) for the session of its latest price.
    if (ctx_.calendar)
        view_->set_trading_date([cal = ctx_.calendar, ex = in_.exchange](Millis t) { return cal->trading_date(ex, t); });
    else
        view_->set_trading_date(nullptr);
    view_->set_previous_close({}, kNaN);
    view_->set_extended_price({});
    if (ctx_.hub && ctx_.quotes) {
        quote_hold_ = ctx_.quotes->hold(in_);
        quote_sub_ = ctx_.hub->subscribe(hub::SnapshotTopic{in_.id}, this, [this](const hub::QuoteSnapshot& q) { apply_quote(q); },
                                         hub::Throttle::latest(250));
        // A quote already held (another window's, or this one's before RTH/ETH or the interval changed) shows at once.
        if (const auto q = ctx_.quotes->snapshot(in_.id)) apply_quote(*q);
    }
    setProperty("swaLiveUser", "Chart: " + title());  // named in the Live symbols panel
    update_live_demand();
    feed_sub_ = ctx_.hub->subscribe(hub::FeedStatusTopic{in_.id}, this, [this](const hub::FeedStatus& f) {
        feed_state_ = f.state == "live" ? QString("Live") : f.state == "snapshot" ? QString("Snapshots")
                      : f.state == "demo" ? QString("Demo feed") : f.state == "off" ? QString() : f.state;
        update_badges();
    });
    update_badges();
    Q_EMIT title_changed(title());
}

void ChartWindow::set_workspace(QWidget* workspace) {
    workspace_ = workspace;
    update_live_demand();
    update_trades_lease();
}

bool ChartWindow::shown_in_workspace() const {
    // Qt walks up from this window and stops below the workspace: hiding the workspace itself (the Trade history view)
    // leaves the answer unchanged, a hidden tab or a closed window doesn't, and a floating window counts while it is shown.
    return workspace_ ? isVisibleTo(workspace_) && window()->isVisible() : isVisible();
}

void ChartWindow::update_live_demand() {
    if (!ctx_.hub || !in_.valid() || !live_effective() || !shown_in_workspace()) {
        live_demand_.reset();  // off, switched off in Live symbols, or hidden: no demand
        demand_key_ = {0, 0};
        return;
    }
    // Chart windows have priority Chart (design §5.3); intraday charts also want finished minute bars.
    const int channels = hub::TradesChannel | hub::SessionBarChannel | (interval_intraday(iv_) ? hub::FinalBarsChannel : 0) |
                         (orders_need_quotes_ ? hub::QuotesChannel : 0);
    // An unchanged demand keeps its subscription, so showing and hiding the Trade history view doesn't drop and re-add it.
    if (live_demand_.active() && demand_key_ == qMakePair(in_.id, channels)) return;
    live_demand_ = ctx_.hub->subscribe(hub::TradeTopic{in_.id}, this, [](const hub::TradeEvent&) {}, hub::Throttle::latest(1000),
                                       hub::ChartDemand, channels);
    demand_key_ = qMakePair(in_.id, channels);
}

void ChartWindow::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    defer_load_ = false;
    if (load_pending_) {
        load_pending_ = false;
        open_series();
        attach_studies();
    }
    update_live_demand();
    update_trades_lease();
    rebuild_trades();
}

void ChartWindow::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    update_live_demand();
    update_trades_lease();
}

void ChartWindow::retry_gap(Millis from, Millis to) {
    if (!in_.valid()) return;
    qInfo().noquote() << "Chart" << in_.symbol() << "- fetching the gap again from"
                      << QDateTime::fromMSecsSinceEpoch(from, QTimeZone::UTC).toString("dd MMM HH:mm") << "UTC";
    ctx_.history->reconcile(in_.id, from, std::min(to, QDateTime::currentMSecsSinceEpoch()));
}

void ChartWindow::set_live(bool on) {
    if (on == live_on_) return;
    live_on_ = on;
    live_btn_->blockSignals(true);
    live_btn_->setChecked(on);
    live_btn_->setText(on ? "Live" : "Live off");
    live_btn_->blockSignals(false);
    update_live_demand();
    if (series_open_) view_->set_series(shown(ctx_.history->snapshot(open_key_)), true);
    update_badges();
    Q_EMIT state_changed();
}

void ChartWindow::update_badges() {
    QStringList b;
    if (in_.synthetic) b << "DEMO DATA (synthetic)";
    // The market state comes first: a live stream slot says nothing about whether anything trades.
    const bool closed = in_.valid() && !in_.synthetic && ctx_.calendar &&
                        !ctx_.calendar->is_open(in_.exchange, QDateTime::currentMSecsSinceEpoch(), session_).value_or(true);
    if (closed) b << "Market closed";
    else if (!live_on_) b << "Live off";
    else if (muted_) b << "Live off (Live symbols)";
    else if (!feed_state_.isEmpty()) b << feed_state_;
    const auto t = view_->config().type;
    if (t == chart::ChartType::HeikinAshi || t == chart::ChartType::Renko || t == chart::ChartType::Kagi)
        b << chart::chart_type_name(t) + ": synthetic" + (t == chart::ChartType::Renko ? QString(" (box %1)").arg(format_price(view_->renko_box(), -1)) : QString());
    // Extended hours with the RTH/ETH button hidden: said on the chart, never invisible.
    if (session_ == SessionMode::Extended && !session_button_shown_ && interval_intraday(iv_)) b << "ETH";
    view_->set_badges(b);
    status_->setText(in_.valid() && show_name_ ? in_.name : QString());
    symbol_->setToolTip((in_.valid() && !in_.name.isEmpty() ? in_.name + "\n" : QString()) +
                        "Type a symbol (e.g. AAPL) and press Enter, or click \U0001F50D to search");
}

bool ChartWindow::confirm_discard(const Instrument& next) {
    if (!dirty_ || !in_.valid()) return true;
    // Only ask when switching would lose something: the next symbol (or the default) has a saved
    // setup that replaces these layers, or this window has drawings (never carried to another symbol).
    const bool replaced = ctx_.user->layout_template(next.symbol()) || ctx_.user->layout_template(QString());
    if (!replaced && view_->drawings().isEmpty()) return true;
    QMessageBox box(QMessageBox::Question, "Unsaved setup",
                    QString("This window has unsaved changes to its %1 setup.\n\nSave them as the %1 setup before switching to %2?")
                        .arg(in_.symbol(), next.symbol()),
                    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
    box.setDefaultButton(QMessageBox::Save);
    const int r = box.exec();
    if (r == QMessageBox::Cancel) return false;
    if (r == QMessageBox::Save) save_symbol_setup();
    return true;
}

bool ChartWindow::set_instrument(const Instrument& sent, bool load_setup) {
    // Charts don't open option contracts (deferred): an option is shown as its underlying.
    Instrument in = sent;
    if (in.is_option()) {
        std::optional<Instrument> u = in.underlying ? ctx_.master->by_id(in.underlying) : std::nullopt;
        // Else the stock its root names by the shared rule (0016 C2): DEMO1's options under DEMO1, SPXW's under SPX.
        if (!u && !in.option_root.isEmpty()) u = ctx_.master->resolve(ctx_.master->underlying_of_root(in.option_root));
        if (!u) return false;
        in = *u;
    }
    if (in.id == in_.id && (series_open_ || load_pending_)) return true;  // already showing it (or loading when shown)
    if (load_setup && !confirm_discard(in)) {
        symbol_->setText(in_.symbol());
        return false;
    }
    close_series();
    if (load_setup) detach_studies();
    // A price range set by hand belongs to the old symbol: the new one is scaled to its own prices.
    // Only a restored window opening the symbol its view was saved with keeps it; a restored window
    // without a symbol (or whose symbol did not resolve) rescales for whatever it is sent.
    if (in.id != view_for_) view_->auto_scale_all();
    view_for_ = 0;
    in_ = in;
    symbol_->setText(in.symbol());
    trigger_seen_.clear();
    if (load_setup) load_setup_for(in);
    else apply_layers(false);
    open_series();
    attach_studies();
    rebuild_trades();
    rebuild_orders();
    Q_EMIT state_changed();
    return true;
}

void ChartWindow::set_interval(Interval iv) {
    if (iv == iv_ && (series_open_ || load_pending_)) return;
    // A price range set by hand fits the old interval's bars (a 1-minute range clips daily bars).
    if (iv != iv_) view_->auto_scale_all();
    iv_ = iv;
    interval_->blockSignals(true);
    interval_->setCurrentIndex(interval_->findData(int(iv)));
    interval_->blockSignals(false);
    session_btn_->setEnabled(interval_intraday(iv));
    close_series(true);
    open_series();
    attach_studies();
    view_->drawings_changed();
    rebuild_trades();  // intraday fills at their times, daily ones at noon (D16)
    Q_EMIT state_changed();
}

void ChartWindow::go_to_time(Millis t) { view_->go_to_time(t); }

void ChartWindow::set_theme(const chart::Theme& t) { view_->set_theme(t); }

void ChartWindow::on_series(const SeriesKey& k, bool revised) {
    if (!series_open_ || !(k == open_key_)) return;
    auto snap = ctx_.history->snapshot(k);
    view_->set_series(shown(snap), true);
    if (!last_fetch_error_.isEmpty() && snap && last_real(snap->bars)) {  // loaded after all (e.g. the provider connected)
        last_fetch_error_.clear();
        update_empty_hint();
        update_badges();  // puts the status line back
    }
    if (snap && !snap->bars.isEmpty())
    {
        view_->set_header(header_title(), in_.currency, iv_, auto_decimals(last_real(snap->bars) ? last_real(snap->bars)->c : 1.0));
        if (view_->price_decimals() != orders_decimals_) rebuild_orders();  // the lines' prices are written in them
    }
    if (revised) status_->setText("revised data received — indicators replayed");
    if (view_->config().type == chart::ChartType::Renko) attach_studies();  // keep the study bricks equal to the chart's
    check_triggers();
}

// ---------------------------------------------------------------- layer model
const QVector<chart::Drawing>& ChartWindow::drawings() const { return view_->drawings(); }

chart::LayerState* ChartWindow::layer(const QString& layer_id) {
    if (layer_id.isEmpty()) return nullptr;
    for (auto& l : model_)
        if (l.id == layer_id) return &l;
    return nullptr;
}

chart::LayerItem* ChartWindow::item(const QString& item_id, chart::LayerState** owner) {
    for (auto& l : model_)
        for (auto& i : l.items)
            if (i.id == item_id) {
                if (owner) *owner = &l;
                return &i;
            }
    return nullptr;
}

int ChartWindow::next_z(chart::LayerKind kind) const {
    const int base = kind == chart::LayerKind::Indicator ? 10 : kind == chart::LayerKind::Trigger ? 50 : kind == chart::LayerKind::Trades ? 110 : 100;
    int z = base;
    for (const auto& l : model_)
        if (l.kind == kind) z = std::max(z, l.z + 1);
    return z;
}

void ChartWindow::set_active_layer(const QString& layer_id) {
    const auto* l = layer(layer_id);
    if (!l || !is_container(l->kind)) return;
    active_[int(l->kind)] = layer_id;
    view_->set_drawing_target(active_layer(chart::LayerKind::Drawings));
    if (layers_panel_->isVisible()) layers_panel_->refresh();
    Q_EMIT state_changed();
}

QString ChartWindow::target_layer(chart::LayerKind kind, const QString& requested) {
    if (const auto* l = layer(requested); l && l->kind == kind) return requested;
    if (const auto* l = layer(active_layer(kind)); l && l->kind == kind) return l->id;
    for (const auto& l : model_)
        if (l.kind == kind) {
            active_[int(kind)] = l.id;
            return l.id;
        }
    return add_layer(kind);  // first indicator/trigger/drawing creates its layer
}

QString ChartWindow::add_layer(chart::LayerKind kind, const QString& name) {
    chart::LayerState l;
    l.id = chart::new_uid("lyr");
    l.kind = kind;
    l.name = name.isEmpty() ? kind_title(kind) : name;
    l.icon = kind_icon(kind);
    l.z = next_z(kind);
    model_.push_back(l);
    active_[int(kind)] = l.id;
    return l.id;
}

void ChartWindow::add_layer_interactive(chart::LayerKind kind) {
    const QString suggestion = kind == chart::LayerKind::Drawings ? "Support levels" : kind == chart::LayerKind::Trigger ? "Alerts" : "Trend";
    bool ok = false;
    const QString name = QInputDialog::getText(this, kind_title(kind) + " layer", "Name", QLineEdit::Normal, suggestion, &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    change([this, kind, name] { add_layer(kind, name.trimmed()); });
}

void ChartWindow::push_undo() {
    undo_.push_back(layers_json(true));
    if (undo_.size() > 50) undo_.removeFirst();
    redo_.clear();
}

void ChartWindow::change(const std::function<void()>& f, bool reattach) {
    push_undo();
    f();
    apply_layers(reattach);
    set_dirty(true);
}

void ChartWindow::change_live(const std::function<void()>& f) {
    f();
    apply_layers(false, false);  // the layer manager is being dragged; do not rebuild it
    set_dirty(true);
}

void ChartWindow::set_dirty(bool d) {
    dirty_ = d;
    layers_panel_->set_dirty(d);
    Q_EMIT state_changed();
}

void ChartWindow::apply_layers(bool reattach, bool refresh_panel) {
    // Flatten the layers for the view: each indicator or trigger becomes one render entry that takes
    // its layer's visibility, z-order, opacity and lock. Everything shares the window's axes.
    QVector<chart::LayerState> r;
    for (const auto& l : model_) {
        if (holds_items(l.kind)) {
            for (int k = 0; k < l.items.size(); ++k) {
                const auto& it = l.items[k];
                chart::LayerState e;
                e.id = it.id;
                e.kind = l.kind;
                e.name = it.name;
                e.icon = it.icon;
                e.visible = l.visible && it.visible;
                e.z = l.z * 64 + k;
                e.opacity = l.opacity;
                e.locked = l.locked;
                e.pane = it.pane;
                if (it.is_fill()) {  // a fill lives in its centre line's pane
                    if (const auto* c = item(it.config["fill"].toObject()["centre"].toObject()["item"].toString())) e.pane = c->pane;
                }
                e.style = it.style;
                e.inputs = it.inputs;
                e.script = it.script;
                e.config = it.config;
                r.push_back(e);
            }
        } else {
            chart::LayerState e = l;
            e.items.clear();
            e.z = l.z * 64;
            r.push_back(e);
        }
    }
    // Keep the drawing target valid (it may have been deleted).
    for (auto kind : {chart::LayerKind::Indicator, chart::LayerKind::Trigger, chart::LayerKind::Drawings}) {
        const auto* a = layer(active_layer(kind));
        if (!a || a->kind != kind) {
            active_.remove(int(kind));
            for (const auto& l : model_)
                if (l.kind == kind) {
                    active_[int(kind)] = l.id;
                    break;
                }
        }
    }
    view_->layers() = r;
    view_->set_drawing_target(active_layer(chart::LayerKind::Drawings));
    view_->layers_changed();
    view_->drawings_changed();
    if (refresh_panel && layers_panel_->isVisible()) layers_panel_->refresh();
    if (reattach) attach_studies();
    update_trades_lease();
    rebuild_trades();  // a change of the Trades layer's config (opacity, z and visibility need none: the view applies them)
    update_trades_button();
    Q_EMIT state_changed();
}

QJsonArray ChartWindow::layers_json(bool with_drawings) const {
    QJsonArray a;
    for (const auto& l : model_) {
        QJsonObject o = l.to_json();
        if (l.kind == chart::LayerKind::Drawings) {
            QJsonArray ds;
            if (with_drawings)
                for (const auto& d : view_->drawings())
                    if (d.layer == l.id) ds.append(d.to_json());
            o["drawings"] = ds;
        }
        a.append(o);
    }
    return a;
}

void ChartWindow::load_layers_json(const QJsonArray& a) {
    model_.clear();
    auto& ds = view_->drawings();
    ds.clear();
    for (const auto& v : a) {
        const QJsonObject o = v.toObject();
        auto l = chart::LayerState::from_json(o);
        if (l.id.isEmpty()) l.id = chart::new_uid("lyr");
        if (holds_items(l.kind) && !o.contains("items") && (o.contains("script") || o.contains("config"))) {
            // Earlier format: one indicator or trigger per layer. It becomes a layer holding that item
            // (the item keeps the old id, so trigger rules that refer to it still work).
            auto it = chart::LayerItem::from_json(QJsonObject{{"id", l.id},
                                                              {"name", l.name},
                                                              {"icon", l.icon},
                                                              {"pane", o["pane"].toInt()},
                                                              {"script", o["script"]},
                                                              {"inputs", o["inputs"]},
                                                              {"style", o["style"]},
                                                              {"config", o["config"]}});
            l.id = chart::new_uid("lyr");
            l.pane = 0;
            l.style = {};
            l.config = {};  // the item's, not the layer's
            l.items = {it};
        }
        if (l.kind == chart::LayerKind::Drawings)
            for (const auto& dv : o["drawings"].toArray()) {
                auto d = chart::Drawing::from_json(dv.toObject());
                d.layer = l.id;
                ds.push_back(d);
            }
        model_.push_back(l);
    }
    bool has_chart = false;
    for (const auto& l : model_) has_chart |= l.kind == chart::LayerKind::Chart;
    if (!has_chart) {
        chart::LayerState c;
        c.id = "chart";
        c.kind = chart::LayerKind::Chart;
        c.name = "Chart";
        c.icon = "chart";
        model_.prepend(c);
    }
    // Exactly one Trades layer (0016 O5): layers saved before it existed get it, shown and with the defaults.
    bool has_trades = false;
    for (int i = 0; i < model_.size(); ++i) {
        if (model_[i].kind != chart::LayerKind::Trades) continue;
        if (has_trades) model_.removeAt(i--);
        has_trades = true;
    }
    if (!has_trades) model_.push_back(default_trades_layer(layer("trades") ? chart::new_uid("lyr") : QString("trades")));
}

void ChartWindow::factory_setup() {
    model_.clear();
    view_->drawings().clear();
    active_.clear();
    chart::LayerState chart_layer;
    chart_layer.id = "chart";
    chart_layer.kind = chart::LayerKind::Chart;
    chart_layer.name = "Chart";
    chart_layer.icon = "chart";
    model_.push_back(chart_layer);
    chart::LayerState vol;
    vol.id = "volume";
    vol.kind = chart::LayerKind::Volume;
    vol.name = "Volume";
    vol.icon = "volume";
    vol.z = -10;
    vol.style = QJsonObject{{"height", 0.2}, {"show_ma", true}, {"ma", 20}};
    model_.push_back(vol);
    chart::LayerState dr;
    dr.id = "drawings";
    dr.kind = chart::LayerKind::Drawings;
    dr.name = "Drawings";
    dr.icon = "drawings";
    dr.z = 100;
    model_.push_back(dr);
    active_[int(chart::LayerKind::Drawings)] = dr.id;
    model_.push_back(default_trades_layer());
}

QJsonObject ChartWindow::setup(bool with_drawings) const {
    QJsonObject active;
    for (auto it = active_.begin(); it != active_.end(); ++it) active[chart::layer_kind_name(chart::LayerKind(it.key()))] = it.value();
    return QJsonObject{{"schema", "swa_setup_v1"}, {"chart", view_->config().to_json()}, {"layers", layers_json(with_drawings)}, {"active", active}};
}

void ChartWindow::apply_setup(const QJsonObject& s) {
    detach_studies();
    if (s.contains("chart")) {
        view_->set_config(chart::ChartConfig::from_json(s["chart"].toObject()));
        type_btn_->setText(chart::chart_type_name(view_->config().type));
    }
    load_layers_json(s["layers"].toArray());
    active_.clear();
    const auto act = s["active"].toObject();
    for (auto it = act.begin(); it != act.end(); ++it)
        if (const auto* l = layer(it.value().toString())) active_[int(l->kind)] = l->id;
    apply_layers(false);
    update_badges();
}

void ChartWindow::load_setup_for(const Instrument& in) {
    if (auto s = ctx_.user->layout_template(in.symbol())) {
        apply_setup(*s);
    } else if (auto d = ctx_.user->layout_template(QString())) {
        apply_setup(*d);
    } else {
        // No saved setups yet: keep this window's chart settings and layers. Drawings belong to the
        // symbol they were drawn on, so they are not carried over.
        view_->drawings().clear();
        apply_layers(false);
    }
    undo_.clear();
    redo_.clear();
    set_dirty(false);
}

void ChartWindow::save_symbol_setup() {
    if (!in_.valid()) return;
    ctx_.user->save_layout_template(in_.symbol(), setup(true));
    set_dirty(false);
    status_->setText("Saved the " + in_.symbol() + " setup");
}

void ChartWindow::save_default_setup() {
    ctx_.user->save_layout_template(QString(), setup(false));
    status_->setText("Saved as the default setup (used for symbols without their own; drawings are not included)");
}

void ChartWindow::load_default_setup() {
    const auto d = ctx_.user->layout_template(QString());
    if (!d) {
        QMessageBox::information(this, "Load default", "No default setup has been saved yet. Use Save ▸ Save as default first.");
        return;
    }
    push_undo();
    apply_setup(*d);
    attach_studies();
    set_dirty(true);
}

// ---------------------------------------------------------------- studies
chart::StudyView ChartWindow::study_view(const QString& item_id) const {
    chart::StudyView sv;
    const auto* s = ctx_.indicators->study(study_uid(item_id));
    if (!s) return sv;
    sv.model = &s->model;
    sv.desc = s->has_descriptor ? &s->descriptor : nullptr;
    sv.notices = s->notices;
    for (const auto& d : s->model.diagnostics) sv.notices << QString::fromStdString(d.message);
    if (s->suspended) sv.notices << s->suspended_reason;
    sv.error = s->error;
    sv.suspended = s->suspended;
    sv.running = s->state == trading::RunState::Running;
    return sv;
}

void ChartWindow::attach_study(const chart::LayerItem& it) {
    if (it.script.isEmpty() || !in_.valid()) return;
    indicators::StudyContext c;
    c.instrument = in_;
    c.interval = iv_;
    c.session = interval_intraday(iv_) ? session_ : SessionMode::Regular;
    const auto t = view_->config().type;
    if (t == chart::ChartType::Renko) {
        c.transform = indicators::Transform::Renko;
        c.transform_param = view_->renko_box();
    } else if (t == chart::ChartType::Kagi) {
        c.transform = indicators::Transform::Kagi;
        c.transform_param = view_->config().kagi_pct;
    } else if (t == chart::ChartType::HeikinAshi && view_->config().indicators_on_chart_data) {
        c.transform = indicators::Transform::HeikinAshi;
    }
    ctx_.indicators->attach(study_uid(it.id), it.script, c, QString::fromUtf8(QJsonDocument(it.inputs).toJson(QJsonDocument::Compact)));
}

void ChartWindow::attach_studies() {
    if (load_pending_) return;  // attached when the window is first shown
    for (const auto& l : model_)
        if (l.kind == chart::LayerKind::Indicator)
            for (const auto& it : l.items) attach_study(it);
    view_->invalidate();
}

void ChartWindow::detach_studies() {
    for (const auto& l : model_)
        if (l.kind == chart::LayerKind::Indicator)
            for (const auto& it : l.items) ctx_.indicators->detach(study_uid(it.id));
}

void ChartWindow::scripts_reloaded(const QString& script_id) {
    for (const auto& l : model_)
        if (l.kind == chart::LayerKind::Indicator)
            for (const auto& it : l.items)
                if (it.script == script_id) attach_study(it);
}

void ChartWindow::undo() {
    if (undo_.isEmpty()) return;
    redo_.push_back(layers_json(true));
    const QJsonArray prev = undo_.takeLast();
    detach_studies();
    load_layers_json(prev);
    apply_layers(true);
    set_dirty(true);
}

void ChartWindow::redo() {
    if (redo_.isEmpty()) return;
    undo_.push_back(layers_json(true));
    const QJsonArray next = redo_.takeLast();
    detach_studies();
    load_layers_json(next);
    apply_layers(true);
    set_dirty(true);
}

// ---------------------------------------------------------------- layers
void ChartWindow::remove_layer(const QString& layer_id) {
    const auto* l = layer(layer_id);
    if (!l || fixed_layer(l->kind)) return;  // the Chart, Volume and Trades layers are hidden, not removed
    int n = l->items.size();
    for (const auto& d : view_->drawings()) n += d.layer == layer_id;
    if (n > 0 && QMessageBox::question(this, "Delete layer", QString("Delete the layer '%1' and the %2 item(s) on it?").arg(l->name).arg(n)) != QMessageBox::Yes)
        return;
    change([this, layer_id] {
        for (int i = 0; i < model_.size(); ++i) {
            if (model_[i].id != layer_id) continue;
            for (const auto& it : model_[i].items)
                if (!it.script.isEmpty()) ctx_.indicators->detach(study_uid(it.id));
            model_.removeAt(i);
            break;
        }
        auto& ds = view_->drawings();
        for (int i = ds.size() - 1; i >= 0; --i)
            if (ds[i].layer == layer_id) ds.removeAt(i);
    });
}

void ChartWindow::duplicate_layer(const QString& layer_id) {
    const auto* src = layer(layer_id);
    if (!src || !is_container(src->kind)) return;
    chart::LayerState c = *src;
    change([this, c, layer_id]() mutable {
        c.id = chart::new_uid("lyr");
        c.name += " (copy)";
        c.z = next_z(c.kind);
        const int base = view_->pane_for_new_layer();
        QHash<int, int> panes;
        for (auto& it : c.items) {
            it.id = chart::new_uid(c.kind == chart::LayerKind::Indicator ? "ind" : "trg");
            if (it.pane != 0) {
                if (!panes.contains(it.pane)) panes[it.pane] = base + panes.size();
                it.pane = panes[it.pane];
            }
        }
        QVector<chart::Drawing> copies;
        for (const auto& d : view_->drawings())
            if (d.layer == layer_id) {
                auto x = d;
                x.uid = chart::new_uid("d");
                x.layer = c.id;
                copies.push_back(x);
            }
        view_->drawings() += copies;
        model_.push_back(c);
        for (const auto& it : c.items) attach_study(it);
    });
}

void ChartWindow::move_layer(const QString& layer_id, int dz) {
    QVector<int> order;
    for (int i = 0; i < model_.size(); ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [this](int a, int b) { return model_[a].z < model_[b].z; });
    int pos = -1;
    for (int i = 0; i < order.size(); ++i)
        if (model_[order[i]].id == layer_id) pos = i;
    const int to = pos + dz;
    if (pos < 0 || to < 0 || to >= order.size()) return;
    change([&] {
        std::swap(order[pos], order[to]);
        // Re-number in the new order, keeping the chart layer at z 0.
        int chart_rank = 0;
        for (int i = 0; i < order.size(); ++i)
            if (model_[order[i]].kind == chart::LayerKind::Chart) chart_rank = i;
        for (int i = 0; i < order.size(); ++i) model_[order[i]].z = (i - chart_rank) * 2;
    });
}

// ---------------------------------------------------------------- indicators and triggers
QVector<PlotChoice> ChartWindow::plot_choices(QVector<QPair<QString, QString>>* alerts) const {
    QVector<PlotChoice> plots;
    for (const auto& l : model_) {
        if (l.kind != chart::LayerKind::Indicator) continue;
        for (const auto& it : l.items) {
            const auto* s = ctx_.indicators->study(study_uid(it.id));
            if (!s || !s->has_descriptor) continue;
            for (const auto& p : s->descriptor.plots)
                if (!p.is_level) plots.push_back({it.id, it.name, p.id.value(), QString::fromStdString(p.title)});
            if (alerts)
                for (const auto& a : s->descriptor.alert_conditions)
                    alerts->push_back({it.id + "|" + QString::fromStdString(a.key), it.name + ": " + QString::fromStdString(a.key)});
        }
    }
    return plots;
}

void ChartWindow::add_indicator(const QString& script_id_in, const QJsonObject& inputs_in, const QString& layer_id) {
    // The former SMA and EMA scripts are the MA script with its Type set.
    QString script_id = script_id_in;
    QJsonObject inputs = inputs_in;
    if (script_id == "swa.sma" || script_id == "swa.ema") {
        inputs["ma_type"] = script_id == "swa.sma" ? "sma" : "ema";
        script_id = "swa.ma";
    }
    int items = 0;
    for (const auto& l : model_) items += l.items.size();
    if (items >= 32) {
        QMessageBox::information(this, "Layers", "This window already holds 32 indicators and triggers, the most a window can run.");
        return;
    }
    const auto desc = ctx_.indicators->script_descriptor(script_id);
    if (!desc) {
        QMessageBox::information(this, "Add indicator",
                                 "'" + script_id + "' is not loaded yet (it may still be building, or its build failed). "
                                 "Try again in a moment, or open it in the script editor to see the build problems.");
        return;
    }
    chart::LayerItem it;
    it.id = chart::new_uid("ind");
    it.script = script_id;
    it.inputs = inputs;
    if (inputs.isEmpty()) {  // a saved default (Settings > Defaults > Save as default) applies to new instances
        const QJsonObject d = saved_indicator_default(script_id);
        it.inputs = d["inputs"].toObject();
        it.style = d["style"].toObject();
    }
    it.name = QString::fromStdString(desc->hints.default_name.empty() ? desc->name : desc->hints.default_name);
    it.icon = QString::fromStdString(desc->hints.icon);
    it.pane = desc->overlay ? 0 : view_->pane_for_new_layer();
    change([this, &it, layer_id] {
        if (auto* l = layer(target_layer(chart::LayerKind::Indicator, layer_id))) l->items.push_back(it);
    });
    attach_study(it);
}

QVector<FillLineChoice> ChartWindow::fill_line_choices() const {
    QVector<FillLineChoice> out;
    for (const auto& l : model_) {
        if (l.kind != chart::LayerKind::Indicator) continue;
        for (const auto& it : l.items) {
            if (it.is_fill() || it.script.isEmpty()) continue;
            const auto* s = ctx_.indicators->study(study_uid(it.id));
            const auto desc = s && s->has_descriptor ? std::optional(s->descriptor) : ctx_.indicators->script_descriptor(it.script);
            if (!desc) continue;
            const QString sum = chart::ChartView::input_summary(*desc, it.inputs);
            const QString who = it.name + (sum.isEmpty() ? QString() : " " + sum);
            for (const auto& p : desc->plots) {
                const bool line = p.style == trading::chart::PlotStyle::Line || p.style == trading::chart::PlotStyle::StepLine ||
                                  p.style == trading::chart::PlotStyle::StepLineDiamond || p.style == trading::chart::PlotStyle::Area;
                if (!p.is_level && (!line || !p.visible)) continue;  // lines and levels only, not hidden helpers
                out.push_back({it.id, p.id.value(), who + ": " + QString::fromStdString(p.title) + (p.is_level ? " (level)" : ""), it.pane});
            }
        }
    }
    return out;
}

void ChartWindow::add_fill(const QString& layer_id) {
    const auto lines = fill_line_choices();
    if (lines.size() < 2) {
        QMessageBox::information(this, "Fill", "A fill needs two lines: add indicators first (an indicator with levels, such as RSI, "
                                               "also offers its levels).");
        return;
    }
    FillDialog d(lines, {}, {}, this);
    if (d.exec() != QDialog::Accepted) return;
    chart::LayerItem it;
    it.id = chart::new_uid("fill");
    it.name = d.name();
    it.icon = "other";
    it.config = QJsonObject{{"fill", d.fill()}};
    change([this, &it, layer_id] {
        if (auto* l = layer(target_layer(chart::LayerKind::Indicator, layer_id))) l->items.push_back(it);
    });
}

void ChartWindow::add_trigger(const QString& layer_id) {
    QVector<QPair<QString, QString>> alerts;
    const auto plots = plot_choices(&alerts);
    chart::TriggerRule r;
    r.a.kind = "price";
    r.a.field = "close";
    r.b.kind = plots.isEmpty() ? "const" : "plot";
    if (!plots.isEmpty()) {
        r.b.layer = plots.front().layer;
        r.b.plot = plots.front().plot;
    }
    r.b.value = last_real(view_->display_bars()) ? last_real(view_->display_bars())->c : 0;
    TriggerRuleDialog d(r, plots, alerts, this);
    if (d.exec() != QDialog::Accepted) return;
    chart::LayerItem it;
    it.id = chart::new_uid("trg");
    it.name = d.name();
    it.icon = "trigger";
    it.config = QJsonObject{{"rule", d.rule().to_json()}};
    trigger_seen_[it.id] = view_->display_bars().size();
    change([this, &it, layer_id] {
        if (auto* l = layer(target_layer(chart::LayerKind::Trigger, layer_id))) l->items.push_back(it);
    });
}

void ChartWindow::remove_item(const QString& item_id) {
    change([this, item_id] {
        for (auto& l : model_)
            for (int i = 0; i < l.items.size(); ++i)
                if (l.items[i].id == item_id) {
                    if (!l.items[i].script.isEmpty()) ctx_.indicators->detach(study_uid(item_id));
                    l.items.removeAt(i);
                    return;
                }
    });
}

void ChartWindow::duplicate_item(const QString& item_id) {
    chart::LayerState* owner = nullptr;
    const auto* src = item(item_id, &owner);
    if (!src) return;
    chart::LayerItem c = *src;
    c.id = chart::new_uid(owner->kind == chart::LayerKind::Indicator ? "ind" : "trg");
    c.name += " (copy)";
    if (c.pane != 0) c.pane = view_->pane_for_new_layer();
    const QString lid = owner->id;
    change([this, c, lid] {
        if (auto* l = layer(lid)) l->items.push_back(c);
    });
    attach_study(c);
}

void ChartWindow::move_item_to_layer(const QString& item_id, const QString& layer_id) {
    chart::LayerState* owner = nullptr;
    if (!item(item_id, &owner)) return;
    const auto kind = owner->kind;
    QString name;
    if (layer_id.isEmpty()) {
        bool ok = false;
        name = QInputDialog::getText(this, "New " + kind_title(kind).toLower() + " layer", "Name", QLineEdit::Normal, kind_title(kind), &ok);
        if (!ok || name.trimmed().isEmpty()) return;
    }
    change([this, item_id, layer_id, kind, name] {
        chart::LayerState* from = nullptr;
        auto* it = item(item_id, &from);
        if (!it) return;
        const chart::LayerItem moved = *it;
        const QString to = layer_id.isEmpty() ? add_layer(kind, name.trimmed()) : layer_id;
        auto* dest = layer(to);
        if (!dest || dest->kind != kind || dest == from) return;
        for (int i = 0; i < from->items.size(); ++i)
            if (from->items[i].id == item_id) {
                from->items.removeAt(i);
                break;
            }
        layer(to)->items.push_back(moved);  // the study keeps its id, so it is not recreated
    });
}

void ChartWindow::move_item_to_pane(const QString& item_id, bool new_pane) {
    const int p = new_pane ? view_->pane_for_new_layer() : 0;
    change([this, item_id, p] {
        if (auto* it = item(item_id)) it->pane = p;
    });
}

void ChartWindow::edit_volume_settings() {
    auto* l = layer("volume");
    if (!l) return;
    bool ok = false;
    const int ma = QInputDialog::getInt(this, "Volume", "Volume moving average length (0 = off)", l->style["show_ma"].toBool(true) ? l->style["ma"].toInt(20) : 0, 0, 500, 1, &ok);
    if (!ok) return;
    change([this, ma] {
        if (auto* v = layer("volume")) {
            v->style["ma"] = ma;
            v->style["show_ma"] = ma > 1;
        }
    });
}

void ChartWindow::edit_item_settings(const QString& item_id) {
    chart::LayerState* owner = nullptr;
    auto* it = item(item_id, &owner);
    if (!it) return;
    if (owner->kind == chart::LayerKind::Trigger) {
        QVector<QPair<QString, QString>> alerts;
        const auto plots = plot_choices(&alerts);
        TriggerRuleDialog d(chart::TriggerRule::from_json(it->config["rule"].toObject()), plots, alerts, this);
        if (d.exec() != QDialog::Accepted) return;
        const auto rule = d.rule().to_json();
        const QString name = d.name();
        change([this, item_id, rule, name] {
            if (auto* x = item(item_id)) {
                x->config["rule"] = rule;
                if (!name.isEmpty()) x->name = name;
            }
        });
        return;
    }
    if (it->is_fill()) {
        FillDialog d(fill_line_choices(), it->config["fill"].toObject(), it->name, this);
        if (d.exec() != QDialog::Accepted) return;
        const QJsonObject fill = d.fill();
        const QString name = d.name();
        change([this, item_id, fill, name] {
            if (auto* x = item(item_id)) {
                x->config["fill"] = fill;
                x->name = name;
            }
        });
        return;
    }
    const auto* s = ctx_.indicators->study(study_uid(it->id));
    auto desc = s && s->has_descriptor ? s->descriptor : ctx_.indicators->script_descriptor(it->script).value_or(trading::chart::StudyDescriptor{});
    chart::LayerState flat;
    flat.id = it->id;
    flat.kind = chart::LayerKind::Indicator;
    flat.name = it->name;
    flat.visible = it->visible;
    flat.script = it->script;
    flat.inputs = it->inputs;
    flat.style = it->style;
    const chart::LayerItem original = *it;
    const bool was_dirty = dirty_;
    const QString script = it->script;
    LayerSettingsDialog dlg(flat, &desc, saved_indicator_default(script), this);
    auto set = [](chart::LayerItem& y, const QJsonObject& inputs, const QJsonObject& style, bool visible, const QString& name) {
        y.inputs = inputs;
        y.style = style;
        y.visible = visible;
        if (!name.isEmpty()) y.name = name;
    };
    // Preview: the chart follows the dialog without undo points. A changed input re-runs the
    // script's define() with the new values in the already-built module (NTF §9.10): no rebuild.
    connect(&dlg, &LayerSettingsDialog::applied, this, [this, item_id, set](const chart::LayerState& nl) {
        auto* x = item(item_id);
        if (!x) return;
        const bool inputs_changed = x->inputs != nl.inputs;
        change_live([&] { set(*x, nl.inputs, nl.style, nl.visible, nl.name); });
        if (inputs_changed) attach_study(*x);
        if (layers_panel_->isVisible()) layers_panel_->refresh();
    });
    connect(&dlg, &LayerSettingsDialog::save_default, this, [this, script](const QJsonObject& d) {
        ctx_.user->set_setting("indicator_defaults/" + script, d.isEmpty() ? QVariant() : QVariant(d.toVariantMap()));
    });
    const bool ok = dlg.exec() == QDialog::Accepted;
    auto* x = item(item_id);
    if (!x) return;
    const chart::LayerItem now = *x;
    // Back to where the dialog started; OK then applies the result as one undo step.
    set(*x, original.inputs, original.style, original.visible, original.name);
    const bool same = now.inputs == original.inputs && now.style == original.style && now.visible == original.visible &&
                      now.name == original.name;
    if (!ok || same) {
        change_live([] {});
        if (now.inputs != original.inputs) attach_study(*x);
        set_dirty(was_dirty);
        if (layers_panel_->isVisible()) layers_panel_->refresh();
        return;
    }
    change([this, item_id, now, set] {
        if (auto* y = item(item_id)) set(*y, now.inputs, now.style, now.visible, now.name);
    });  // the study already runs with `now`'s inputs
}

QJsonObject ChartWindow::saved_indicator_default(const QString& script_id) const {
    return QJsonObject::fromVariantMap(ctx_.user->setting("indicator_defaults/" + script_id).toMap());
}

QString ChartWindow::input_summary(const chart::LayerItem& it) const {
    if (it.is_fill()) {  // "outlier vs centre"
        const QJsonObject f = it.config["fill"].toObject();
        auto label = [this](const QJsonObject& ref) {
            for (const auto& c : fill_line_choices())
                if (c.item == ref["item"].toString() && c.plot == quint64(ref["plot"].toDouble())) return c.label;
            return QString("(missing line)");
        };
        return label(f["outlier"].toObject()) + " vs " + label(f["centre"].toObject());
    }
    const auto* s = ctx_.indicators->study(study_uid(it.id));
    const auto desc = s && s->has_descriptor ? std::optional(s->descriptor) : ctx_.indicators->script_descriptor(it.script);
    return desc ? chart::ChartView::input_summary(*desc, it.inputs) : QString();
}

void ChartWindow::edit_item_script(const QString& item_id) {
    if (const auto* it = item(item_id); it && !it->script.isEmpty() && ctx_.open_script) ctx_.open_script(it->script);
}

// ---------------------------------------------------------------- drawings
void ChartWindow::edit_drawing(const QString& uid) {
    for (const auto& d : view_->drawings())
        if (d.uid == uid) {
            DrawingStyleDialog dlg(d, this);
            if (dlg.exec() != QDialog::Accepted) return;
            const auto nd = dlg.drawing();
            change([this, uid, nd] {
                for (auto& x : view_->drawings())
                    if (x.uid == uid) x = nd;
            });
            return;
        }
}

void ChartWindow::duplicate_drawing(const QString& uid) {
    change([this, uid] {
        for (const auto& d : view_->drawings())
            if (d.uid == uid) {
                chart::Drawing c = d;
                c.uid = chart::new_uid("d");
                for (auto& a : c.anchors) a.price *= 1.01;
                view_->drawings().push_back(c);
                return;
            }
    });
}

void ChartWindow::delete_drawing(const QString& uid) {
    bool found = false;
    for (const auto& d : view_->drawings()) found |= d.uid == uid;
    if (!found) return;
    change([this, uid] {
        auto& ds = view_->drawings();
        for (int i = 0; i < ds.size(); ++i)
            if (ds[i].uid == uid) {
                ds.removeAt(i);
                return;
            }
    });
}

void ChartWindow::move_drawing_to_layer(const QString& uid, const QString& layer_id) {
    QString name;
    if (layer_id.isEmpty()) {
        bool ok = false;
        name = QInputDialog::getText(this, "New drawings layer", "Name", QLineEdit::Normal, "Drawings", &ok);
        if (!ok || name.trimmed().isEmpty()) return;
    }
    change([this, uid, layer_id, name] {
        const QString to = layer_id.isEmpty() ? add_layer(chart::LayerKind::Drawings, name.trimmed()) : layer_id;
        const auto* dest = layer(to);
        if (!dest || dest->kind != chart::LayerKind::Drawings) return;
        for (auto& d : view_->drawings())
            if (d.uid == uid) d.layer = to;
    });
}

// ---------------------------------------------------------------- triggers
void ChartWindow::check_triggers() {
    const auto& bars = view_->display_bars();
    if (bars.isEmpty()) return;
    auto snap = view_->series();
    const int confirmed = bars.size() - (snap && !snap->tail.isEmpty() ? 1 : 0);
    for (const auto& l : view_->layers()) {  // flattened: one entry per trigger
        if (l.kind != chart::LayerKind::Trigger) continue;
        const int seen = trigger_seen_.value(l.id, -1);
        if (seen < 0) {
            trigger_seen_[l.id] = confirmed;  // history markers are drawn, not announced
            continue;
        }
        if (confirmed <= seen) continue;
        const auto rule = chart::TriggerRule::from_json(l.config["rule"].toObject());
        for (const auto& hit : view_->trigger_hits(l.id)) {
            if (hit.index < seen || hit.index >= confirmed) continue;
            TriggerEvent e;
            e.time = hit.time;
            e.symbol = in_.symbol();
            e.window_title = title();
            e.window_id = id_;
            e.layer = l.name;
            e.message = QString(hit.message).replace("{{ticker}}", in_.code).replace("{{interval}}", interval_name(iv_))
                            .replace("{{close}}", format_price(bars[hit.index].c, -1))
                            .replace("{{time}}", QDateTime::fromMSecsSinceEpoch(hit.time).toString(Qt::ISODate));
            Q_EMIT trigger_event(e);
            if (rule.sound) QApplication::beep();
            if (rule.notify) QApplication::alert(window());
        }
        trigger_seen_[l.id] = confirmed;
    }
}

void ChartWindow::choose_symbol() {
    SymbolSearchDialog d(ctx_, this, symbol_->text().trimmed(), /*allow_options=*/false);
    if (d.exec() != QDialog::Accepted || !d.selected()) return;
    auto in = *d.selected();
    if (!in.id) in.id = ctx_.master->ensure(in);
    if (set_instrument(in)) Q_EMIT symbol_chosen(link_, in);
}

void ChartWindow::chart_settings() {
    ChartConfigDialog d(view_->config(), session_, interval_intraday(iv_), this);
    if (d.exec() != QDialog::Accepted) return;
    const auto old = view_->config();
    view_->set_config(d.config());
    type_btn_->setText(chart::chart_type_name(d.config().type));
    const bool data_changed = d.session() != session_;
    session_ = d.session();
    session_btn_->blockSignals(true);
    session_btn_->setChecked(session_ == SessionMode::Extended);
    session_btn_->setText(session_ == SessionMode::Extended ? "ETH" : "RTH");
    session_btn_->blockSignals(false);
    if (data_changed) {
        close_series(true);
        open_series();
    }
    if (data_changed || old.type != d.config().type || old.indicators_on_chart_data != d.config().indicators_on_chart_data ||
        old.renko_box != d.config().renko_box || old.kagi_pct != d.config().kagi_pct)
        attach_studies();
    update_badges();
    if (old.to_json() != d.config().to_json()) set_dirty(true);
    Q_EMIT state_changed();
}

void ChartWindow::context_menu(QPoint pos, const QString& what) {
    QMenu m(this);
    // A "no data" block: fetch it again from the provider.
    if (const auto gap = view_->gap_at(view_->mapFromGlobal(pos)); gap && in_.valid() && !in_.synthetic) {
        auto when = [](Millis t) { return QDateTime::fromMSecsSinceEpoch(t).toString("d MMM HH:mm"); };
        m.addSection(QString("No data %1 - %2").arg(when(gap->from), when(gap->to)));
        const Millis from = gap->from, to = gap->to;
        m.addAction("Fetch this range again", [this, from, to] { retry_gap(from, to); });
        m.addSeparator();
    }
    // Latest bar, zoom 1, bars in the centre 75% of the price axis (End does the same).
    m.addAction("Reset Axis\tEnd", [this] { view_->reset_axes(); });
    // Same symbol and colour, the default timeframe (Settings -> Charts says tab or split).
    auto* nc = m.addAction(link_ > 0 ? "New chart in " + link_name(link_) + "\tCtrl+N" : QString("New chart, same symbol\tCtrl+N"),
                           [this] { Q_EMIT new_chart_requested(this); });
    nc->setEnabled(can_add_chart_);
    m.addSeparator();
    if (what.startsWith("drawing:")) {
        const QString uid = what.mid(8);
        QString from;
        for (const auto& d : view_->drawings())
            if (d.uid == uid) from = d.layer;
        m.addAction("Edit drawing…", [this, uid] { edit_drawing(uid); });
        m.addAction("Duplicate drawing", [this, uid] { duplicate_drawing(uid); });
        auto* mv = m.addMenu("Move to layer");
        for (const auto& l : model_)
            if (l.kind == chart::LayerKind::Drawings && l.id != from) mv->addAction(l.name, [this, uid, id = l.id] { move_drawing_to_layer(uid, id); });
        if (!mv->isEmpty()) mv->addSeparator();
        mv->addAction("New layer…", [this, uid] { move_drawing_to_layer(uid, QString()); });
        m.addAction("Delete drawing", [this, uid] { delete_drawing(uid); });
        m.addSeparator();
    }
    m.addAction("Add indicator…", [this] {
        IndicatorCatalogDialog d(ctx_, this);
        if (d.exec() == QDialog::Accepted && !d.selected().isEmpty()) add_indicator(d.selected());
    });
    m.addAction("Add trigger…", [this] { add_trigger(); });
    m.addAction("Layer manager", [this] { layers_btn_->setChecked(!layers_btn_->isChecked()); });
    fill_drawing_menu(m.addMenu("Drawing tools"));
    auto* live = m.addAction("Live updates", [this](bool on) { live_btn_->setChecked(on); });
    live->setCheckable(true);
    live->setChecked(live_btn_->isChecked());
    if (in_.valid()) m.addAction("Save setup for " + in_.symbol(), [this] { save_symbol_setup(); });
    fill_working_menu(&m, view_->order_at(view_->mapFromGlobal(pos)).order_ref);  // a bracket's line under the pointer (B7)
    if (bracket_allowed()) fill_bracket_menu(&m, view_->price_at(view_->mapFromGlobal(pos)));
    if (in_.valid() && trading_available(ctx_))
        m.addAction("Trade " + in_.symbol() + "…", [this] {
            TicketRequest t;
            t.instrument = in_;
            ctx_.open_ticket(t);
        });
    m.addSeparator();
    m.addAction("Go to date… (Ctrl+G)", [this] {
        QDateTime dt = QDateTime::currentDateTime().addDays(-30);
        bool ok = false;
        const QString s = QInputDialog::getText(this, "Go to date", "Date (yyyy-MM-dd)", QLineEdit::Normal, dt.date().toString(Qt::ISODate), &ok);
        if (ok) go_to_time(QDateTime(QDate::fromString(s, Qt::ISODate), QTime(12, 0)).toMSecsSinceEpoch());
    });
    m.addAction("Chart settings…", [this] { chart_settings(); });
    m.addAction("Reload data", [this] {
        if (series_open_) ctx_.history->reload(open_key_);
    });
    m.exec(pos);
}

// ---------------------------------------------------------------- trades (decision 0016, C3)
const chart::LayerState* ChartWindow::trades_layer() const {
    for (const auto& l : model_)
        if (l.kind == chart::LayerKind::Trades) return &l;
    return nullptr;
}

QString ChartWindow::trades_account() const {
    if (!ctx_.trade_history) return {};
    if (auto a = trades::default_account(ctx_.trade_history->accounts(), trades_account_)) return a->key();
    return {};
}

void ChartWindow::set_trades_account(const QString& key) {
    if (key == trades_account_) return;
    trades_account_ = key;
    rebuild_trades();
    rebuild_orders();  // the chip's default is the Trades layer's account
}

void ChartWindow::choose_trades_account(const QString& key) {
    if (ctx_.user) ctx_.user->set_setting("chart_trades_account", key);
    set_trades_account(key);
    Q_EMIT trades_account_chosen(key);  // MainWindow passes it to every other chart (O3)
}

// ---------------------------------------------------------------- order lines (bracket plan B5)
QString ChartWindow::orders_account() const {
    if (!ctx_.orders) return {};
    const auto list = ctx_.orders->accounts();
    auto listed = [&](const QString& key) {
        return std::any_of(list.cbegin(), list.cend(), [&](const orders::OrderService::AccountChoice& a) { return a.key() == key; });
    };
    if (!orders_account_.isEmpty() && listed(orders_account_)) return orders_account_;
    // The default (D1): the Trades layer's account when trading is on for it; else the first account trading is on for on
    // a current login; else the first on a login.
    const QString t = trades_account();
    for (const auto& a : list)
        if (a.key() == t && a.enabled && a.on_login) return t;
    for (const auto& a : list)
        if (a.on_login && a.enabled) return a.key();
    for (const auto& a : list)
        if (a.on_login) return a.key();
    return {};
}

void ChartWindow::set_orders_account(const QString& key) {
    orders_account_ = key;
    rebuild_orders();
}

void ChartWindow::fill_orders_menu(QMenu* m) {
    if (!ctx_.orders) return;
    const QString shown = orders_account();
    for (const auto& a : ctx_.orders->accounts()) {
        const QString paper = a.paper == market::PaperFlag::Live ? "LIVE" : a.paper == market::PaperFlag::Paper ? "PAPER" : "?";
        QString text = paper + QString::fromUtf8(" · ") + a.broker + " " + base::mask_account(a.account);
        if (!a.enabled) text += "  (trading off)";
        auto* act = m->addAction(text, [this, key = a.key()] { set_orders_account(key); });
        act->setCheckable(true);
        act->setChecked(a.key() == shown);
    }
    if (m->isEmpty()) m->addAction("No trading account")->setEnabled(false);
}

void ChartWindow::update_orders_chip() {
    if (!orders_btn_) return;
    const QString key = orders_account();
    if (key.isEmpty() || !ctx_.orders) {
        orders_btn_->setText("No account");
        return;
    }
    const QString broker = key.section('/', 0, 0), account = key.section('/', 1);
    const auto paper = ctx_.orders->paper_of(broker, account);
    const QString badge = paper == market::PaperFlag::Live ? "LIVE" : paper == market::PaperFlag::Paper ? "PAPER" : "?";
    orders_btn_->setText(badge + QString::fromUtf8(" · ") + broker.toUpper() + " " + base::mask_account(account));
}

// The chart's prices for the bracket drafts (B6) and the option estimates (B10).
namespace {
double chart_close(const QVector<BarRec>& bars) {
    for (auto it = bars.crbegin(); it != bars.crend(); ++it)
        if (!is_placeholder(*it) && std::isfinite(it->c)) return it->c;
    return kNaN;
}
// The market an entry on `side` is judged against (ui::bracket_market): the ask for a buy, the bid for a sell, then the
// last; else the chart's newest real close.
double chart_market(const AppContext& ctx, const Instrument& in, market::Side side, const QVector<BarRec>& bars) {
    return bracket_market(ctx.orders ? ctx.orders->quote(in) : std::nullopt, side, chart_close(bars));
}
// The chart's real bars: its series before any display transform (never Heikin Ashi's averages).
const QVector<BarRec>& real_bars(const chart::ChartView* v) {
    static const QVector<BarRec> none;
    return v->series() ? v->series()->bars : none;
}
}  // namespace

void ChartWindow::rebuild_orders() {
    update_orders_chip();
    update_bracket_controls();
    check_move();
    check_modify();
    flatten_step();
    const QString key = orders_account();
    if (!ctx_.orders || key.isEmpty() || !in_.valid()) {
        view_->set_order_overlay({});
        set_orders_need_quotes(false);
        refresh_card();
        return;
    }
    auto* svc = ctx_.orders;
    const QString broker = key.section('/', 0, 0), account = key.section('/', 1);
    ChartOrdersEnv env;
    env.held = [svc](const orders::TrackedOrder& o) { return svc->held(o); };
    env.bracket_flag = [svc](const QString& id) { return svc->bracket_flag(id); };
    env.leg = [svc](const QString& id, market::BracketRole r) { return svc->bracket_leg(id, r); };
    env.decimals = orders_decimals_ = view_->price_decimals();
    env.currency = in_.currency;
    // B7: a leg's grip where the broker modifies legs; the move not sent; the close warning of the account's brackets.
    if (const auto* r = svc->router(broker)) env.leg_modify = r->capabilities().bracket_leg_modify;
    env.can_modify = can_modify(broker, account);
    env.moving_ref = move_ref_;
    env.moving_to = move_to_;
    if (!move_ref_.isEmpty())
        if (const auto* o = svc->order(move_ref_)) env.moving_limit = line_move(o->request, move_to_).limit;
    close_notices_.clear();
    if (clock && session_close)
        for (const auto& e : expiring_brackets(svc->orders(), clock(), session_close))
            if (e.broker == broker && e.account == account) close_notices_.insert(e.bracket_id, e.text);
    env.notices = close_notices_;
    // B10: ≈ an option exit's price at its level, from the option's IV now at the underlying's price now.
    env.option_estimate = [this, svc](const Instrument& option, double level) -> double {
        const auto oq = svc->quote(option);
        if (!oq || !market::valid_price(oq->bid) || !market::valid_price(oq->ask) || oq->ask < oq->bid || !ctx_.calendar) return kNaN;
        double under = kNaN;
        if (const auto uq = svc->quote(in_)) {
            if (market::valid_price(uq->last)) under = uq->last;
            else if (market::valid_price(uq->bid) && market::valid_price(uq->ask) && uq->ask >= uq->bid) under = (uq->bid + uq->ask) / 2;
        }
        if (!std::isfinite(under)) under = chart_close(real_bars(view_));
        const Millis now = clock ? clock() : QDateTime::currentMSecsSinceEpoch();
        const double years = std::max(ctx_.calendar->years_to_expiry(option.expiry, now), 1.0 / (365.0 * 24 * 60));
        const double rate = hub::risk_free_rate(ctx_.hub ? ctx_.hub->last(hub::OptionModelTopic{}) : std::nullopt);
        const bool call = option.right == QChar('C');
        const auto iv = option_iv(under, option.strike, years, rate, call, (oq->bid + oq->ask) / 2);
        return iv ? option_estimate(level, option.strike, years, rate, call, *iv) : kNaN;
    };
    auto overlay = chart_orders(svc->orders(), in_.symbol(), broker, account, env);
    // The draft's dashed lines on top (B6).
    if (bracket_ticket_) overlay.lines += bracket_draft_lines(bracket_ticket_->plan(), env.decimals, in_.currency, in_.symbol());
    // The app's order lines and a draft's need the bid and ask live (a drag is checked against them); a position label and
    // an outside order don't.
    set_orders_need_quotes(!bracket_ticket_.isNull() ||
                           std::any_of(overlay.lines.cbegin(), overlay.lines.cend(), [](const chart::OrderLine& l) {
                               return l.draft || (!l.outside && l.role != chart::OrderLineRole::Position);
                           }));
    view_->set_order_overlay(std::move(overlay));
    refresh_card();
}

void ChartWindow::set_orders_need_quotes(bool on) {
    if (on == orders_need_quotes_) return;
    orders_need_quotes_ = on;
    update_live_demand();
}

QString ChartWindow::chart_status() const { return status_->text(); }

// ---------------------------------------------------------------- working orders (B7)
OrderMovePrompt* ChartWindow::move_prompt() const { return move_prompt_.data(); }
BracketCard* ChartWindow::bracket_card() const { return card_.data(); }

std::optional<orders::Draft> ChartWindow::move_draft() const {
    if (!ctx_.orders || move_ref_.isEmpty()) return std::nullopt;
    const auto* o = ctx_.orders->order(move_ref_);
    if (!o) return std::nullopt;
    const LineMove m = line_move(o->request, move_to_);
    if (!std::isfinite(m.line)) return std::nullopt;
    // The order's own quantity (the total, as an amend gives it); only its price moves.
    return ctx_.orders->amend_draft(move_ref_, o->request.quantity, m.limit, m.stop, m.trigger);
}

void ChartWindow::order_dragged(const QString& ref, double price) {
    if (!ctx_.orders) return;
    const auto& lines = view_->order_overlay().lines;
    const auto it = std::find_if(lines.cbegin(), lines.cend(), [&](const chart::OrderLine& l) { return l.order_ref == ref; });
    const auto* o = ctx_.orders->order(ref);
    if (!o || it == lines.cend() || !it->grip) return;
    // One move at a time: another line waits until this one is sent or undone.
    if (!move_ref_.isEmpty() && move_ref_ != ref) {
        status_->setText("Send or undo the other move first.");
        return;
    }
    const LineMove m = line_move(o->request, price);
    if (!std::isfinite(m.line)) return;
    if (move_ref_.isEmpty()) {
        move_ref_ = ref;
        move_from_ = line_price(o->request);
        move_from_limit_ = o->request.limit_price;
        move_from_qty_ = o->request.quantity;
    }
    move_to_ = m.line;
    // Asked again once the line is let go, from scratch: a box ticked for the old price is no tick for the new one.
    if (move_prompt_) {
        move_prompt_->deleteLater();
        move_prompt_ = nullptr;
    }
    rebuild_orders();
}

void ChartWindow::order_drag_done(const QString& ref) {
    if (ref != move_ref_ || !ctx_.orders) return;
    // Back where it was: nothing to send.
    if (!std::isfinite(move_to_) || std::abs(move_to_ - move_from_) < 1e-9) {
        undo_move();
        return;
    }
    const auto d = move_draft();
    if (!d) {
        undo_move("The order can't be moved now. Nothing was sent.");
        return;
    }
    // The service's checks now: a refusal puts the line back at once, with its reason.
    const auto issues = move_issues(*d);
    for (const auto& i : issues)
        if (i.level == orders::Issue::Refusal) {
            undo_move("Not modified: " + i.text);
            return;
        }
    // A warning, or a price already through the market, always asks, whatever the switch says.
    const bool ask_anyway = std::any_of(issues.cbegin(), issues.cend(), [](const orders::Issue& i) {
        return i.level == orders::Issue::Warning || i.code == "chart.through";
    });
    if (!drag_confirm(ctx_.user) && !ask_anyway) {
        send_move();  // the switch is off: the release sends it
        return;
    }
    show_move_prompt(issues);
}

QVector<orders::Issue> ChartWindow::move_issues(const orders::Draft& d) const {
    auto issues = ctx_.orders->validate(d);
    const auto* o = ctx_.orders->order(move_ref_);
    if (!o || ctx_.orders->held(*o)) return issues;  // a held exit isn't at the broker's market yet
    // A limit through the market fills at once (a stop through it is refused by the service: "stop.side").
    const auto& r = d.request;
    // An option exit's line is the underlying's level, not its limit (B10): the service judges the level.
    if (r.trigger || r.type != market::OrderType::Limit || !std::isfinite(r.limit_price)) return issues;
    const auto market = ctx_.orders->estimate_price(r.instrument, r.side);  // the side it would trade at: a sell's bid, a buy's ask
    if (!market || !(*market > 0)) return issues;
    if (r.side == market::Side::Sell ? r.limit_price <= *market : r.limit_price >= *market)
        issues.push_back(orders::Issue{orders::Issue::Notice, "chart.through",
                                       QString("The market is at %1: this order would fill at once.")
                                           .arg(QString::number(*market, 'f', view_->price_decimals()))});
    return issues;
}

bool ChartWindow::can_modify(const QString& broker, const QString& account) const {
    if (!ctx_.orders) return false;
    bool on = false;
    for (const auto& a : ctx_.orders->accounts())
        if (a.broker == broker && a.account == account) on = a.enabled && a.on_login;
    const auto paper = ctx_.orders->paper_of(broker, account);
    return on && paper != market::PaperFlag::Unknown && (paper != market::PaperFlag::Live || ctx_.orders->live_signed_off());
}

void ChartWindow::show_move_prompt(const QVector<orders::Issue>& issues) {
    if (!move_prompt_) {
        auto* p = new OrderMovePrompt(view_);
        move_prompt_ = p;
        connect(p, &OrderMovePrompt::send, this, &ChartWindow::send_move);
        connect(p, &OrderMovePrompt::undo, this, [this] { undo_move("Move undone. Nothing was sent."); });
    }
    const auto* o = ctx_.orders ? ctx_.orders->order(move_ref_) : nullptr;
    if (!o) return;
    QString broker_name = o->broker;
    if (ctx_.brokers)
        if (const auto* e = ctx_.brokers->entry(o->broker)) broker_name = e->name;
    move_prompt_->set_account(broker_name + " " + base::mask_account(o->account), ctx_.orders->paper_of(o->broker, o->account));
    move_prompt_->set_question(move_question(o->request, line_move(o->request, move_to_), view_->price_decimals()));
    move_prompt_->set_issues(issues);
    // Like any confirmation: good for kMovePromptMs, on this connection.
    move_asked_at_ = clock ? clock() : QDateTime::currentMSecsSinceEpoch();
    const auto* r = ctx_.orders->router(o->broker);
    move_generation_ = r ? r->connection_generation() : 0;
    move_prompt_->show();
    move_prompt_->raise();
    place_move_prompt();
}

void ChartWindow::place_move_prompt() {
    if (!move_prompt_) return;
    move_prompt_->adjustSize();
    // Under the moved line's tag (the mockup's step 4), inside the chart.
    const auto& lines = view_->order_overlay().lines;
    int idx = -1;
    for (int i = 0; i < lines.size(); ++i)
        if (lines[i].order_ref == move_ref_) idx = i;
    if (view_->isVisible()) view_->repaint();
    const QRectF tag = idx >= 0 ? view_->order_tag_rect(idx) : QRectF();
    const QSize sz = move_prompt_->size();
    QPoint at = tag.isEmpty() ? QPoint(view_->width() - sz.width() - 80, 40) : QPoint(int(tag.right()) - sz.width(), int(tag.bottom()) + 4);
    if (at.y() + sz.height() > view_->height()) at.setY(int(tag.top()) - sz.height() - 4);
    at.setX(std::clamp(at.x(), 4, std::max(4, view_->width() - sz.width() - 4)));
    at.setY(std::clamp(at.y(), 4, std::max(4, view_->height() - sz.height() - 4)));
    move_prompt_->move(at);
}

void ChartWindow::send_move() {
    if (move_ref_.isEmpty() || !ctx_.orders) return;
    check_move();  // a change the chart hasn't redrawn yet ends the move here, before anything is built from the order
    if (move_ref_.isEmpty()) return;
    const auto d = move_draft();
    if (!d) {
        undo_move("The order changed. Nothing was sent.");
        return;
    }
    const bool asked = move_prompt_ && move_prompt_->isVisible();
    if (asked) {
        // The prompt is a confirmation: it expires, it belongs to one connection, and it sends only what it showed.
        const auto* o = ctx_.orders->order(move_ref_);
        const auto* r = o ? ctx_.orders->router(o->broker) : nullptr;
        const Millis now = clock ? clock() : QDateTime::currentMSecsSinceEpoch();
        if (now - move_asked_at_ > kMovePromptMs) {
            undo_move("The move waited too long to be sent. Nothing was sent. Drag the line again.");
            return;
        }
        if (!r || r->connection_generation() != move_generation_) {
            undo_move("The connection to the broker changed while the move waited. Nothing was sent.");
            return;
        }
        const auto now_issues = move_issues(*d);
        for (const auto& i : now_issues)
            if (i.level == orders::Issue::Refusal) {
                undo_move("Not modified: " + i.text);
                return;
            }
        if (!move_prompt_->shows(now_issues)) {
            show_move_prompt(now_issues);
            status_->setText("The checks changed. Read the prompt again before sending.");
            return;
        }
    }
    // Exactly the price the prompt shows: the confirmation is made from the move as it stands, then sent.
    QVector<orders::Issue> issues;
    const QSet<QString> acks = asked ? move_prompt_->acks() : QSet<QString>{};
    const auto c = ctx_.orders->confirm(*d, acks, &issues);
    if (!c) {
        for (const auto& i : issues)
            if (i.level == orders::Issue::Refusal) {
                undo_move("Not modified: " + i.text);
                return;
            }
        show_move_prompt(move_issues(*d));  // a warning to acknowledge first
        return;
    }
    const QString ref = move_ref_;
    const double to = move_to_;
    move_ref_.clear();
    move_from_ = move_to_ = move_from_limit_ = move_from_qty_ = kNaN;
    if (move_prompt_) {
        move_prompt_->deleteLater();
        move_prompt_ = nullptr;
    }
    const auto res = ctx_.orders->submit(*c);
    if (res.sent) {
        modify_ref_ = ref;
        modify_new_ref_ = res.order_ref;
        modify_to_ = to;
        status_->setText("Modify sent.");
    } else {
        status_->setText(res.message.isEmpty() ? QString("Not modified.") : "Not modified: " + res.message);
    }
    rebuild_orders();
}

void ChartWindow::undo_move(const QString& why) {
    const bool had = !move_ref_.isEmpty();
    // The pointer may still be down on the line: its drag ends too, so the move can't come back before a new press.
    if (had && view_->dragging_ref() == move_ref_) view_->cancel_order_drag();
    move_ref_.clear();
    move_from_ = move_to_ = move_from_limit_ = move_from_qty_ = kNaN;
    if (move_prompt_) {
        move_prompt_->deleteLater();
        move_prompt_ = nullptr;
    }
    if (!why.isEmpty()) status_->setText(why);
    if (had) rebuild_orders();
}

void ChartWindow::check_move() {
    if (move_ref_.isEmpty()) return;
    const auto* o = ctx_.orders ? ctx_.orders->order(move_ref_) : nullptr;
    const QString key = orders_account();
    // The move is of the order as it was when the line was taken: one that filled, ended, changed (here, in TWS or on the
    // dashboard) or left the chart ends it, with nothing sent.
    const bool same = o && (o->state == market::OrderState::Working || o->state == market::OrderState::PartiallyFilled) && !o->pending_amend &&
                      !o->pending_cancel && !o->changed_outside && o->replaced_by.isEmpty() && std::abs(line_price(o->request) - move_from_) < 1e-9 &&
                      ((std::isnan(o->request.limit_price) && std::isnan(move_from_limit_)) || std::abs(o->request.limit_price - move_from_limit_) < 1e-9) &&
                      std::abs(o->request.quantity - move_from_qty_) < 1e-9 &&
                      o->broker + "/" + o->account == key && line_symbol(o->request).compare(in_.symbol(), Qt::CaseInsensitive) == 0;
    if (!same) undo_move("The order changed while it was being moved. Nothing was sent.");
}

void ChartWindow::check_modify() {
    if (modify_ref_.isEmpty() || !ctx_.orders) return;
    const auto* o = ctx_.orders->order(modify_ref_);
    if (!o) {
        modify_ref_.clear();
        return;
    }
    QString said;
    if (!modify_new_ref_.isEmpty() && modify_new_ref_ != modify_ref_) {
        // A replace (Alpaca): the new order working, or refused (the old one is back).
        const auto* n = ctx_.orders->order(modify_new_ref_);
        if (!n) return;
        if (n->state == market::OrderState::Working || n->state == market::OrderState::PartiallyFilled || n->state == market::OrderState::Filled)
            said = "Modified.";
        else if (n->state == market::OrderState::Rejected || n->state == market::OrderState::Cancelled)
            said = "Not modified: " + (n->message.isEmpty() ? QString("the broker refused it.") : n->message);
        else if (n->state == market::OrderState::Unknown)
            said = "The modify isn't confirmed by the broker. Check the Orders panel.";
    } else if (!o->pending_amend) {
        // An amend in place (IB): confirmed when the order now has the new price, else refused (the line is back).
        if (std::abs(line_price(o->request) - modify_to_) < 1e-9) said = "Modified.";
        else if (o->state == market::OrderState::Filled || o->state == market::OrderState::Cancelled)
            said = QString("The order %1 before the modify was confirmed. Check it in the Orders panel.")
                       .arg(o->state == market::OrderState::Filled ? "filled" : "was cancelled");
        else said = "Not modified: " + (!o->warning.isEmpty() ? o->warning : !o->message.isEmpty() ? o->message : QString("the broker refused it."));
    } else if (o->state == market::OrderState::Unknown) {
        said = "The modify isn't confirmed by the broker. Check the Orders panel.";
    }
    if (said.isEmpty()) return;
    modify_ref_.clear();
    modify_new_ref_.clear();
    status_->setText(said);
}

void ChartWindow::order_line_clicked(const QString& ref) {
    if (!ctx_.orders || ref.startsWith("draft:")) return;
    QString id;
    if (ref.startsWith("position:")) id = ref.mid(9);
    else if (const auto* o = ctx_.orders->order(ref)) id = o->request.bracket_id;
    if (!id.isEmpty()) show_bracket_card(id);
}

void ChartWindow::show_bracket_card(const QString& bracket_id) {
    if (!ctx_.orders || bracket_id.isEmpty()) return;
    if (!card_) {
        auto* c = new BracketCard(view_);
        c->time_text = exchange_time(ctx_.calendar, in_.exchange);
        card_ = c;
        // The id is copied: the question these ask runs an event loop, in which the card may go.
        connect(c, &BracketCard::cancel_exits, this, [this] {
            if (card_) cancel_exits(QString(card_->bracket_id()));
        });
        connect(c, &BracketCard::flatten, this, [this] {
            if (card_) flatten_bracket(QString(card_->bracket_id()));
        });
        connect(c, &BracketCard::closed, this, [this] {
            if (card_) card_->deleteLater();
            card_ = nullptr;
        });
    }
    card_->set_bracket(bracket_id);
    refresh_card();
    if (card_) {
        card_->show();
        card_->raise();
    }
}

void ChartWindow::refresh_card() {
    if (!card_) return;
    const QString id = card_->bracket_id();
    // A bracket of another symbol or account than the chart's goes with the chart's change (unless Flatten is on it).
    const auto* e = ctx_.orders ? ctx_.orders->bracket_leg(id, market::BracketRole::Entry) : nullptr;
    // B10: an option bracket belongs on its underlying's chart, the symbol its exits watch (and the option's root, so the card
    // stays when the exits' conditions were changed in TWS and no longer name it).
    auto on_this_chart = [&](const orders::TrackedOrder* o) { return o && line_symbol(o->request).compare(in_.symbol(), Qt::CaseInsensitive) == 0; };
    const bool here = e && e->broker + "/" + e->account == orders_account() &&
                      (bracket_chart_symbol(e->request).compare(in_.symbol(), Qt::CaseInsensitive) == 0 || on_this_chart(e) ||
                       on_this_chart(ctx_.orders->bracket_leg(id, market::BracketRole::TakeProfit)) ||
                       on_this_chart(ctx_.orders->bracket_leg(id, market::BracketRole::StopLoss)));
    if (!here && flatten_id_ != id) {
        card_->deleteLater();
        card_ = nullptr;
        return;
    }
    if (!ctx_.orders || !card_->refresh(*ctx_.orders, view_->price_decimals(), move_ref_, move_to_, close_notices_.value(id), flatten_id_ == id)) {
        card_->deleteLater();  // nothing of the bracket left to show
        card_ = nullptr;
        return;
    }
    // At the chart's top left, under the draft ticket when one is open.
    int y = 30;
    if (bracket_ticket_ && bracket_ticket_->isVisible()) y = bracket_ticket_->geometry().bottom() + 6;
    card_->move(8, y);
}

void ChartWindow::cancel_exits(QString bracket_id) {
    if (!ctx_.orders) return;
    auto* svc = ctx_.orders;
    // Not while the entry works: what it buys after the exits go would have no exit (plan B7: after the entry fills).
    auto entry_open = [&] {
        const auto* e = svc->bracket_leg(bracket_id, market::BracketRole::Entry);
        return e && may_fill(*e);  // an Unknown entry too, resolved or not (B8)
    };
    if (entry_open()) {
        const auto* e = svc->bracket_leg(bracket_id, market::BracketRole::Entry);
        status_->setText(e && e->state == market::OrderState::Unknown
                             ? QString("Not cancelled: the entry is Unknown and may still fill, and what it buys would have no exit. "
                                       "Check it in the Orders panel first.")
                             : QString("Not cancelled: the entry is still working, and what it buys later would have no exit. Flatten "
                                       "cancels the entry too."));
        return;
    }
    auto open_exits = [&] {
        QStringList refs;
        for (const auto role : {market::BracketRole::TakeProfit, market::BracketRole::StopLoss})
            if (const auto* o = svc->bracket_leg(bracket_id, role); o && order_open(*o) && o->cancellable() && !o->pending_cancel)
                refs << o->order_ref;
        return refs;
    };
    const auto pos = bracket_position(*svc, bracket_id);
    const QStringList refs = open_exits();
    if (refs.isEmpty() || !(pos.entry_filled > 1e-9)) {
        status_->setText("No exit to cancel.");
        return;
    }
    // The broker's own notice where one cancel takes more than the one order (Alpaca: the whole group, with an entry still
    // working); else the plain consequence.
    QString text = QString("Cancel both exits of the %1 bracket? The %2 it %3 stay open with no exit.")
                       .arg(pos.symbol, pos.held_text(), pos.side == market::Side::Buy ? "bought" : "sold");
    orders::Draft d;
    d.kind = market::OrderOp::Cancel;
    d.target_ref = refs.front();
    for (const auto& i : svc->validate(d))
        if (i.code == "bracket.cancel_all") text = i.text;
    if (!ask || !ask("Cancel exits", text)) return;
    if (entry_open()) return;  // can't happen (an entry doesn't reopen), but nothing is cancelled under it
    // Asked: only what can still be cancelled now.
    int sent = 0;
    QString why;
    const QStringList now = open_exits();
    for (const auto& ref : now) {
        const auto res = svc->cancel(ref);
        if (res.sent) ++sent;
        else why = res.message;
    }
    if (now.isEmpty()) status_->setText("The exits changed while you were asked. Nothing was cancelled.");
    else if (sent == now.size()) status_->setText(sent > 1 ? "Cancel sent for both exits." : "Cancel sent for the exit.");
    else status_->setText("Not cancelled: " + why);
    rebuild_orders();
}

void ChartWindow::flatten_bracket(QString bracket_id) {
    if (!ctx_.orders) return;
    if (flattening()) {
        status_->setText("Another bracket is being flattened. Wait until it finishes.");
        return;
    }
    const auto pos = bracket_position(*ctx_.orders, bracket_id);
    if (!(pos.held() > 1e-9)) {
        status_->setText("Nothing to flatten.");
        return;
    }
    if (const QString why = flatten_blocker(bracket_id); !why.isEmpty()) {
        status_->setText(why);
        return;
    }
    const QString held = pos.held_text();
    const QString text = QString("Flatten the %1 bracket: cancel its open orders, wait until the broker reports each one done, then "
                                 "review an order that closes the %2 it holds. Nothing is sold until you place that order.")
                             .arg(pos.symbol, held);
    if (!ask || !ask("Flatten", text)) return;
    if (flattening()) return;  // another started while asking
    if (const QString why = flatten_blocker(bracket_id); !why.isEmpty()) {  // the orders or positions changed meanwhile
        status_->setText(why);
        return;
    }
    flatten_id_ = bracket_id;
    flatten_sent_.clear();
    flatten_refused_.clear();
    flatten_deadline_.start(flatten_timeout_ms);
    status_->setText("Flatten: cancelling the bracket's orders…");
    flatten_step();
    rebuild_orders();
}

void ChartWindow::flatten_step() {
    if (flatten_id_.isEmpty() || !ctx_.orders) return;
    auto* svc = ctx_.orders;
    bool open = false;
    for (const auto& ref : svc->bracket_orders(flatten_id_)) {
        const auto* o = svc->order(ref);
        if (!o || !may_fill(*o)) continue;
        open = true;  // working, pending or Unknown (even marked resolved): it may still fill
        if (o->cancellable() && !o->pending_cancel && !flatten_sent_.contains(ref)) {
            flatten_sent_.insert(ref);  // asked once; a refusal is said (dispatch_failed) and the deadline names what is open
            const auto res = svc->cancel(ref);
            if (!res.sent) {
                const auto* r = svc->router(o->broker);
                if (r && r->capabilities().cancel_cancels_bracket) flatten_refused_ = res.message;
                else {
                    stop_flatten(QString("Flatten stopped: a cancel was refused (%1). Nothing was sold.").arg(res.message) + flatten_exits_note());
                    return;
                }
            }
        }
    }
    if (open) return;  // the broker hasn't reported every order done yet
    // Every order of the bracket is done. The close is sized from the broker's positions, once they include the bracket's
    // last fill (they lag executions): until then it waits, and the deadline stops it with nothing sold.
    const auto* e = svc->bracket_leg(flatten_id_, market::BracketRole::Entry);
    if (e) {
        Millis last = 0;
        for (const auto& ref : svc->bracket_orders(flatten_id_))
            if (const auto* o = svc->order(ref))
                for (const auto& [xid, x] : o->executions) last = std::max(last, x.received);
        if (!svc->positions_complete(e->broker) || svc->positions_as_of(e->broker) < last) return;
    }
    const QString id = std::exchange(flatten_id_, QString());
    flatten_deadline_.stop();
    const auto pos = bracket_position(*svc, id);
    // What the bracket holds, no more than the position on its side, less what other closing orders already take.
    double held = 0;
    if (e)
        if (const auto p = svc->position(e->broker, e->account, e->request.instrument.code)) {
            const double same_side = pos.side == market::Side::Buy ? *p : -*p;
            if (same_side > 1e-9)
                held = std::min({pos.held(), same_side, svc->available_to_close(e->broker, e->account, e->request.instrument.code)});
        }
    if (!e || !(held > 1e-9)) {
        status_->setText(pos.held() > 1e-9
                             ? QString("Flatten: the bracket's orders are done, but the account's %1 position doesn't hold what the "
                                       "bracket bought, or other orders already close it. Nothing was opened: check the Portfolio.")
                                       .arg(pos.symbol) +
                                   flatten_exits_note(id)
                             : QString("Flatten: the bracket's orders are done and nothing is left to close."));
        rebuild_orders();
        return;
    }
    TicketRequest t;
    t.instrument = e->request.instrument;
    t.side = pos.side == market::Side::Buy ? TicketRequest::Side::Sell : TicketRequest::Side::Buy;
    t.quantity = held;
    t.broker = e->broker;
    t.account = e->account;
    status_->setText(QString("Flatten: the bracket's orders are done. Review the order that closes %1.").arg(QString::number(held)));
    if (ctx_.open_ticket) ctx_.open_ticket(t);
    rebuild_orders();
}

QString ChartWindow::flatten_exits_note() const { return flatten_exits_note(flatten_id_); }

QString ChartWindow::flatten_exits_note(const QString& id) const {
    if (id.isEmpty() || !ctx_.orders) return {};
    const auto* tp = ctx_.orders->bracket_leg(id, market::BracketRole::TakeProfit);
    const auto* sl = ctx_.orders->bracket_leg(id, market::BracketRole::StopLoss);
    auto gone = [&](const orders::TrackedOrder* o) { return o && o->state == market::OrderState::Cancelled; };
    if (!(bracket_position(*ctx_.orders, id).held() > 1e-9)) return {};
    if (gone(tp) && gone(sl)) return " The take profit and stop loss were cancelled: the position has no exit.";
    if (gone(sl)) return " The stop loss was cancelled: the position has no stop.";
    if (gone(tp)) return " The take profit was cancelled.";
    return {};
}

void ChartWindow::stop_flatten(const QString& why) {
    flatten_id_.clear();
    flatten_deadline_.stop();
    status_->setText(why);
    rebuild_orders();
}

QString ChartWindow::flatten_blocker(const QString& bracket_id) const {
    // Checked before anything is cancelled (B8): what the close could take once this bracket's exits are gone. Other
    // closing orders (another bracket's exits, a working sell) may hold the rest of the position, and cancelling these
    // exits would then leave shares with no exit that the close can't take. Without the broker's positions for this
    // connection there is no knowing: refused, rather than cancelling and waiting through a reconnect.
    auto* svc = ctx_.orders;
    const auto* e = svc ? svc->bracket_leg(bracket_id, market::BracketRole::Entry) : nullptr;
    if (!e) return "Nothing to flatten.";
    const auto pos = bracket_position(*svc, bracket_id);
    const QString& sym = e->request.instrument.code;
    // An order of the bracket that may still fill but can't be cancelled: Flatten could cancel the others and then never
    // finish (an Unknown order, resolved or not, changes only when the broker names it).
    auto role_name = [](const orders::TrackedOrder& o) {
        return o.request.bracket_role == market::BracketRole::Entry        ? QString("entry")
               : o.request.bracket_role == market::BracketRole::TakeProfit ? QString("take profit")
                                                                            : QString("stop loss");
    };
    for (const auto& ref : svc->bracket_orders(bracket_id)) {
        const auto* o = svc->order(ref);
        if (!o || !may_fill(*o) || o->cancellable() || o->pending_cancel) continue;
        if (o->state == market::OrderState::Unknown)
            return QString("Not flattened: the bracket's %1 is Unknown, so Flatten can't cancel it or know when it ends. Nothing was "
                           "cancelled. Check it at the broker (TWS or its website) and in the Orders panel; if it isn't working "
                           "there, close the position from the order ticket.").arg(role_name(*o));
        return QString("Not flattened: the broker hasn't confirmed the bracket's %1 yet. Nothing was cancelled. Try again in a "
                       "moment.").arg(role_name(*o));
    }
    // The close is a new order: one the account can't place now (trading off, a data folder a newer version used) would come
    // after the exits are gone, and leave the position with none (B10).
    if (const auto no = svc->place_refusal(e->broker, e->account))
        return "Not flattened: " + no->text + " Nothing was cancelled.";
    if (!svc->positions_complete(e->broker))
        return "Not flattened: the broker's positions aren't loaded for this connection, so the close can't be sized. Nothing was "
               "cancelled. Try again in a moment.";
    // The close is sized from the positions: they must include the bracket's last fill (they lag executions), and every fill
    // a status reported must have its execution here.
    Millis last = 0;
    bool status_ahead = false;
    for (const auto& ref : svc->bracket_orders(bracket_id))
        if (const auto* o = svc->order(ref)) {
            double seen = 0;
            for (const auto& [xid, x] : o->executions) {
                last = std::max(last, x.received);
                seen += x.qty;
            }
            status_ahead = status_ahead || o->status_filled > seen + 1e-9;
        }
    if (status_ahead || svc->positions_as_of(e->broker) < last)
        return "Not flattened: the broker's positions don't include the bracket's last fill yet, so the close can't be sized. "
               "Nothing was cancelled. Try again in a moment.";
    const auto p = svc->position(e->broker, e->account, sym);
    const double same_side = p ? (pos.side == market::Side::Buy ? *p : -*p) : 0;
    const double need = std::min(pos.held(), std::max(0.0, same_side));
    const double free = svc->available_without_exits(bracket_id);
    if (need > free + 1e-9)
        return QString("Not flattened: other closing orders on %1 (another bracket's exits, or a working order) already hold part "
                       "of the position, so the close could take only %2 of the %3 this bracket holds. Cancelling its exits would "
                       "leave the rest with no exit. Nothing was cancelled: cancel those orders first (the Orders panel lists them).")
            .arg(sym, QString::number(std::max(0.0, free)), QString::number(need));
    return {};
}

void ChartWindow::fill_working_menu(QMenu* m, const QString& ref) {
    if (!ctx_.orders || ref.isEmpty() || ref.startsWith("draft:")) return;
    QString id;
    if (ref.startsWith("position:")) id = ref.mid(9);
    else if (const auto* o = ctx_.orders->order(ref); o && o->app_owned) id = o->request.bracket_id;
    if (id.isEmpty()) return;
    const auto pos = bracket_position(*ctx_.orders, id);
    m->addSection("Bracket · " + pos.symbol);
    m->addAction("Show bracket", [this, id] { show_bracket_card(id); })->setObjectName("bracket_show");
    BracketCard probe;  // the card's own rules for the two actions
    probe.set_bracket(id);
    const bool shown = probe.refresh(*ctx_.orders, view_->price_decimals(), {}, kNaN, {}, flatten_id_ == id);
    auto* c = m->addAction("Cancel exits", [this, id] { cancel_exits(id); });
    c->setObjectName("bracket_cancel_exits");
    c->setEnabled(shown && probe.cancel_exits_button()->isEnabled());
    auto* f = m->addAction(probe.flatten_button()->text(), [this, id] { flatten_bracket(id); });
    f->setObjectName("bracket_flatten");
    f->setEnabled(shown && probe.flatten_button()->isEnabled());
    m->addSeparator();
}

// ---------------------------------------------------------------- bracket drafts (B6)

bool ChartWindow::bracket_allowed(QString* why) const {
    auto no = [why](const QString& w) {
        if (why) *why = w;
        return false;
    };
    if (!ctx_.orders || !ctx_.orders->has_router()) return no("Trading isn't available.");
    if (!in_.valid() || in_.is_option()) return no("Brackets are for stocks.");
    if (!chart::time_aligned(view_->config().type)) return no("Not on Renko or Kagi charts.");
    const QString key = orders_account();
    if (key.isEmpty()) return no("No trading account.");
    const QString broker = key.section('/', 0, 0);
    bool on = false;
    for (const auto& a : ctx_.orders->accounts())
        if (a.key() == key) on = a.enabled && a.on_login;
    if (!on) return no("Trading is off for this account.");
    const auto* r = ctx_.orders->router(broker);
    if (!r || !r->capabilities().brackets) return no("This broker doesn't take bracket orders here.");
    return true;
}

void ChartWindow::fill_bracket_menu(QMenu* m, std::optional<double> price) {
    if (!bracket_allowed()) return;
    const int dec = view_->price_decimals();
    const auto& caps = ctx_.orders->router(orders_account().section('/', 0, 0))->capabilities();
    if (price) {
        const double p = snap_price(*price, {});
        m->addSection("Order at " + QString::number(p, 'f', dec));
        for (const auto side : {market::Side::Buy, market::Side::Sell}) {
            const double mkt = chart_market(ctx_, in_, side, real_bars(view_));
            const auto type = bracket_entry_type(side, p, mkt);
            const bool buy = side == market::Side::Buy;
            const QString where = !std::isfinite(mkt) ? QString() : p < mkt ? QString(" below the market") : p > mkt ? QString(" above the market") : QString(" at the market");
            auto* a = m->addAction(QString("%1 bracket at %2 · %3 entry").arg(buy ? "Buy" : "Sell", QString::number(p, 'f', dec),
                                                                              type == market::OrderType::Stop ? "stop" : "limit"),
                                   [this, side, p, type] { start_bracket(side, p, type); });
            a->setObjectName(buy ? "bracket_buy_at" : "bracket_sell_at");
            a->setData(int(type));
            a->setToolTip(QString(type == market::OrderType::Stop ? "Stop" : "Limit") + " entry" + where);
            // A broker that takes no stop entry in a bracket (Alpaca): offered, greyed, with the reason.
            if (!caps.bracket_entry_types.isEmpty() && !caps.bracket_entry_types.contains(type)) {
                a->setEnabled(false);
                a->setToolTip("This broker doesn't take a bracket with a stop entry");
            }
        }
    } else {
        m->addSection("Bracket");
    }
    for (const auto side : {market::Side::Buy, market::Side::Sell}) {
        const bool buy = side == market::Side::Buy;
        auto* a = m->addAction(QString("%1 bracket at market").arg(buy ? "Buy" : "Sell"), [this, side] { start_bracket(side, std::nullopt); });
        a->setObjectName(buy ? "bracket_buy_market" : "bracket_sell_market");
        a->setData(int(market::OrderType::Market));
    }
    // B10: an option bracket, where the broker holds its exits. Either one buys its option: a call for a rise (the plan's Buy
    // side) or a put for a fall (its Sell side). The items say what is bought, never "Sell", which for an option reads as
    // writing one.
    if (option_brackets_offered(ctx_, orders_account().section('/', 0, 0), in_))
        for (const auto side : {market::Side::Buy, market::Side::Sell}) {
            const bool call = side == market::Side::Buy;
            auto* a = m->addAction(QString::fromUtf8("Buy option bracket · %1").arg(call ? "call" : "put"),
                                   [this, side] { start_option_bracket(side); });
            a->setObjectName(call ? "bracket_call_option" : "bracket_put_option");
        }
    m->addSeparator();
}

void ChartWindow::start_option_bracket(market::Side side) {
    start_bracket(side, std::nullopt);
    if (bracket_ticket_ && !bracket_ticket_->sending()) bracket_ticket_->set_option_mode(true);
}

void ChartWindow::start_bracket(market::Side side, std::optional<double> price, std::optional<market::OrderType> type_shown) {
    if (!bracket_allowed()) return;
    if (bracket_ticket_ && bracket_ticket_->sending()) return;
    if (bracket_ticket_) bracket_ticket_->deleteLater();
    const QString key = orders_account();
    auto* t = new BracketTicket(ctx_, key.section('/', 0, 0), key.section('/', 1), in_, view_);
    bracket_ticket_ = t;
    t->chart_price = [this] { return chart_close(real_bars(view_)); };
    const double mkt = t->market_for(side);
    // The type the menu showed, when it came from the menu: the draft opens as offered.
    const auto type = !price ? market::OrderType::Market : type_shown ? *type_shown : bracket_entry_type(side, *price, mkt);
    const auto atr = chart_atr(real_bars(view_), kBracketAtrLength, tzdata_dir);
    connect(t, &BracketTicket::changed, this, &ChartWindow::rebuild_orders);
    connect(t, &BracketTicket::discarded, this, &ChartWindow::discard_bracket);
    connect(t, &BracketTicket::message, this, [this](const QString& text) { status_->setText(text); });
    connect(t, &BracketTicket::sent, this, [this](const QString& id) {
        // Its orders, so a refusal the router gives later (IB's last check at the write) is said here too (B8).
        placed_refs_.clear();
        if (ctx_.orders)
            for (const auto& ref : ctx_.orders->bracket_orders(id)) placed_refs_.insert(ref);
        discard_bracket();
        if (!orders_refresh_.isActive()) orders_refresh_.start();
    });
    t->start(side, type, price.value_or(kNaN), mkt, atr, BracketDefaults::load(ctx_.user));
    t->adjustSize();
    t->move(8, 30);
    t->show();
    t->raise();
    rebuild_orders();
}

BracketTicket* ChartWindow::bracket_ticket() const { return bracket_ticket_.data(); }

void ChartWindow::discard_bracket() {
    if (!bracket_ticket_ || bracket_ticket_->sending()) return;
    bracket_ticket_->hide();
    bracket_ticket_->deleteLater();
    bracket_ticket_ = nullptr;
    rebuild_orders();
}

void ChartWindow::update_bracket_controls() {
    const bool ok = bracket_allowed();
    if (bracket_btn_) {
        bracket_btn_->setVisible(ok);
        if (!ok && bracket_btn_->isChecked()) bracket_btn_->setChecked(false);
    }
    if (!ok && view_->bracket_tool()) view_->set_bracket_tool(false);
    if (!bracket_ticket_) return;
    // The draft is for one account and one symbol: a change of either, or trading going off, ends it.
    if (ok && bracket_ticket_->account_key() == orders_account() && bracket_ticket_->instrument().id == in_.id) return;
    if (bracket_ticket_->sending()) {
        bracket_ticket_->abandon("The chart's account, symbol or trading changed while the confirmation was open. Nothing was transmitted.");
        if (!orders_refresh_.isActive()) orders_refresh_.start();  // closed once the dialog has gone
        return;
    }
    bracket_ticket_->hide();
    bracket_ticket_->deleteLater();
    bracket_ticket_ = nullptr;  // the caller (rebuild_orders) draws the lines without it
}

void ChartWindow::cancel_from_chart(const QString& order_ref) {
    if (!ctx_.orders) return;
    // As the Orders panel: a broker that cancels the whole bracket with this order says so, and the owner is asked.
    // Only an order this chart shows, as cancellable: a stale click never reaches another order.
    const auto& lines = view_->order_overlay().lines;
    if (!std::any_of(lines.cbegin(), lines.cend(), [&](const chart::OrderLine& l) { return l.order_ref == order_ref && l.cancellable; })) return;
    orders::Draft d;
    d.kind = market::OrderOp::Cancel;
    d.target_ref = order_ref;
    auto notice = [&](const char* code = "bracket.cancel_all") -> QString {
        for (const auto& i : ctx_.orders->validate(d))
            if (i.code == code) return i.text;
        return {};
    };
    const QString asked = notice();
    if (!asked.isEmpty()) {
        if (!ask || !ask("Cancel the whole bracket", asked)) return;  // no way to ask: not sent
        // What it takes may have changed while the question was open (the entry filled): asked again with the new text.
        if (const QString now = notice(); now != asked && (now.isEmpty() || !ask("Cancel the whole bracket", now))) {
            if (now.isEmpty()) status_->setText("Not cancelled: the order changed while you were asked. Try again.");
            return;
        }
    } else if (const QString why = exit_cancel_refusal(order_ref); !why.isEmpty()) {
        status_->setText(why);
        return;
    } else if (const QString q = notice("bracket.exit_alone"); !q.isEmpty()) {
        // An exit cancelled alone after its entry is done: one click no longer takes a position's stop away (B8).
        if (!ask || !ask(q.contains("both exits") ? "Cancel both exits" : "Cancel exit", q)) return;
        if (const QString now = exit_cancel_refusal(order_ref); !now.isEmpty()) {
            status_->setText(now);
            return;
        }
        if (notice("bracket.exit_alone") != q) {
            status_->setText("Not cancelled: the bracket changed while you were asked. Try again.");
            return;
        }
    }
    const auto res = ctx_.orders->cancel(order_ref);
    if (res.sent) cancel_sent_ref_ = order_ref;
    status_->setText(res.sent ? QString("Cancel sent.") : res.message.isEmpty() ? QString("Not cancelled.") : res.message);
}

QString ChartWindow::exit_cancel_refusal(const QString& order_ref) const {
    // A bracket's exit cancelled alone while its entry may still fill: what the entry buys would have no stop (or no
    // target). Refused, as Cancel exits is (B7); the entry's × cancels the bracket whole (B8).
    const auto* o = ctx_.orders ? ctx_.orders->order(order_ref) : nullptr;
    if (!o || !market::is_exit(o->request.bracket_role)) return {};
    const auto* e = ctx_.orders->bracket_leg(o->request.bracket_id, market::BracketRole::Entry);
    if (!e || !may_fill(*e)) return {};
    const bool stop = o->request.bracket_role == market::BracketRole::StopLoss;
    const QString none = stop ? "no stop" : "no target";
    if (e->state == market::OrderState::Unknown)
        return QString("Not cancelled: the entry is Unknown and may still fill, and what it buys would have %1. Check it in the "
                       "Orders panel first.").arg(none);
    if (e->pending_cancel)
        return QString("Not cancelled: the entry's cancel is already out. Once it ends, its exits are cancelled if it bought nothing, "
                       "and stay for what it bought.");
    return QString("Not cancelled: the entry is still working, and what it buys would have %1. Cancel the entry (its ×) to cancel "
                   "the bracket, or drag the %2 to move it.").arg(none, stop ? "stop" : "target");
}

void ChartWindow::update_trades_button() {
    // The mode in the label, as the mock-up: "⇅ Trades · All", "· Today", or "· Off" while the layer is hidden.
    if (!trades_btn_) return;
    const auto* l = trades_layer();
    QString mode = "Off";
    if (l && l->visible) mode = chart::TradesConfig::from_json(l->config).today ? "Today" : "All";
    trades_btn_->setText(QString::fromUtf8("⇅ Trades · ") + mode);
}

void ChartWindow::update_trades_lease() {
    // Held while the layer is shown and the window is shown in its workspace (H4's rule, as the live demand): a chart behind
    // the Trade history view keeps it, a background tab or a closed window doesn't.
    const auto* l = trades_layer();
    const bool want = ctx_.trade_history && l && l->visible && shown_in_workspace();
    if (want == trades_lease_.held()) return;
    if (want) trades_lease_ = ctx_.trade_history->lease();
    else trades_lease_.release();
}

void ChartWindow::rebuild_trades(bool force) {
    auto* svc = ctx_.trade_history;
    const auto* l = trades_layer();
    if (!svc || !l || !in_.valid()) {
        trades_key_.clear();
        trades_on_symbol_ = -1;
        trades_clock_.stop();
        view_->set_trade_overlay({});
        return;
    }
    if (!l->visible) {  // drawn again when shown: the key then tells whether anything changed meanwhile
        trades_clock_.stop();
        return;
    }
    const QString account = trades_account();
    const chart::TradesConfig cfg = chart::TradesConfig::from_json(l->config);
    const bool intraday = interval_intraday(iv_);
    // Unchanged inputs keep the overlay: dragging the layer's opacity or moving it changes none of them. The generation is
    // the one trades() is from: while a worker rebuilds, generation() is already the next, and the changed() that applies
    // it must still rebuild.
    const QString key = QStringList{in_.symbol(), account, QString::fromUtf8(QJsonDocument(cfg.to_json()).toJson(QJsonDocument::Compact)),
                                    intraday ? "intraday" : "daily", QString::number(svc->applied_generation()),
                                    svc->loaded() ? "loaded" : "reading"}
                            .join('\n');
    if (!force && key == trades_key_) return;
    trades_key_ = key;
    ++trades_builds_;
    const trades::Env& env = svc->env();
    trades::ChartTrades sel;
    if (svc->loaded() && !account.isEmpty()) {
        // Today: from the last trading date through the date a fill made now lands on (0016 "For C3": not through(), which
        // stops at the year's end for the YTD timeframe).
        const QDate from = trades::last_trading_date(svc->today(), env);
        const QDate through = env.now ? trades::fill_date(env.now(), env) : svc->through();
        sel = trades::for_underlying(svc->trades(), svc->fills(), in_.symbol(), account,
                                     cfg.today ? trades::ChartMode::Today : trades::ChartMode::All, from, through);
        trades_on_symbol_ = sel.on_symbol;
    } else {
        trades_on_symbol_ = -1;
    }
    ChartTradesEnv e;
    e.to_ny = [this](Millis t) -> qint64 {
        if (ctx_.calendar)
            if (auto z = ctx_.calendar->zone("America/New_York")) return z->utc_to_local(t);
        return t - 5 * 3600000LL;  // no calendar (some tests): Eastern Standard Time
    };
    e.ny_time = env.ny_time;
    e.intraday = intraday;
    e.now = env.now;
    e.broker_name = [this](const QString& b) {
        if (ctx_.brokers)
            if (const auto* en = ctx_.brokers->entry(b)) return en->name;
        return b;
    };
    e.position = [this](const QString& broker, const QString& account, const QString& symbol) -> const portfolio::PositionRow* {
        if (!ctx_.portfolio) return nullptr;
        for (const auto& r : ctx_.portfolio->rows())
            if (r.broker == broker && r.pos.account == account && r.pos.symbol == symbol) return &r;
        return nullptr;
    };
    view_->set_trade_overlay(chart_trades(sel, cfg, e));
    // An open trade's card says how long it has been held: once a minute it is built again (a card-only change keeps the
    // cached chart).
    const auto& o = view_->trade_overlay();
    const bool open = std::any_of(o.trades.cbegin(), o.trades.cend(), [](const chart::OverlayTrade& t) { return t.open; });
    if (!open) trades_clock_.stop();
    else if (!trades_clock_.isActive()) trades_clock_.start();
}

void ChartWindow::fill_trades_menu(QMenu* m) {
    // A menu filled again (the button's, on each show): its old action groups go with its old actions.
    for (auto* g : m->findChildren<QActionGroup*>(QString(), Qt::FindDirectChildrenOnly)) delete g;
    const auto* l = trades_layer();
    if (!l) return;
    const QString lid = l->id;
    const chart::TradesConfig cfg = chart::TradesConfig::from_json(l->config);
    const bool shown = l->visible;
    const bool timed = chart::time_aligned(view_->config().type);
    auto* svc = ctx_.trade_history;
    const QString account = trades_account();
    const QString dot = QString::fromUtf8(" · ");
    auto masked = [](const QString& key) { return base::mask_account(key.mid(key.indexOf('/') + 1)); };
    m->addSection("Trades layer");
    auto note = [m](const QString& text) { m->addAction(text)->setEnabled(false); };
    if (!svc) note("The trade history isn't available");
    else if (!svc->loaded()) note("Reading the trade history…");
    // (Counted when the overlay was last built: only while the layer is shown.)
    else if (shown && !account.isEmpty() && in_.valid() && trades_on_symbol_ == 0)
        note(QString("No %1 trades in %2").arg(in_.symbol(), masked(account)));
    // Off, Today or All: Off is the layer hidden (its eye), so the switches below keep their values.
    auto set_config = [this, lid](const std::function<void(chart::LayerState&, chart::TradesConfig&)>& f) {
        // Choosing what is already chosen changes nothing: no undo point and no unsaved setup.
        if (const auto* x = layer(lid)) {
            chart::LayerState after = *x;
            auto c = chart::TradesConfig::from_json(after.config);
            f(after, c);
            if (after.visible == x->visible && c == chart::TradesConfig::from_json(x->config)) return;
        }
        change([this, lid, f] {
            if (auto* x = layer(lid)) {
                auto c = chart::TradesConfig::from_json(x->config);
                f(*x, c);
                x->config = c.to_json();
            }
        });
    };
    m->addSection("Show trades");
    auto* modes = new QActionGroup(m);
    const struct {
        const char* text;
        int mode;  // 0 off, 1 today, 2 all
        bool on;
    } mode_items[] = {{"Off (hides the layer)", 0, !shown},
                      {"Today (this trading day, and open trades)", 1, shown && cfg.today},
                      {"All", 2, shown && !cfg.today}};
    for (const auto& it : mode_items) {
        auto* a = m->addAction(it.text);
        a->setCheckable(true);
        a->setChecked(it.on);
        a->setActionGroup(modes);
        a->setEnabled(timed);
        a->setObjectName(QString("trades_mode_%1").arg(it.mode));
        connect(a, &QAction::triggered, this, [set_config, mode = it.mode] {
            set_config([mode](chart::LayerState& x, chart::TradesConfig& c) {
                x.visible = mode != 0;
                if (mode != 0) c.today = mode == 1;
            });
        });
    }
    m->addSection("Account" + dot + "every chart");
    if (svc) {
        auto* accounts = new QActionGroup(m);
        for (const auto& a : svc->accounts()) {
            QStringList text;
            if (a.paper == market::PaperFlag::Paper) text << "PAPER";
            else if (a.paper == market::PaperFlag::Live) text << "LIVE";
            text << base::mask_account(a.account);
            QString broker = a.broker;
            if (ctx_.brokers)
                if (const auto* e = ctx_.brokers->entry(a.broker)) broker = e->name;
            text << broker;
            auto* act = m->addAction(text.join(dot));
            act->setCheckable(true);
            act->setChecked(a.key() == account);
            act->setActionGroup(accounts);
            act->setData(a.key());
            connect(act, &QAction::triggered, this, [this, key = a.key()] { choose_trades_account(key); });
        }
        if (svc->loaded() && svc->accounts().isEmpty()) note("No account has trades yet");
    }
    m->addSection("Show");
    const struct {
        const char* text;
        int which;  // 0 stocks, 1 options, 2 lines
        bool on;
    } switches[] = {{"Stock trades", 0, cfg.stocks}, {"Option trades (on the underlying)", 1, cfg.options}, {"Lines (entry → exit)", 2, cfg.lines}};
    for (const auto& it : switches) {
        auto* a = m->addAction(QString::fromUtf8(it.text));
        a->setCheckable(true);
        a->setChecked(it.on);
        a->setEnabled(shown && timed);
        connect(a, &QAction::toggled, this, [set_config, which = it.which](bool on) {
            set_config([which, on](chart::LayerState&, chart::TradesConfig& c) { (which == 0 ? c.stocks : which == 1 ? c.options : c.lines) = on; });
        });
    }
    m->addSection(QString::fromUtf8("Text · labels and P&&L badges"));
    auto* texts = new QActionGroup(m);
    for (const bool hover : {false, true}) {
        auto* a = m->addAction(hover ? "Only on mouseover" : "Always");
        a->setCheckable(true);
        a->setChecked(cfg.text_hover == hover);
        a->setActionGroup(texts);
        a->setEnabled(shown && timed);
        connect(a, &QAction::triggered, this, [set_config, hover] {
            set_config([hover](chart::LayerState&, chart::TradesConfig& c) { c.text_hover = hover; });
        });
    }
    if (!timed) {
        m->addSeparator();
        note("Not shown on Renko or Kagi charts");
    }
}

// ---------------------------------------------------------------- workspace state
QJsonObject ChartWindow::state() const {
    QJsonObject active;
    for (auto it = active_.begin(); it != active_.end(); ++it) active[chart::layer_kind_name(chart::LayerKind(it.key()))] = it.value();
    return QJsonObject{{"id", id_},
                       {"symbol", in_.valid() ? in_.symbol() : QString()},
                       {"interval", interval_name(iv_)},
                       {"session", session_ == SessionMode::Extended ? "extended" : "regular"},
                       {"chart", view_->config().to_json()},
                       {"layers", layers_json(true)},  // the window's layers, drawings included
                       {"active", active},
                       {"dirty", dirty_},
                       {"view", view_->view_state()},
                       {"link", link_},
                       {"layers_panel", layers_btn_->isChecked()},
                       {"live", live_on_}};
}

void ChartWindow::restore(const QJsonObject& o) {
    view_->set_config(chart::ChartConfig::from_json(o["chart"].toObject()));
    type_btn_->setText(chart::chart_type_name(view_->config().type));
    iv_ = interval_from(o["interval"].toString()).value_or(Interval::D1);
    interval_->blockSignals(true);
    interval_->setCurrentIndex(interval_->findData(int(iv_)));
    interval_->blockSignals(false);
    session_ = o["session"].toString() == "extended" ? SessionMode::Extended : SessionMode::Regular;
    session_btn_->blockSignals(true);
    session_btn_->setChecked(session_ == SessionMode::Extended);
    session_btn_->setText(session_ == SessionMode::Extended ? "ETH" : "RTH");
    session_btn_->setEnabled(interval_intraday(iv_));
    session_btn_->blockSignals(false);
    set_link_group(o["link"].toInt());
    live_on_ = o["live"].toBool(true);
    live_btn_->blockSignals(true);
    live_btn_->setChecked(live_on_);
    live_btn_->setText(live_on_ ? "Live" : "Live off");
    live_btn_->blockSignals(false);
    detach_studies();
    if (o.contains("layers")) {
        load_layers_json(o["layers"].toArray());
        active_.clear();
        const auto act = o["active"].toObject();
        for (auto it = act.begin(); it != act.end(); ++it)
            if (const auto* l = layer(it.value().toString())) active_[int(l->kind)] = l->id;
    }
    apply_layers(false);
    view_->restore_view_state(o["view"].toObject());
    view_for_ = 0;
    layers_btn_->setChecked(o["layers_panel"].toBool(false));
    undo_.clear();
    redo_.clear();
    if (auto in = ctx_.master->resolve(o["symbol"].toString())) {
        in_ = Instrument{};
        view_for_ = in->id;
        defer_load_ = !isVisible();  // a background tab loads when first shown
        set_instrument(*in, false);  // a restored window keeps its own layers
    }
    set_dirty(o["dirty"].toBool(false));
}

}  // namespace swa::ui
