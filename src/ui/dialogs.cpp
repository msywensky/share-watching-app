// SPDX-License-Identifier: Apache-2.0
#include "ui/dialogs.hpp"

#include "base/format.hpp"

#include "portfolio/portfolio.hpp"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <tuple>

#include "base/base.hpp"
#include "history/history.hpp"
#include "indicators/indicators.hpp"
#include "market/market.hpp"
#include "market/registry.hpp"
#include "scripting/scripting.hpp"
#include "store/setting_keys.hpp"
#include "trades/round_trips.hpp"
#include "trading/order_service.hpp"
#include "ui/chart_bracket.hpp"
#include "ui/chart_working.hpp"
#include "ui/order_ticket.hpp"
#include "ui/quick_trade.hpp"
#include "ui/ui_font.hpp"
#include "ui/chart_prefs.hpp"

namespace swa::ui {

QPushButton* colour_button(const QColor& c, QWidget* parent) {
    auto* b = new QPushButton(parent);
    b->setObjectName("colourSwatch");
    b->setFixedWidth(60);
    b->setProperty("colour", c);
    auto paint = [b] {
        const QColor col = b->property("colour").value<QColor>();
        // Scoped to this button: an unscoped rule would cascade to anything parented to it.
        b->setStyleSheet(QString("QPushButton#colourSwatch { background-color: %1; border: 1px solid #888; }").arg(col.name(QColor::HexArgb)));
        b->setText(QString::number(int(std::round(col.alphaF() * 100))) + "%");
    };
    paint();
    // toggled() is the "colour changed" signal, also emitted after setting the property in code.
    QObject::connect(b, &QPushButton::toggled, b, paint);
    QObject::connect(b, &QPushButton::clicked, b, [b, paint] {
        // The picker belongs to the window, not the swatch, so it always takes the application's
        // style and palette rather than the swatch's colour.
        const QColor c2 = QColorDialog::getColor(b->property("colour").value<QColor>(), b->window(), "Colour",
                                                 QColorDialog::ShowAlphaChannel);
        if (c2.isValid()) {
            b->setProperty("colour", c2);
            paint();
            Q_EMIT b->toggled(true);
        }
    });
    return b;
}

QColor button_colour(QPushButton* b) { return b->property("colour").value<QColor>(); }

// ================================================================ symbol search
SymbolSearchDialog::SymbolSearchDialog(AppContext& ctx, QWidget* parent, const QString& initial, bool allow_options)
    : QDialog(parent), ctx_(ctx), allow_options_(allow_options) {
    setWindowTitle("Symbol search");
    resize(760, 460);
    auto* v = new QVBoxLayout(this);
    auto* row = new QHBoxLayout();
    query_ = new QLineEdit(initial, this);
    query_->setPlaceholderText(allow_options ? "Ticker, description or OCC option symbol. Wildcards: * and ?  (e.g. AAPL, BRK.B, Vanguard*)"
                                             : "Ticker or description. Wildcards: * and ?  (e.g. AAPL, BRK.B, Vanguard*)");
    type_ = new QComboBox(this);
    type_->addItem("Any kind", QString());
    type_->addItem("Stock", QString("stock"));
    type_->addItem("ETF", QString("etf"));
    if (allow_options) type_->addItem("Option", QString("option"));
    row->addWidget(query_, 1);
    row->addWidget(type_);
    v->addLayout(row);
    table_ = new QTableWidget(0, 5, this);
    table_->setHorizontalHeaderLabels({"Symbol", "Description", "Kind", "Listing", "Currency"});
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    v->addWidget(table_, 1);
    preview_ = new QLabel(this);
    status_ = new QLabel(this);
    status_->setStyleSheet("color: gray");
    v->addWidget(preview_);
    v->addWidget(status_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, [this] {
        const int r = table_->currentRow();
        if (r >= 0 && r < results_.size()) {
            selected_ = results_[r];
            accept();
        }
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int r, int) {
        if (r >= 0 && r < results_.size()) {
            selected_ = results_[r];
            accept();
        }
    });
    connect(table_, &QTableWidget::currentCellChanged, this, [this] { update_preview(); });
    debounce_.setSingleShot(true);
    debounce_.setInterval(400);
    connect(&debounce_, &QTimer::timeout, this, &SymbolSearchDialog::run_search);
    connect(query_, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
    connect(type_, &QComboBox::currentIndexChanged, this, [this] { debounce_.start(); });
    if (!initial.isEmpty()) debounce_.start(10);
    else {
        query_->setText("*");
        run_search();
    }
}

void SymbolSearchDialog::run_search() {
    const QString q = query_->text().trimmed();
    if (q.isEmpty()) return;
    const int gen = ++generation_;
    status_->setText("Searching…");
    const QString kind = type_->currentData().toString();
    ctx_.master->search(q, 50, kind, [this, gen](QVector<Instrument> r, bool final) {
        if (gen != generation_) return;
        show_results(r, final);
    });
}

void SymbolSearchDialog::show_results(const QVector<Instrument>& found, bool final) {
    QVector<Instrument> r;
    for (const auto& in : found)
        if (allow_options_ || !in.is_option()) r.push_back(in);
    results_ = r;
    table_->setRowCount(r.size());
    for (int i = 0; i < r.size(); ++i) {
        const auto& in = r[i];
        const QStringList cells = {in.display_name(), in.name, kind_name(in.kind), in.primary_exchange, in.currency};
        for (int c = 0; c < cells.size(); ++c) table_->setItem(i, c, new QTableWidgetItem(cells[c]));
    }
    if (!r.isEmpty()) table_->selectRow(0);
    status_->setText(final ? QString("%1 result(s)").arg(r.size()) : QString("%1 local result(s); searching the provider…").arg(r.size()));
}

void SymbolSearchDialog::update_preview() {
    const int row = table_->currentRow();
    if (row < 0 || row >= results_.size()) {
        preview_->clear();
        return;
    }
    const auto& in = results_[row];
    QString text = in.symbol() + " — " + in.name;
    const qint64 sid = ctx_.history ? ctx_.history->series_id(in, SourceInterval::D1, false) : 0;
    if (auto b = sid ? ctx_.market->last_bar(sid) : std::nullopt)
        text += QString("   last close %1 %2 (%3)").arg(fmt::price(b->c, -1), in.currency,
                                                        QDateTime::fromMSecsSinceEpoch(b->t).date().toString(Qt::ISODate));
    else text += "   (no stored price yet)";
    if (in.synthetic) text += "   [synthetic demo instrument]";
    preview_->setText(text);
}

// ================================================================ indicator catalogue
IndicatorCatalogDialog::IndicatorCatalogDialog(AppContext& ctx, QWidget* parent) : QDialog(parent), ctx_(ctx) {
    setWindowTitle("Add indicator");
    resize(640, 420);
    auto* v = new QVBoxLayout(this);
    filter_ = new QLineEdit(this);
    filter_->setPlaceholderText("Search indicators");
    v->addWidget(filter_);
    table_ = new QTableWidget(0, 4, this);
    table_->setHorizontalHeaderLabels({"Indicator", "Category", "Source", "Status"});
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    v->addWidget(table_, 1);
    auto* row = new QHBoxLayout();
    auto* create = new QPushButton("New indicator…", this);
    auto* edit = new QPushButton("Edit script", this);
    row->addWidget(create);
    row->addWidget(edit);
    row->addStretch();
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    bb->button(QDialogButtonBox::Ok)->setText("Add");
    row->addWidget(bb);
    v->addLayout(row);
    connect(filter_, &QLineEdit::textChanged, this, &IndicatorCatalogDialog::refresh);
    auto pick = [this] {
        const int r = table_->currentRow();
        if (r < 0 || !(table_->item(r, 0)->flags() & Qt::ItemIsEnabled)) return;  // locked out by the plan
        selected_ = table_->item(r, 0)->data(Qt::UserRole).toString();
        accept();
    };
    connect(bb, &QDialogButtonBox::accepted, this, pick);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(table_, &QTableWidget::cellDoubleClicked, this, pick);
    connect(edit, &QPushButton::clicked, this, [this] {
        const int r = table_->currentRow();
        if (r >= 0 && ctx_.open_script) ctx_.open_script(table_->item(r, 0)->data(Qt::UserRole).toString());
    });
    connect(create, &QPushButton::clicked, this, [this] {
        NewIndicatorDialog d(this);
        if (d.exec() != QDialog::Accepted) return;
        QString err;
        auto s = ctx_.scripts->create(d.name(), d.template_name(), &err);
        if (!s) {
            QMessageBox::warning(this, "New indicator", err);
            return;
        }
        if (ctx_.rebuild_script) ctx_.rebuild_script(s->id);
        if (ctx_.open_script) ctx_.open_script(s->id);
        refresh();
    });
    connect(ctx_.scripts, &scripting::ScriptRegistry::changed, this, &IndicatorCatalogDialog::refresh);
    refresh();
}

void IndicatorCatalogDialog::refresh() {
    const QString f = filter_->text().trimmed();
    table_->setRowCount(0);
    for (const auto& s : ctx_.scripts->scripts()) {
        if (!f.isEmpty() && !s.name.contains(f, Qt::CaseInsensitive) && !s.id.contains(f, Qt::CaseInsensitive)) continue;
        const int r = table_->rowCount();
        table_->insertRow(r);
        auto* name = new QTableWidgetItem(s.name);
        name->setData(Qt::UserRole, s.id);
        table_->setItem(r, 0, name);
        auto desc = ctx_.indicators->script_descriptor(s.id);
        table_->setItem(r, 1, new QTableWidgetItem(desc ? QString::fromStdString(desc->hints.category) : QString("-")));
        table_->setItem(r, 2, new QTableWidgetItem(s.builtin ? "built-in script" : "my script"));
        QString st = ctx_.builds->busy(s.id) ? "building…" : desc ? "ready" : "not built";
        table_->setItem(r, 3, new QTableWidgetItem(st));
        if (st.startsWith("needs intraday")) table_->item(r, 3)->setFlags(Qt::NoItemFlags);
    }
    for (int r = 0; r < table_->rowCount(); ++r)
        if (table_->item(r, 0)->flags() & Qt::ItemIsSelectable) {
            table_->selectRow(r);
            break;
        }
}

NewIndicatorDialog::NewIndicatorDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle("New indicator");
    auto* f = new QFormLayout(this);
    name_ = new QLineEdit("My indicator", this);
    tpl_ = new QComboBox(this);
    tpl_->addItem("Overlay line", "overlay");
    tpl_->addItem("Oscillator in own pane", "oscillator");
    tpl_->addItem("Blank", "blank");
    f->addRow("Name", name_);
    f->addRow("Template", tpl_);
    f->addRow(new QLabel("Tip: \"Copy of built-in\" is available through Edit script → Duplicate on any built-in.", this));
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}
QString NewIndicatorDialog::name() const { return name_->text().trimmed().isEmpty() ? QString("My indicator") : name_->text().trimmed(); }
QString NewIndicatorDialog::template_name() const { return tpl_->currentData().toString(); }

// ================================================================ layer settings
LayerSettingsDialog::LayerSettingsDialog(const chart::LayerState& layer, const trading::chart::StudyDescriptor* desc,
                                         const QJsonObject& saved_default, QWidget* parent)
    : QDialog(parent), layer_(layer), desc_(desc), saved_default_(saved_default) {
    setWindowTitle("Settings: " + layer.name);
    resize(460, 520);
    style_ = layer.style;
    auto* v = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);
    auto* inputs = new QWidget();
    auto* inputs_form = new QFormLayout(inputs);
    build_inputs(inputs_form);
    auto* scroll = new QScrollArea();
    scroll->setWidget(inputs);
    scroll->setWidgetResizable(true);
    tabs->addTab(scroll, "Inputs");
    auto* style = new QWidget();
    auto* style_form = new QFormLayout(style);
    build_style(style_form);
    tabs->addTab(style, "Style");
    auto* vis = new QWidget();
    auto* vis_form = new QFormLayout(vis);
    auto* visible = new QCheckBox("Visible", vis);
    visible->setChecked(layer_.visible);
    // Opacity, z-order and lock belong to the layer holding this indicator (layer manager).
    auto* name = new QLineEdit(layer_.name, vis);
    vis_form->addRow("Name", name);
    vis_form->addRow(visible);
    tabs->addTab(vis, "Visibility");
    v->addWidget(tabs);
    error_ = new QLabel(this);
    error_->setStyleSheet("color: #ef5350");
    error_->setWordWrap(true);
    v->addWidget(error_);
    auto* row = new QHBoxLayout();
    // Defaults menu (like commercial apps'): reset, or save these settings for new instances.
    auto* defaults = new QPushButton("Defaults", this);
    auto* dm = new QMenu(defaults);
    dm->addAction("Reset settings", this, [this] {
        load_values({}, {});
        debounce_.start();
    })->setToolTip("The script's own defaults");
    auto* apply_saved = dm->addAction("Apply saved default", this, [this] {
        load_values(saved_default_["inputs"].toObject(), saved_default_["style"].toObject());
        debounce_.start();
    });
    dm->addSeparator();
    dm->addAction("Save as default", this, [this] {
        collect();
        saved_default_ = QJsonObject{{"inputs", layer_.inputs}, {"style", layer_.style}};
        Q_EMIT save_default(saved_default_);
    })->setToolTip("New instances of this indicator start with these settings");
    auto* forget = dm->addAction("Remove saved default", this, [this] {
        saved_default_ = {};
        Q_EMIT save_default({});
    });
    connect(dm, &QMenu::aboutToShow, this, [this, apply_saved, forget] {
        apply_saved->setEnabled(!saved_default_.isEmpty());
        forget->setEnabled(!saved_default_.isEmpty());
    });
    defaults->setMenu(dm);
    row->addWidget(defaults);
    row->addStretch();
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    row->addWidget(bb);
    v->addLayout(row);
    debounce_.setSingleShot(true);
    debounce_.setInterval(300);
    auto apply_now = [this, visible, name] {
        layer_.visible = visible->isChecked();
        layer_.name = name->text();
        collect();
    };
    connect(&debounce_, &QTimer::timeout, this, apply_now);
    connect(visible, &QCheckBox::toggled, this, [this] { debounce_.start(); });
    connect(name, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
    connect(bb, &QDialogButtonBox::accepted, this, [this, apply_now] {
        if (debounce_.isActive()) {  // apply what is still waiting for the preview
            debounce_.stop();
            apply_now();
        }
        if (!error_->text().isEmpty()) return;  // invalid values stay open for correction
        accept();
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void LayerSettingsDialog::load_values(const QJsonObject& inputs, const QJsonObject& style) {
    if (desc_) {
        for (const auto& in : desc_->inputs) {
            const QString key = QString::fromStdString(in.key);
            QWidget* w = input_widgets_.value(key);
            const QJsonValue cur = inputs.value(key);
            const auto& d = in.default_value;
            if (auto* sb = qobject_cast<QSpinBox*>(w)) sb->setValue(cur.isDouble() ? cur.toInt() : int(d.get<std::int64_t>()));
            else if (auto* ds = qobject_cast<QDoubleSpinBox*>(w)) ds->setValue(cur.isDouble() ? cur.toDouble() : d.get<double>());
            else if (auto* cb = qobject_cast<QCheckBox*>(w)) cb->setChecked(cur.isBool() ? cur.toBool() : d.get<bool>());
            else if (auto* co = qobject_cast<QComboBox*>(w))
                co->setCurrentIndex(std::max(0, co->findData(cur.isString() ? cur.toString() : QString::fromStdString(d.get<std::string>()))));
            else if (auto* dt = qobject_cast<QDateTimeEdit*>(w))
                dt->setDateTime(QDateTime::fromMSecsSinceEpoch(cur.isDouble() ? qint64(cur.toDouble()) : d.get<std::int64_t>()));
            else if (auto* le = qobject_cast<QLineEdit*>(w))
                le->setText(cur.isString() ? cur.toString() : QString::fromStdString(d.is_string() ? d.get<std::string>() : d.dump()));
            else if (auto* pb = qobject_cast<QPushButton*>(w)) {
                const QString hex = cur.isString() ? cur.toString() : QString::fromStdString(d.get<std::string>());
                QColor c(hex.left(7));
                if (hex.size() == 9) c.setAlpha(hex.mid(7, 2).toInt(nullptr, 16));
                pb->setProperty("colour", c);
                Q_EMIT pb->toggled(true);
            }
        }
        const QJsonObject plots = style["plots"].toObject();
        for (const auto& pd : desc_->plots) {
            const QString id = QString::number(pd.id.value());
            if (!style_rows_.contains(id)) continue;
            const auto& r = style_rows_[id];
            const QJsonObject o = plots[id].toObject();
            QColor c(o["color"].toString());
            if (!c.isValid()) c = QColor(pd.color.r, pd.color.g, pd.color.b, pd.color.a);
            r.visible->setChecked(o["visible"].toBool(pd.visible));
            r.width->setValue(o["width"].toDouble(pd.line_width));
            r.colour->setProperty("colour", c);
            Q_EMIT r.colour->toggled(true);
        }
    }
    style_ = style;
}

void LayerSettingsDialog::build_inputs(QFormLayout* form) {
    if (!desc_ || desc_->inputs.empty()) {
        form->addRow(new QLabel(desc_ ? "This indicator has no inputs." : "The indicator is not loaded yet.", this));
        return;
    }
    QString group;
    for (const auto& in : desc_->inputs) {
        const QString key = QString::fromStdString(in.key);
        const QString label = QString::fromStdString(in.label);
        const QString type = QString::fromStdString(in.type);
        const QString g = QString::fromStdString(in.group);
        if (g != group) {
            group = g;
            auto* h = new QLabel("<b>" + g.toHtmlEscaped() + "</b>", this);
            form->addRow(h);
        }
        const QJsonValue cur = layer_.inputs.contains(key) ? layer_.inputs[key] : QJsonValue();
        QWidget* w = nullptr;
        if (type == "bool") {
            auto* cb = new QCheckBox(this);
            cb->setChecked(cur.isBool() ? cur.toBool() : in.default_value.get<bool>());
            connect(cb, &QCheckBox::toggled, this, [this] { debounce_.start(); });
            w = cb;
        } else if (type == "int") {
            auto* sb = new QSpinBox(this);
            sb->setRange(in.min.has_value() ? int(in.min.value()) : -1000000, in.max.has_value() ? int(in.max.value()) : 1000000);
            sb->setSingleStep(in.step.has_value() ? std::max(1, int(in.step.value())) : 1);
            sb->setValue(cur.isDouble() ? cur.toInt() : int(in.default_value.get<std::int64_t>()));
            connect(sb, &QSpinBox::valueChanged, this, [this] { debounce_.start(); });
            w = sb;
        } else if (type == "float") {
            auto* ds = new QDoubleSpinBox(this);
            ds->setDecimals(4);
            ds->setRange(in.min.has_value() ? in.min.value() : -1e12, in.max.has_value() ? in.max.value() : 1e12);
            ds->setSingleStep(in.step.has_value() ? in.step.value() : 0.1);
            ds->setValue(cur.isDouble() ? cur.toDouble() : in.default_value.get<double>());
            connect(ds, &QDoubleSpinBox::valueChanged, this, [this] { debounce_.start(); });
            w = ds;
        } else if (type == "enum" || type == "source") {
            auto* co = new QComboBox(this);
            for (const auto& [k, l] : in.options) co->addItem(QString::fromStdString(l), QString::fromStdString(k));
            const QString val = cur.isString() ? cur.toString() : QString::fromStdString(in.default_value.get<std::string>());
            co->setCurrentIndex(std::max(0, co->findData(val)));
            connect(co, &QComboBox::currentIndexChanged, this, [this] { debounce_.start(); });
            w = co;
        } else if (type == "color") {
            const QString hex = cur.isString() ? cur.toString() : QString::fromStdString(in.default_value.get<std::string>());
            QColor c(hex.left(7));
            if (hex.size() == 9) c.setAlpha(hex.mid(7, 2).toInt(nullptr, 16));
            auto* pb = colour_button(c, this);
            connect(pb, &QPushButton::toggled, this, [this] { debounce_.start(); });
            w = pb;
        } else if (type == "datetime") {
            auto* dt = new QDateTimeEdit(this);
            dt->setCalendarPopup(true);
            dt->setDisplayFormat("yyyy-MM-dd HH:mm");
            const qint64 ms = cur.isDouble() ? qint64(cur.toDouble()) : in.default_value.get<std::int64_t>();
            dt->setDateTime(QDateTime::fromMSecsSinceEpoch(ms));
            connect(dt, &QDateTimeEdit::dateTimeChanged, this, [this] { debounce_.start(); });
            w = dt;
        } else {
            auto* le = new QLineEdit(this);
            le->setText(cur.isString() ? cur.toString()
                                       : QString::fromStdString(in.default_value.is_string() ? in.default_value.get<std::string>()
                                                                                             : in.default_value.dump()));
            connect(le, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
            w = le;
        }
        if (!in.tooltip.empty()) w->setToolTip(QString::fromStdString(in.tooltip));
        input_widgets_[key] = w;
        input_types_[key] = type;
        form->addRow(label, w);
    }
}

void LayerSettingsDialog::build_style(QFormLayout* form) {
    if (!desc_) return;
    QJsonObject plots = style_["plots"].toObject();
    for (const auto& pd : desc_->plots) {
        const QString id = QString::number(pd.id.value());
        const QJsonObject o = plots[id].toObject();
        auto* row = new QWidget(this);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        auto* vis = new QCheckBox(row);
        vis->setChecked(o["visible"].toBool(pd.visible));
        QColor c(o["color"].toString());
        if (!c.isValid()) c = QColor(pd.color.r, pd.color.g, pd.color.b, pd.color.a);
        auto* col = colour_button(c, row);
        auto* width = new QDoubleSpinBox(row);
        width->setRange(0.5, 8);
        width->setSingleStep(0.5);
        width->setValue(o["width"].toDouble(pd.line_width));
        h->addWidget(vis);
        h->addWidget(col);
        h->addWidget(width);
        h->addStretch();
        form->addRow(QString::fromStdString(pd.title) + (pd.is_level ? " (level)" : ""), row);
        style_rows_[id] = StyleRow{vis, col, width};
        auto update = [this, id, vis, col, width] {
            QJsonObject ps = style_["plots"].toObject();
            ps[id] = QJsonObject{{"visible", vis->isChecked()}, {"color", button_colour(col).name(QColor::HexArgb)}, {"width", width->value()}};
            style_["plots"] = ps;
            debounce_.start();
        };
        connect(vis, &QCheckBox::toggled, this, update);
        connect(col, &QPushButton::toggled, this, update);
        connect(width, &QDoubleSpinBox::valueChanged, this, update);
    }
}

void LayerSettingsDialog::collect() {
    QJsonObject in;
    QString errors;
    for (auto it = input_widgets_.begin(); it != input_widgets_.end(); ++it) {
        const QString type = input_types_.value(it.key());
        QWidget* w = it.value();
        if (auto* sb = qobject_cast<QSpinBox*>(w)) in[it.key()] = sb->value();
        else if (auto* ds = qobject_cast<QDoubleSpinBox*>(w)) in[it.key()] = ds->value();
        else if (auto* cb = qobject_cast<QCheckBox*>(w)) in[it.key()] = cb->isChecked();
        else if (auto* co = qobject_cast<QComboBox*>(w)) in[it.key()] = co->currentData().toString();
        else if (auto* dt = qobject_cast<QDateTimeEdit*>(w)) in[it.key()] = double(dt->dateTime().toMSecsSinceEpoch());
        else if (auto* pb = qobject_cast<QPushButton*>(w)) {
            const QColor c = button_colour(pb);
            in[it.key()] = QString("#%1%2%3%4").arg(c.red(), 2, 16, QChar('0')).arg(c.green(), 2, 16, QChar('0'))
                               .arg(c.blue(), 2, 16, QChar('0')).arg(c.alpha(), 2, 16, QChar('0')).toUpper();
        } else if (auto* le = qobject_cast<QLineEdit*>(w)) {
            if (type == "session") {
                const auto doc = QJsonDocument::fromJson(le->text().toUtf8());
                if (!doc.isObject()) {
                    errors += "Session input '" + it.key() + "' must be JSON; ";
                    continue;
                }
                in[it.key()] = doc.object();
            } else {
                in[it.key()] = le->text();
            }
        }
    }
    error_->setText(errors);
    if (!errors.isEmpty()) return;  // invalid values are shown and never applied
    layer_.inputs = in;
    layer_.style = style_;
    Q_EMIT applied(layer_);
}

// ================================================================ chart config
ChartConfigDialog::ChartConfigDialog(const chart::ChartConfig& c, SessionMode session, bool intraday, QWidget* parent)
    : QDialog(parent), base_(c) {
    setWindowTitle("Chart settings");
    auto* f = new QFormLayout(this);
    type_ = new QComboBox(this);
    for (auto t : chart::all_chart_types()) type_->addItem(chart::chart_type_name(t), chart::chart_type_key(t));
    type_->setCurrentIndex(type_->findData(chart::chart_type_key(c.type)));
    f->addRow("Type", type_);
    renko_box_ = new QDoubleSpinBox(this);
    renko_box_->setRange(0, 1e9);
    renko_box_->setDecimals(4);
    renko_box_->setSpecialValueText("ATR-based");
    renko_box_->setValue(c.renko_box);
    renko_atr_ = new QSpinBox(this);
    renko_atr_->setRange(1, 500);
    renko_atr_->setValue(c.renko_atr);
    renko_hl_ = new QCheckBox("Use high/low", this);
    renko_hl_->setChecked(c.renko_high_low);
    f->addRow("Renko box size", renko_box_);
    f->addRow("Renko ATR length", renko_atr_);
    f->addRow("", renko_hl_);
    kagi_pct_ = new QDoubleSpinBox(this);
    kagi_pct_->setRange(0.1, 50);
    kagi_pct_->setSuffix(" %");
    kagi_pct_->setValue(c.kagi_pct);
    kagi_amount_ = new QDoubleSpinBox(this);
    kagi_amount_->setRange(0, 1e9);
    kagi_amount_->setDecimals(4);
    kagi_amount_->setSpecialValueText("use %");
    kagi_amount_->setValue(c.kagi_amount);
    f->addRow("Kagi reversal", kagi_pct_);
    f->addRow("Kagi fixed reversal", kagi_amount_);
    ind_on_chart_ = new QCheckBox("Indicators use Heikin Ashi values (\"use chart data\")", this);
    ind_on_chart_->setChecked(c.indicators_on_chart_data);
    f->addRow("", ind_on_chart_);
    source_ = new QComboBox(this);
    source_->addItems({"close", "open", "high", "low", "hl2", "hlc3", "ohlc4"});
    source_->setCurrentText(c.line_source);
    f->addRow("Line source", source_);
    for (const auto& [key, label, col] : std::vector<std::tuple<QString, QString, QColor>>{
             {"up", "Up colour", c.up}, {"down", "Down colour", c.down}, {"wick_up", "Wick up", c.wick_up},
             {"wick_down", "Wick down", c.wick_down}, {"border_up", "Border up", c.border_up},
             {"border_down", "Border down", c.border_down}, {"line", "Line colour", c.line}}) {
        auto* b = colour_button(col, this);
        colours_[key] = b;
        f->addRow(label, b);
    }
    session_ = new QComboBox(this);
    session_->addItems({"Regular", "Extended"});
    session_->setCurrentIndex(session == SessionMode::Extended ? 1 : 0);
    session_->setEnabled(intraday);
    f->addRow("Session", session_);
    last_line_ = new QCheckBox("Last-price line", this);
    last_line_->setChecked(c.last_price_line);
    prev_close_ = new QCheckBox("Previous-close line", this);
    prev_close_->setChecked(c.prev_close_line);
    extended_line_ = new QCheckBox("Pre/post-market price line", this);
    extended_line_->setToolTip("A dotted line at the latest pre-market or after-hours price. Its Pre or Post tag on the price "
                               "axis shows either way.");
    extended_line_->setChecked(c.extended_price_line);
    f->addRow(last_line_);
    f->addRow(prev_close_);
    f->addRow(extended_line_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

chart::ChartConfig ChartConfigDialog::config() const {
    chart::ChartConfig c = base_;
    c.type = chart::chart_type_from(type_->currentData().toString()).value_or(chart::ChartType::Candles);
    c.renko_box = renko_box_->value();
    c.renko_atr = renko_atr_->value();
    c.renko_high_low = renko_hl_->isChecked();
    c.kagi_pct = kagi_pct_->value();
    c.kagi_amount = kagi_amount_->value();
    c.indicators_on_chart_data = ind_on_chart_->isChecked();
    c.line_source = source_->currentText();
    c.up = button_colour(colours_["up"]);
    c.down = button_colour(colours_["down"]);
    c.wick_up = button_colour(colours_["wick_up"]);
    c.wick_down = button_colour(colours_["wick_down"]);
    c.border_up = button_colour(colours_["border_up"]);
    c.border_down = button_colour(colours_["border_down"]);
    c.line = button_colour(colours_["line"]);
    c.last_price_line = last_line_->isChecked();
    c.prev_close_line = prev_close_->isChecked();
    c.extended_price_line = extended_line_->isChecked();
    return c;
}
SessionMode ChartConfigDialog::session() const { return session_->currentIndex() == 1 ? SessionMode::Extended : SessionMode::Regular; }

// ================================================================ trigger rule
// ================================================================ fill
FillDialog::FillDialog(const QVector<FillLineChoice>& lines, const QJsonObject& fill, const QString& name, QWidget* parent)
    : QDialog(parent), lines_(lines) {
    setWindowTitle("Fill");
    auto* f = new QFormLayout(this);
    name_ = new QLineEdit(name.isEmpty() ? QString("Fill") : name, this);
    f->addRow("Name", name_);
    centre_ = new QComboBox(this);
    outlier_ = new QComboBox(this);
    for (int i = 0; i < lines_.size(); ++i) {
        centre_->addItem(lines_[i].label, i);
        outlier_->addItem(lines_[i].label, i);
    }
    auto pick = [this](QComboBox* box, const QJsonObject& ref, int fallback) {
        int at = fallback;
        for (int i = 0; i < lines_.size(); ++i)
            if (lines_[i].item == ref["item"].toString() && lines_[i].plot == quint64(ref["plot"].toDouble())) at = i;
        box->setCurrentIndex(std::clamp(at, 0, std::max(0, int(lines_.size()) - 1)));
    };
    pick(centre_, fill["centre"].toObject(), 0);
    // A sensible first outlier: another line in the centre's pane.
    int other = lines_.size() > 1 ? 1 : 0;
    for (int i = 0; i < lines_.size(); ++i)
        if (i != centre_->currentIndex() && !lines_.isEmpty() && lines_[i].pane == lines_[centre_->currentIndex()].pane) {
            other = i;
            break;
        }
    pick(outlier_, fill["outlier"].toObject(), other);
    f->addRow("Centre line", centre_);
    f->addRow("Outlier line", outlier_);
    auto colour = [](const QJsonValue& v, QColor fallback) {
        const QColor c(v.toString());
        return c.isValid() ? c : fallback;
    };
    above_ = colour_button(colour(fill["above"], QColor(76, 175, 80, 64)), this);
    below_ = colour_button(colour(fill["below"], QColor(242, 54, 69, 64)), this);
    above_->setToolTip("Where the outlier is above the centre line (set opacity to 0% for no fill)");
    below_->setToolTip("Where the outlier is below the centre line (set opacity to 0% for no fill)");
    f->addRow("Outlier above centre", above_);
    f->addRow("Outlier below centre", below_);
    auto* note = new QLabel("The fill is drawn under the lines, so it never covers them.", this);
    note->setStyleSheet("color: gray");
    f->addRow(note);
    error_ = new QLabel(this);
    error_->setStyleSheet("color: #ef5350");
    f->addRow(error_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    ok_ = bb->button(QDialogButtonBox::Ok);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(centre_, &QComboBox::currentIndexChanged, this, &FillDialog::validate);
    connect(outlier_, &QComboBox::currentIndexChanged, this, &FillDialog::validate);
    validate();
}

void FillDialog::validate() {
    QString err;
    if (lines_.size() < 2) err = "Add at least two lines first (or an indicator with levels).";
    else if (centre_->currentIndex() == outlier_->currentIndex()) err = "Choose two different lines.";
    else if (lines_[centre_->currentIndex()].pane != lines_[outlier_->currentIndex()].pane)
        err = "Both lines must be in the same pane.";
    error_->setText(err);
    ok_->setEnabled(err.isEmpty());
}

QJsonObject FillDialog::fill() const {
    auto ref = [this](QComboBox* box) {
        const auto& l = lines_.value(box->currentIndex());
        return QJsonObject{{"item", l.item}, {"plot", double(l.plot)}};
    };
    return QJsonObject{{"centre", ref(centre_)}, {"outlier", ref(outlier_)},
                       {"above", button_colour(above_).name(QColor::HexArgb)}, {"below", button_colour(below_).name(QColor::HexArgb)}};
}

QString FillDialog::name() const { return name_->text().trimmed().isEmpty() ? QString("Fill") : name_->text().trimmed(); }

TriggerRuleDialog::TriggerRuleDialog(const chart::TriggerRule& r, const QVector<PlotChoice>& plots,
                                     const QVector<QPair<QString, QString>>& alert_sources, QWidget* parent)
    : QDialog(parent), plots_(plots), color_(r.color) {
    setWindowTitle("Trigger");
    auto* f = new QFormLayout(this);
    name_ = new QLineEdit("Trigger", this);
    f->addRow("Name", name_);
    source_ = new QComboBox(this);
    source_->addItem("Rule built here", "rule");
    source_->addItem("Alert condition of an indicator", "alert");
    source_->setCurrentIndex(r.source == "alert" ? 1 : 0);
    f->addRow("Source", source_);
    alert_ = new QComboBox(this);
    for (const auto& [k, l] : alert_sources) alert_->addItem(l, k);
    if (!r.alert_layer.isEmpty()) alert_->setCurrentIndex(std::max(0, alert_->findData(r.alert_layer + "|" + r.alert_key)));
    f->addRow("Alert condition", alert_);
    f->addRow("A", operand_editor(r.a, a_kind_, a_choice_, a_value_));
    op_ = new QComboBox(this);
    for (int i = 0; i <= int(chart::TriggerOp::OutsideRange); ++i)
        op_->addItem(chart::trigger_op_name(chart::TriggerOp(i)), chart::trigger_op_key(chart::TriggerOp(i)));
    op_->setCurrentIndex(op_->findData(chart::trigger_op_key(r.op)));
    f->addRow("Operator", op_);
    f->addRow("B", operand_editor(r.b, b_kind_, b_choice_, b_value_));
    f->addRow("B2 (range end)", operand_editor(r.b2, b2_kind_, b2_choice_, b2_value_));
    freq_ = new QComboBox(this);
    freq_->addItem("Once per bar close (confirmed bars)", "once_per_bar_close");
    freq_->addItem("Once per bar (also the live bar, intrabar)", "once_per_bar");
    freq_->setCurrentIndex(std::max(0, freq_->findData(r.frequency)));
    f->addRow("Frequency", freq_);
    marker_ = new QComboBox(this);
    marker_->addItems({"triangle_up", "triangle_down", "circle", "square", "diamond", "flag", "cross", "xcross"});
    marker_->setCurrentText(r.marker);
    f->addRow("Marker", marker_);
    pos_ = new QComboBox(this);
    pos_->addItems({"below", "above", "price"});
    pos_->setCurrentText(r.position);
    f->addRow("Position", pos_);
    colour_ = colour_button(r.color, this);
    f->addRow("Colour", colour_);
    background_ = new QCheckBox("Background band while the condition holds", this);
    background_->setChecked(r.background);
    label_ = new QCheckBox("Label", this);
    label_->setChecked(r.label);
    notify_ = new QCheckBox("Desktop notification for live confirmed triggers", this);
    notify_->setChecked(r.notify);
    sound_ = new QCheckBox("Sound", this);
    sound_->setChecked(r.sound);
    f->addRow(background_);
    f->addRow(label_);
    f->addRow(notify_);
    f->addRow(sound_);
    message_ = new QLineEdit(r.message, this);
    message_->setToolTip("Placeholders: {{ticker}} {{close}} {{time}} {{interval}}");
    f->addRow("Message", message_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

QWidget* TriggerRuleDialog::operand_editor(const chart::Operand& o, QComboBox*& kind, QComboBox*& choice, QDoubleSpinBox*& value) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    kind = new QComboBox(w);
    kind->addItem("Price field", "price");
    kind->addItem("Indicator plot", "plot");
    kind->addItem("Constant", "const");
    kind->setCurrentIndex(std::max(0, kind->findData(o.kind)));
    choice = new QComboBox(w);
    value = new QDoubleSpinBox(w);
    value->setRange(-1e12, 1e12);
    value->setDecimals(4);
    value->setValue(o.value);
    h->addWidget(kind);
    h->addWidget(choice, 1);
    h->addWidget(value);
    auto fill = [this, kind, choice, value, o] {
        choice->clear();
        const QString k = kind->currentData().toString();
        if (k == "price") {
            for (const char* fname : {"close", "open", "high", "low", "hl2", "hlc3", "volume"}) choice->addItem(fname, fname);
            choice->setCurrentIndex(std::max(0, choice->findData(o.field)));
        } else if (k == "plot") {
            for (const auto& p : plots_) choice->addItem(p.layer_name + ": " + p.title, p.layer + "|" + QString::number(p.plot));
            choice->setCurrentIndex(std::max(0, choice->findData(o.layer + "|" + QString::number(o.plot))));
        }
        choice->setVisible(k != "const");
        value->setVisible(k == "const");
    };
    fill();
    connect(kind, &QComboBox::currentIndexChanged, this, fill);
    return w;
}

chart::Operand TriggerRuleDialog::read_operand(QComboBox* kind, QComboBox* choice, QDoubleSpinBox* value) const {
    chart::Operand o;
    o.kind = kind->currentData().toString();
    if (o.kind == "price") o.field = choice->currentData().toString();
    else if (o.kind == "plot") {
        const auto parts = choice->currentData().toString().split('|');
        if (parts.size() == 2) {
            o.layer = parts[0];
            o.plot = parts[1].toULongLong();
        }
    }
    o.value = value->value();
    return o;
}

chart::TriggerRule TriggerRuleDialog::rule() const {
    chart::TriggerRule r;
    r.source = source_->currentData().toString();
    const auto parts = alert_->currentData().toString().split('|');
    if (parts.size() == 2) {
        r.alert_layer = parts[0];
        r.alert_key = parts[1];
    }
    r.a = read_operand(a_kind_, a_choice_, a_value_);
    r.b = read_operand(b_kind_, b_choice_, b_value_);
    r.b2 = read_operand(b2_kind_, b2_choice_, b2_value_);
    r.op = chart::trigger_op_from(op_->currentData().toString()).value_or(chart::TriggerOp::CrossesAbove);
    r.frequency = freq_->currentData().toString();
    r.marker = marker_->currentText();
    r.position = pos_->currentText();
    r.color = button_colour(colour_);
    r.background = background_->isChecked();
    r.label = label_->isChecked();
    r.notify = notify_->isChecked();
    r.sound = sound_->isChecked();
    r.message = message_->text();
    return r;
}
QString TriggerRuleDialog::name() const { return name_->text(); }

// ================================================================ drawing style
DrawingStyleDialog::DrawingStyleDialog(const chart::Drawing& d, QWidget* parent) : QDialog(parent), d_(d) {
    using chart::DrawTool;
    setWindowTitle("Drawing: " + chart::draw_tool_name(d.tool));
    resize(440, 380);
    auto* v = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);
    auto page = [tabs](const QString& title) {
        auto* w = new QWidget();
        auto* f = new QFormLayout(w);
        tabs->addTab(w, title);
        return f;
    };
    const bool is_text = d.tool == DrawTool::Text;
    const bool has_fill = d.tool == DrawTool::Rectangle || d.tool == DrawTool::ParallelChannel;

    // Style.
    auto* style = page("Style");
    color_ = colour_button(d.color, this);
    style->addRow(is_text ? "Text colour" : d.tool == DrawTool::Fibonacci ? "Trend line colour" : "Line colour", color_);
    width_ = new QDoubleSpinBox(this);
    width_->setRange(0.5, 10);
    width_->setSingleStep(0.5);
    width_->setValue(d.width);
    style_ = new QComboBox(this);
    style_->addItems({"Solid", "Dashed", "Dotted"});
    style_->setCurrentIndex(d.line_style);
    if (!is_text) {
        style->addRow("Line width", width_);
        style->addRow("Line style", style_);
    }
    fill_ = colour_button(d.fill, this);
    if (has_fill) style->addRow("Background", fill_);

    // Text (the Text tool's label).
    text_ = new QLineEdit(d.text, this);
    font_ = new QSpinBox(this);
    font_->setRange(6, 48);
    font_->setValue(d.font_size);
    if (is_text) {
        auto* text = page("Text");
        text->addRow("Text", text_);
        text->addRow("Font size", font_);
    }

    // Levels (Fibonacci): one field per level, with remove and add.
    if (d.tool == DrawTool::Fibonacci) {
        auto* w = new QWidget();
        auto* outer = new QVBoxLayout(w);
        auto* hint = new QLabel("Levels are fractions of the range between the two points (0 = the second point, 1 = the first). "
                                "Each level has its own colour; \"Fill\" shades the band from that level to the next one up.",
                                w);
        hint->setWordWrap(true);
        hint->setStyleSheet("color: gray");
        outer->addWidget(hint);
        auto* fill_row = new QHBoxLayout();
        fib_fill_ = new QCheckBox("Fill between levels", w);
        fib_fill_->setChecked(d.fib_fill);
        fib_opacity_ = new QSpinBox(w);
        fib_opacity_->setRange(0, 100);
        fib_opacity_->setSuffix(" %");
        fib_opacity_->setValue(d.fib_fill_opacity);
        fib_opacity_->setToolTip("Opacity of the fills (each band uses its level's colour)");
        fill_row->addWidget(fib_fill_);
        fill_row->addWidget(new QLabel("Opacity", w));
        fill_row->addWidget(fib_opacity_);
        fill_row->addStretch();
        outer->addLayout(fill_row);
        connect(fib_fill_, &QCheckBox::toggled, this, [this](bool on) {
            fib_opacity_->setEnabled(on);
            for (const auto& r : levels_) r.fill->setEnabled(on);
        });
        fib_opacity_->setEnabled(d.fib_fill);
        auto* rows = new QWidget();
        levels_box_ = new QVBoxLayout(rows);
        levels_box_->setContentsMargins(0, 0, 0, 0);
        levels_box_->addStretch();
        auto* scroll = new QScrollArea(w);
        scroll->setWidget(rows);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        outer->addWidget(scroll, 1);
        auto* add = new QPushButton("+ Add level", w);
        connect(add, &QPushButton::clicked, this, [this] {
            double top = 0.5;
            for (const auto& r : levels_) top = std::max(top - 0.25, r.value->value());
            add_level_row({levels_.isEmpty() ? 0.5 : top + 0.25, chart::fib_palette_colour(int(levels_.size())), true});
        });
        outer->addWidget(add, 0, Qt::AlignLeft);
        tabs->addTab(w, "Levels");
        for (const auto& lv : d.fib_levels) add_level_row(lv);
    }

    // Coordinates: each point's time and price, as the tool uses them.
    auto* coords = page("Coordinates");
    const bool uses_time = d.tool != DrawTool::HorizontalLine;
    const bool uses_price = d.tool != DrawTool::VerticalLine;
    for (int i = 0; i < d.anchors.size(); ++i) {
        const auto& a = d.anchors[i];
        QDateTimeEdit* t = nullptr;
        QDoubleSpinBox* pr = nullptr;
        if (uses_time) {
            t = new QDateTimeEdit(QDateTime::fromMSecsSinceEpoch(a.t), this);  // shown in local time, as the time axis
            t->setDisplayFormat("yyyy-MM-dd HH:mm");
            t->setCalendarPopup(true);
        }
        if (uses_price) {
            pr = new QDoubleSpinBox(this);
            pr->setDecimals(4);
            pr->setRange(-1e9, 1e12);
            pr->setValue(a.price);
        }
        const QString n = d.anchors.size() > 1 ? QString(" %1").arg(i + 1) : QString();
        // Only fields the user changes are written back, so untouched points keep full precision.
        if (t) {
            connect(t, &QDateTimeEdit::dateTimeChanged, t, [t] { t->setProperty("edited", true); });
            coords->addRow("Time" + n, t);
        }
        if (pr) {
            connect(pr, &QDoubleSpinBox::valueChanged, pr, [pr] { pr->setProperty("edited", true); });
            coords->addRow("Price" + n, pr);
        }
        times_.push_back(t);
        prices_.push_back(pr);
    }

    // Visibility.
    auto* vis = page("Visibility");
    show_on_ = new QComboBox(this);
    show_on_->addItem("All intervals", "all");
    show_on_->addItem("This interval only" + (d.interval.isEmpty() ? QString() : " (" + d.interval + ")"), "this");
    show_on_->addItem("This and lower intervals", "le");
    show_on_->addItem("This and higher intervals", "ge");
    show_on_->setCurrentIndex(std::max(0, show_on_->findData(d.show_on)));
    vis->addRow("Show on", show_on_);
    locked_ = new QCheckBox("Locked (cannot be moved or edited on the chart)", this);
    locked_->setChecked(d.locked);
    vis->addRow(locked_);

    v->addWidget(tabs);
    // Delete sits at the far left, away from OK and Cancel (a button box would put it between them on Windows).
    auto* buttons = new QHBoxLayout();
    auto* del = new QPushButton("Delete", this);
    del->setObjectName("deleteDrawing");
    del->setToolTip("Delete this drawing (Undo brings it back)");
    del->setAutoDefault(false);  // Enter is OK's, never Delete's
    connect(del, &QPushButton::clicked, this, [this] { done(kDelete); });
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->addWidget(del);
    buttons->addStretch();
    buttons->addWidget(bb);
    v->addLayout(buttons);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    // Fields this tool does not use keep their values but are never shown (a field outside every
    // layout would otherwise sit on top of the tabs).
    for (QWidget* w : std::initializer_list<QWidget*>{color_, width_, style_, fill_, text_, font_})
        if (w->parentWidget() == this) w->hide();
}

void DrawingStyleDialog::add_level_row(const chart::FibLevel& level) {
    // Level N | value | colour | Fill (to the next level up) | remove
    auto* row = new QWidget();
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    auto* label = new QLabel(row);
    auto* sb = new QDoubleSpinBox(row);
    sb->setDecimals(3);
    sb->setRange(-10, 10);
    sb->setSingleStep(0.1);
    sb->setValue(level.value);
    auto* colour = colour_button(level.color.isValid() ? level.color : chart::fib_palette_colour(int(levels_.size())), row);
    colour->setToolTip("Line colour of this level (also its fill colour)");
    auto* fill = new QCheckBox("Fill", row);
    fill->setChecked(level.fill);
    fill->setToolTip("Shade the band from this level to the next level up");
    fill->setEnabled(fib_fill_ && fib_fill_->isChecked());
    auto* remove = new QToolButton(row);
    remove->setText("✕");
    remove->setAutoRaise(true);
    remove->setToolTip("Remove this level");
    h->addWidget(label);
    h->addWidget(sb, 1);
    h->addWidget(colour);
    h->addWidget(fill);
    h->addWidget(remove);
    levels_.push_back({row, label, sb, colour, fill});
    levels_box_->insertWidget(levels_box_->count() - 1, row);  // before the stretch
    renumber_levels();
    connect(remove, &QToolButton::clicked, this, [this, row] {
        for (int i = 0; i < levels_.size(); ++i)
            if (levels_[i].row == row) levels_.removeAt(i--);
        row->deleteLater();
        renumber_levels();
    });
}

void DrawingStyleDialog::renumber_levels() {
    for (int i = 0; i < levels_.size(); ++i) levels_[i].label->setText(QString("Level %1").arg(i + 1));
}

chart::Drawing DrawingStyleDialog::drawing() const {
    chart::Drawing d = d_;
    d.color = button_colour(color_);
    d.fill = button_colour(fill_);
    d.width = width_->value();
    d.line_style = style_->currentIndex();
    d.text = text_->text();
    d.font_size = font_->value();
    d.locked = locked_->isChecked();
    d.show_on = show_on_->currentData().toString();
    if (d.tool == chart::DrawTool::Fibonacci) {
        d.fib_levels.clear();
        for (const auto& r : levels_) d.fib_levels.push_back({r.value->value(), button_colour(r.colour), r.fill->isChecked()});
        std::sort(d.fib_levels.begin(), d.fib_levels.end(),
                  [](const chart::FibLevel& a, const chart::FibLevel& b) { return a.value < b.value; });
        d.fib_fill = fib_fill_->isChecked();
        d.fib_fill_opacity = fib_opacity_->value();
    }
    for (int i = 0; i < d.anchors.size() && i < times_.size(); ++i) {
        if (times_[i] && times_[i]->property("edited").toBool()) d.anchors[i].t = times_[i]->dateTime().toMSecsSinceEpoch();
        if (prices_[i] && prices_[i]->property("edited").toBool()) d.anchors[i].price = prices_[i]->value();
    }
    return d;
}

// ================================================================ SettingsDialog
// ================================================================ Settings → Brokers
BrokersPage::BrokersPage(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* v = new QVBoxLayout(this);
    if (!ctx_.brokers) {
        v->addWidget(new QLabel("No broker registry.", this));
        return;
    }
    const auto& reg = *ctx_.brokers;
    // "Use for": one choice per feature, listing the registered entries that provide it.
    auto* use = new QGroupBox("Use for", this);
    auto* uf = new QFormLayout(use);
    for (market::Feature f : {market::History, market::Live}) {
        auto* combo = new QComboBox(use);
        combo->setObjectName(market::BrokerRegistry::use_for_name(f));
        combo->addItem(QString("Automatic (%1)").arg(reg.entry(reg.default_for(f, *ctx_.user)) ? reg.entry(reg.default_for(f, *ctx_.user))->name : QString("Demo")), QString());
        for (const auto* e : reg.providing(f)) combo->addItem(e->name, e->id);
        const QString chosen = market::BrokerRegistry::chosen(f, *ctx_.user);
        const int at = combo->findData(chosen);
        combo->setCurrentIndex(at >= 0 ? at : 0);
        uf->addRow(market::feature_label(f), combo);
        use_for_.insert(int(f), combo);
    }
    auto name_of = [&reg](const QString& id) { return reg.entry(id) ? reg.entry(id)->name : id.isEmpty() ? QString("none") : id; };
    uf->addRow(new QLabel(QString("In use: history <b>%1</b>, live <b>%2</b>, option chain <b>%3</b>. A history change takes effect "
                                  "after a restart (each provider has its own market cache); live and option chain changes take "
                                  "effect at once.")
                              .arg(name_of(ctx_.history_provider), name_of(ctx_.live_provider), name_of(ctx_.chain_provider)),
                          use));
    v->addWidget(use);
    // One group per entry with fields, built from the declarations.
    auto* tabs = new QTabWidget(this);
    for (const auto& e : reg.entries()) {
        if (e.fields.isEmpty() && !e.test) continue;
        auto* page = new QWidget();
        auto* f = new QFormLayout(page);
        const auto settings = reg.settings(e.id, *ctx_.user);
        for (const auto& fd : e.fields) {
            QWidget* w = nullptr;
            const QVariant value = settings.value(fd.key, fd.default_value);
            switch (fd.kind) {
            case market::BrokerField::Kind::Text: {
                auto* le = new QLineEdit(page);
                if (fd.secret) {
                    le->setEchoMode(QLineEdit::Password);
                    const QString src = settings.secret_source.value(fd.key);
                    // A value from the environment isn't shown or saved back unless the user types one.
                    if (src != "environment") le->setText(value.toString());
                    le->setPlaceholderText(src == "environment" ? QString("from the environment") : fd.placeholder);
                } else {
                    le->setText(value.toString());
                    le->setPlaceholderText(fd.placeholder);
                }
                w = le;
                break;
            }
            case market::BrokerField::Kind::Number: {
                auto* sb = new QSpinBox(page);
                sb->setRange(1, 100000);
                sb->setValue(value.toInt());
                w = sb;
                break;
            }
            case market::BrokerField::Kind::Bool: {
                auto* cb = new QCheckBox(page);
                cb->setChecked(value.toBool());
                w = cb;
                break;
            }
            case market::BrokerField::Kind::Choice: {
                auto* cb = new QComboBox(page);
                for (const auto& c : fd.choices) cb->addItem(c, c);
                cb->setCurrentIndex(std::max(0, cb->findData(value.toString())));
                w = cb;
                break;
            }
            }
            w->setObjectName(e.id + "_" + fd.key);
            w->setToolTip(fd.help);
            f->addRow(fd.label, w);
            fields_.insert(e.id + "/" + fd.key, w);
        }
        bool any_secret = false;
        for (const auto& fd : e.fields) any_secret = any_secret || fd.secret;
        if (any_secret)
            f->addRow(new QLabel("Secrets are kept in: " + base::SecretStore::backend() +
                                     (base::SecretStore::available() ? QString() : QString("\nThey are not written to disk; set them again after a restart, "
                                                                                           "or use the provider's environment variables.")),
                                 page));
        if (e.test) {
            auto* row = new QHBoxLayout();
            auto* btn = new QPushButton("Test connection", page);
            btn->setObjectName(e.id + "_test");
            auto* result = new QLabel(page);
            result->setWordWrap(true);
            row->addWidget(btn);
            row->addWidget(result, 1);
            f->addRow(row);
            tests_.insert(e.id, btn);
            results_.insert(e.id, result);
            const QString id = e.id;
            connect(btn, &QPushButton::clicked, this, [this, id, btn, result] {
                const auto* entry = ctx_.brokers->entry(id);
                if (!entry || !entry->test) return;
                market::BrokerSettings s = ctx_.brokers->settings(id, *ctx_.user);
                const auto typed = values(id);
                for (auto it = typed.begin(); it != typed.end(); ++it)
                    if (!(it.value().toString().isEmpty() && s.values.value(it.key()).isValid())) s.values.insert(it.key(), it.value());
                btn->setEnabled(false);
                result->setText("Testing…");
                QPointer<QPushButton> b(btn);
                QPointer<QLabel> r(result);
                entry->test(s, [b, r](bool ok, const QString& msg) {
                    if (b) b->setEnabled(true);
                    if (r) r->setText((ok ? "✔ " : "✘ ") + msg);
                });
            });
        }
        tabs->addTab(page, e.name);
    }
    v->addWidget(tabs, 1);
}

QHash<QString, QVariant> BrokersPage::values(const QString& broker) const {
    QHash<QString, QVariant> out;
    const QString prefix = broker + "/";
    for (auto it = fields_.begin(); it != fields_.end(); ++it) {
        if (!it.key().startsWith(prefix)) continue;
        const QString key = it.key().mid(prefix.size());
        if (auto* le = qobject_cast<QLineEdit*>(it.value())) out.insert(key, le->text().trimmed());
        else if (auto* sb = qobject_cast<QSpinBox*>(it.value())) out.insert(key, sb->value());
        else if (auto* cb = qobject_cast<QCheckBox*>(it.value())) out.insert(key, cb->isChecked());
        else if (auto* co = qobject_cast<QComboBox*>(it.value())) out.insert(key, co->currentData());
    }
    return out;
}

QString BrokersPage::save() {
    if (!ctx_.brokers) return {};
    const auto& reg = *ctx_.brokers;
    QStringList restart;
    for (const auto& e : reg.entries()) {
        const auto before = reg.settings(e.id, *ctx_.user).values;
        market::BrokerSettings s;
        const auto typed = values(e.id);
        for (const auto& fd : e.fields) {
            if (!typed.contains(fd.key)) continue;
            // An empty secret field keeps what is stored (it may come from the environment); clear a
            // stored secret by removing it from the keychain.
            if (fd.secret && typed.value(fd.key).toString().isEmpty()) continue;
            s.values.insert(fd.key, typed.value(fd.key));
        }
        reg.save(e.id, s, *ctx_.user);
        // A provider in use reads its settings when created: changes apply after a restart.
        if ((e.id == ctx_.history_provider || e.id == ctx_.live_provider) && reg.settings(e.id, *ctx_.user).values != before)
            restart << e.name;
    }
    QStringList notes;
    for (const auto& name : restart) notes << QString("%1 settings take effect after a restart.").arg(name);
    for (auto it = use_for_.begin(); it != use_for_.end(); ++it)
        market::BrokerRegistry::set_selected(market::Feature(it.key()), *ctx_.user, it.value()->currentData().toString());
    const QString next_history = reg.selected(market::History, *ctx_.user);
    if (next_history != ctx_.history_provider && reg.configured(next_history, *ctx_.user))
        notes << QString("Stock history will come from %1 after a restart.").arg(reg.entry(next_history)->name);
    if (ctx_.brokers_changed) {
        const QString live = ctx_.brokers_changed();
        if (!live.isEmpty()) notes << live;
    }
    return notes.join("\n");
}

SettingsDialog::SettingsDialog(AppContext& ctx, QWidget* parent) : QDialog(parent), ctx_(ctx) {
    setWindowTitle("Settings");
    resize(620, 560);
    auto* v = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);
    tabs_ = tabs;
    brokers_ = new BrokersPage(ctx_);
    tabs->addTab(brokers_, "Brokers");
    // Always shown: with no connected broker that can trade, the page says so and lists no accounts.
    trading_ = new TradingPage(ctx_);
    tabs->addTab(trading_, "Trading");
    auto* disp = new QWidget();
    auto* pf = new QFormLayout(disp);
    theme_ = new QComboBox(disp);
    theme_->addItems({"dark", "light"});
    theme_->setCurrentText(store::get_setting(*ctx_.user, store::keys::theme));
    pf->addRow("Theme", theme_);
    // Interface font: each machine keeps its own (the user database is per machine).
    const UiFont uf = load_ui_font(*ctx_.user);
    const QFont sys = system_ui_font();
    system_font_ = new QCheckBox("Use the system font", disp);
    system_font_->setChecked(uf.family.isEmpty());
    font_family_ = new QFontComboBox(disp);
    font_family_->setCurrentFont(QFont(uf.family.isEmpty() ? sys.family() : uf.family));
    font_family_->setEnabled(!system_font_->isChecked());
    auto* family_row = new QWidget(disp);
    auto* fh = new QHBoxLayout(family_row);
    fh->setContentsMargins(0, 0, 0, 0);
    fh->addWidget(font_family_, 1);
    fh->addWidget(system_font_);
    pf->addRow("Font", family_row);
    font_size_ = new QDoubleSpinBox(disp);
    font_size_->setRange(UiFont::kMinSize, UiFont::kMaxSize);
    font_size_->setDecimals(1);
    font_size_->setSingleStep(0.5);
    font_size_->setSuffix(" pt");
    font_size_->setValue(uf.size > 0 ? uf.size : sys.pointSizeF());
    auto* smaller = new QToolButton(disp);
    smaller->setText("A−");
    smaller->setToolTip("Smaller text");
    auto* larger = new QToolButton(disp);
    larger->setText("A+");
    larger->setToolTip("Larger text");
    auto* reset_font = new QPushButton("System default", disp);
    reset_font->setToolTip(QString("The system's font and size (%1, %2 pt)").arg(sys.family()).arg(sys.pointSizeF()));
    auto* size_row = new QWidget(disp);
    auto* sh = new QHBoxLayout(size_row);
    sh->setContentsMargins(0, 0, 0, 0);
    sh->addWidget(font_size_);
    sh->addWidget(smaller);
    sh->addWidget(larger);
    sh->addStretch(1);
    sh->addWidget(reset_font);
    pf->addRow("Text size", size_row);
    font_preview_ = new QLabel("The quick brown fox: AAPL 231.45  +1.20 (+0.52%)", disp);
    font_preview_->setFrameShape(QFrame::StyledPanel);
    font_preview_->setMinimumHeight(40);
    pf->addRow("Preview", font_preview_);
    pf->addRow(new QLabel("Applies to the whole window when you press OK. Saved on this computer only.", disp));
    connect(system_font_, &QCheckBox::toggled, this, [this](bool on) {
        font_family_->setEnabled(!on);
        update_font_preview();
    });
    connect(font_family_, &QFontComboBox::currentFontChanged, this, [this] { update_font_preview(); });
    connect(font_size_, &QDoubleSpinBox::valueChanged, this, [this] { update_font_preview(); });
    connect(smaller, &QToolButton::clicked, this, [this] { font_size_->setValue(font_size_->value() - 1); });
    connect(larger, &QToolButton::clicked, this, [this] { font_size_->setValue(font_size_->value() + 1); });
    connect(reset_font, &QPushButton::clicked, this, [this, sys] {
        system_font_->setChecked(true);
        font_family_->setCurrentFont(sys);
        font_size_->setValue(sys.pointSizeF());
    });
    update_font_preview();
    tabs->addTab(disp, "Display");
    // Charts: what every chart window starts with and shows. Each chart's own settings still change it.
    auto* charts = new QWidget();
    auto* cf = new QFormLayout(charts);
    const ChartPrefs cp = load_chart_prefs(*ctx_.user);
    default_interval_ = new QComboBox(charts);
    for (auto iv : all_intervals()) default_interval_->addItem(interval_name(iv), int(iv));
    default_interval_->setCurrentIndex(default_interval_->findData(int(cp.default_interval)));
    default_interval_->setToolTip("The timeframe of new chart windows. Open charts and saved workspaces keep their own.");
    cf->addRow("Default timeframe", default_interval_);
    show_name_ = new QCheckBox("Show the company name beside the symbol", charts);
    show_name_->setChecked(cp.show_name);
    cf->addRow(show_name_);
    show_outside_hours_ = new QCheckBox("Say how many bars outside the chart's session are hidden", charts);
    show_outside_hours_->setToolTip("A note at the bottom of each chart: the source bars (e.g. 1-minute) in its loaded history "
                                    "that fall outside the session it shows, such as extended hours when they are off.");
    show_outside_hours_->setChecked(cp.show_outside_hours);
    cf->addRow(show_outside_hours_);
    new_chart_split_ = new QComboBox(charts);
    new_chart_split_->addItem("As a tab in the same area", false);
    new_chart_split_->addItem("Split beside it", true);
    new_chart_split_->setCurrentIndex(cp.new_chart_split ? 1 : 0);
    new_chart_split_->setToolTip("Where a chart's \"New chart\" (right-click, the + beside its tab, or Ctrl+N) opens the "
                                 "new chart: same symbol and link colour, the default timeframe.");
    cf->addRow("New chart from a chart opens", new_chart_split_);
    auto* buttons = new QGroupBox("Toolbar buttons on every chart", charts);
    auto* bl = new QVBoxLayout(buttons);
    for (const auto& b : chart_toolbar_buttons()) {
        auto* c = new QCheckBox(b.label, buttons);
        c->setChecked(cp.button_shown(b.key));
        bl->addWidget(c);
        toolbar_buttons_.insert(b.key, c);
    }
    bl->addWidget(new QLabel("The symbol, timeframe, link and chart settings (" + QString::fromUtf8("⚙") +
                                 ") buttons are always shown. Hidden settings stay in each chart's settings and right-click menu.",
                             buttons));
    qobject_cast<QLabel*>(bl->itemAt(bl->count() - 1)->widget())->setWordWrap(true);
    cf->addRow(buttons);
    auto* chain = new QGroupBox("Option chain", charts);
    auto* chf = new QFormLayout(chain);
    chain_placement_ = new QComboBox(chain);
    chain_placement_->addItem("Docked below the charts", false);
    chain_placement_->addItem("Floating", true);
    chain_placement_->setCurrentIndex(cp.chain_floating ? 1 : 0);
    chain_placement_->setToolTip("Where View → Option chain opens the chain window. Docked: in its own area under the chart "
                                 "windows (not in the narrow side-panel column).");
    chf->addRow("Opens", chain_placement_);
    risk_free_rate_ = new QDoubleSpinBox(chain);
    risk_free_rate_->setRange(0.0, 20.0);
    risk_free_rate_->setDecimals(2);
    risk_free_rate_->setSingleStep(0.25);
    risk_free_rate_->setSuffix(" %");
    risk_free_rate_->setValue(cp.risk_free_rate_pct);
    risk_free_rate_->setToolTip("The continuously compounded risk-free rate for IV and greeks computed in the app "
                                "(Black-Scholes, no dividends).");
    chf->addRow("Risk-free rate", risk_free_rate_);
    cf->addRow(chain);
    auto* port = new QGroupBox("Portfolio", charts);
    auto* pof = new QFormLayout(port);
    mark_freshness_ = new QSpinBox(port);
    mark_freshness_->setRange(1, 600);
    mark_freshness_->setSuffix(" s");
    mark_freshness_->setValue(store::get_setting(ctx_.user, store::keys::portfolio_mark_freshness_s));
    mark_freshness_->setToolTip("Between the broker's updates (IB: about every 3 minutes), positions are marked from the live stream: "
                                "the mid when both sides are this recent, else the last trade if it is. Older or delayed data gives "
                                "no live mark, and the broker's value stays.");
    pof->addRow("Live marks no older than", mark_freshness_);
    cf->addRow(port);
    tabs->addTab(charts, "Charts");
    auto* ind = new QWidget();
    auto* inf = new QFormLayout(ind);
    const auto& tc = ctx_.builds->toolchain();
    inf->addRow(new QLabel("Detected: " + tc.describe().toHtmlEscaped(), ind));
    cmake_ = new QLineEdit(store::get_setting(*ctx_.user, store::keys::tool_cmake), ind);
    ninja_ = new QLineEdit(store::get_setting(*ctx_.user, store::keys::tool_ninja), ind);
    cxx_ = new QLineEdit(store::get_setting(*ctx_.user, store::keys::tool_cxx), ind);
    cmake_->setPlaceholderText(tc.cmake);
    ninja_->setPlaceholderText(tc.ninja);
    cxx_->setPlaceholderText(tc.cxx);
    inf->addRow("CMake", cmake_);
    inf->addRow("Ninja", ninja_);
    inf->addRow("C++ compiler", cxx_);
    build_on_save_ = new QCheckBox("Build on save", ind);
    build_on_save_->setChecked(store::get_setting(*ctx_.user, store::keys::build_on_save));
    inf->addRow(build_on_save_);
    inf->addRow(new QLabel("Scripts folder (trusted development directory):\n" + base::Paths::scripts_dir(), ind));
    tabs->addTab(ind, "Indicators");
    auto* st = new QWidget();
    auto* sf = new QFormLayout(st);
    storage_ = new QLabel(st);
    storage_->setText(QString("Data folder: %1\nmarket cache: %2 MB")
                          .arg(base::Paths::data_dir())
                          .arg(fmt::number(ctx_.market->file_size() / 1048576.0, 1)));
    sf->addRow(storage_);
    auto* vacuum = new QPushButton("Compact the market cache (VACUUM)", st);
    connect(vacuum, &QPushButton::clicked, this, [this] {
        ctx_.market->vacuum();
        storage_->setText(QString("Data folder: %1\nmarket cache: %2 MB").arg(base::Paths::data_dir()).arg(fmt::number(ctx_.market->file_size() / 1048576.0, 1)));
    });
    sf->addRow(vacuum);
    sf->addRow(new QLabel("Privacy: no telemetry. Network traffic goes only to the data providers and brokers you connect. Logs are local and redact keys.", st));
    tabs->addTab(st, "Storage & privacy");
    v->addWidget(tabs);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, [this] {
        save();
        accept();
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void SettingsDialog::update_font_preview() {
    UiFont f;
    if (!system_font_->isChecked()) f.family = font_family_->currentFont().family();
    f.size = font_size_->value();
    font_preview_->setFont(resolve_ui_font(f));
}

void SettingsDialog::save() {
    auto* u = ctx_.user;
    UiFont f;
    if (!system_font_->isChecked()) f.family = font_family_->currentFont().family();
    // The system's size is stored as "system default", so it follows the system if that changes.
    if (std::fabs(font_size_->value() - system_ui_font().pointSizeF()) > 0.01) f.size = font_size_->value();
    save_ui_font(*u, f);
    ChartPrefs cp;
    cp.default_interval = Interval(default_interval_->currentData().toInt());
    cp.show_name = show_name_->isChecked();
    cp.show_outside_hours = show_outside_hours_->isChecked();
    cp.new_chart_split = new_chart_split_->currentData().toBool();
    cp.chain_floating = chain_placement_->currentData().toBool();
    cp.risk_free_rate_pct = risk_free_rate_->value();
    for (auto it = toolbar_buttons_.begin(); it != toolbar_buttons_.end(); ++it)
        if (!it.value()->isChecked()) cp.hidden_buttons << it.key();
    save_chart_prefs(*u, cp);
    if (ctx_.hub) ctx_.hub->publish(hub::OptionModelTopic{}, hub::OptionModel{cp.risk_free_rate_pct / 100.0});
    if (trading_) trading_->save();
    const QString note = brokers_ ? brokers_->save() : QString();
    if (!note.isEmpty()) QMessageBox::information(this, "Brokers", note);
    store::set_setting(*u, store::keys::theme, theme_->currentText());
    store::set_setting(*u, store::keys::tool_cmake, cmake_->text());
    store::set_setting(*u, store::keys::tool_ninja, ninja_->text());
    store::set_setting(*u, store::keys::tool_cxx, cxx_->text());
    store::set_setting(*u, store::keys::build_on_save, build_on_save_->isChecked());
    store::set_setting(*u, store::keys::portfolio_mark_freshness_s, mark_freshness_->value());
    if (ctx_.portfolio) ctx_.portfolio->set_freshness_ms(mark_freshness_->value() * 1000);
    if (const QStringList unsaved = u->unsaved_settings(); !unsaved.isEmpty())
        QMessageBox::warning(this, "Settings not saved",
                             "These settings could not be saved to disk: " + unsaved.join(", ") +
                                 ".\n\nThey apply until the app closes, then go back to their old values. Check that the disk isn't full, "
                                 "then open Settings and press OK to try again.");
}

void SettingsDialog::show_page(const QString& page) {
    if (page == "trading" && trading_) tabs_->setCurrentWidget(trading_);
    else if (page == "brokers") tabs_->setCurrentWidget(brokers_);
}

// ================================================================ Settings → Trading
TradingPage::TradingPage(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* v = new QVBoxLayout(this);
    auto* intro = new QLabel("Trading is off until you switch it on for an account. Every order still needs a confirmation.", this);
    intro->setWordWrap(true);
    v->addWidget(intro);
    auto* box = new QGroupBox("Accounts", this);
    auto* bl = new QVBoxLayout(box);
    auto* svc = ctx_.orders;
    const bool signed_off = svc && svc->live_signed_off();
    int n = 0;
    for (const auto& a : svc ? svc->accounts() : QVector<orders::OrderService::AccountChoice>{}) {
        QString text = QString("%1  %2").arg(base::mask_account(a.account), paper_text(a.paper));
        if (ctx_.brokers)
            if (const auto* e = ctx_.brokers->entry(a.broker)) text += "  ·  " + e->name;
        auto* cb = new QCheckBox(text, box);
        cb->setChecked(a.enabled);
        QStringList why;
        if (!a.on_login) why << "not on the current login (its setting is kept)";
        if (a.paper == market::PaperFlag::Live && !signed_off) why << "live trading has not been signed off";
        if (a.paper == market::PaperFlag::Unknown) why << "the broker can't tell whether this is a paper or live account";
        if (!why.isEmpty()) {
            cb->setEnabled(false);
            cb->setText(text + "  (" + why.join("; ") + ")");
        }
        if (a.paper == market::PaperFlag::Live) cb->setStyleSheet("color: #c5221f;");
        boxes_.insert(a.key(), cb);
        bl->addWidget(cb);
        ++n;
    }
    if (n == 0) {
        const bool can_trade = svc && svc->has_router();
        bl->addWidget(new QLabel(can_trade ? "No broker account yet. Connect a broker in Settings → Brokers."
                                           : "No connected broker can place orders yet. Connect Interactive Brokers in "
                                             "Settings → Brokers (Connect at start) to trade.",
                                 box));
    }
    v->addWidget(box);
    auto* lim = new QGroupBox("Limits per order", this);
    auto* lf = new QFormLayout(lim);
    const auto l = svc ? svc->limits() : orders::OrderService::Limits{};
    max_contracts_ = new QSpinBox(lim);
    max_contracts_->setRange(1, 100000);
    max_contracts_->setValue(l.max_contracts);
    max_shares_ = new QSpinBox(lim);
    max_shares_->setRange(1, 10000000);
    max_shares_->setValue(l.max_shares);
    max_notional_ = new QDoubleSpinBox(lim);
    max_notional_->setRange(1, 1e9);
    max_notional_->setDecimals(0);
    max_notional_->setPrefix("$");
    max_notional_->setValue(l.max_notional);
    lf->addRow("Maximum option contracts", max_contracts_);
    lf->addRow("Maximum shares", max_shares_);
    lf->addRow("Maximum notional (estimate)", max_notional_);
    market_quote_age_ = new QSpinBox(lim);
    market_quote_age_->setRange(1, 15);
    market_quote_age_->setSuffix(" s");
    market_quote_age_->setValue(l.market_quote_max_age_s);
    market_quote_age_->setToolTip("A live market order is priced only from a real-time quote no older than this. Separate from "
                                  "the portfolio's \"Live marks no older than\".");
    lf->addRow("Live market order: quote no older than", market_quote_age_);
    allow_short_stock_ = new QCheckBox("Allow short stock orders (selling shares you don't hold)", lim);
    allow_short_stock_->setObjectName(store::keys::trading_allow_short_stock.name);
    allow_short_stock_->setChecked(l.allow_short_stock);
    allow_short_stock_->setToolTip("Off: a stock sale can only close shares you hold. An order that would open or add to a short position "
                                   "is refused. Buying back a short, and options, are not affected.");
    lf->addRow(allow_short_stock_);
    // The order ticket's quantity buttons: four positive whole numbers each; anything else is refused on save.
    auto make_qty = [&](bool option) {
        auto* e = new QLineEdit(lim);
        QStringList parts;
        for (int n : qty_buttons_for(ctx_, option)) parts << QString::number(n);
        e->setText(parts.join(", "));
        e->setToolTip(QString("Four positive whole numbers, separated by commas (default %1).")
                          .arg((option ? store::keys::trading_qty_buttons_options : store::keys::trading_qty_buttons_shares).def));
        connect(e, &QLineEdit::textChanged, e, [e](const QString& t) {
            e->setStyleSheet(parse_qty_buttons(t).isEmpty() ? "border: 1px solid #c5221f;" : QString());
        });
        return e;
    };
    qty_shares_ = make_qty(false);
    qty_options_ = make_qty(true);
    lf->addRow("Quantity buttons, shares", qty_shares_);
    lf->addRow("Quantity buttons, options", qty_options_);
    // Brackets on the chart (B6, decision 0018): where the draft's stop and target start, in ATR(14) of the chart's bars.
    {
        const auto d = BracketDefaults::load(ctx_.user);
        bracket_stop_atr_ = new QDoubleSpinBox(lim);
        bracket_stop_atr_->setObjectName(store::keys::bracket_stop_atr.name);
        bracket_stop_atr_->setRange(0.1, 20);
        bracket_stop_atr_->setSingleStep(0.1);
        bracket_stop_atr_->setDecimals(1);
        bracket_stop_atr_->setSuffix(QString::fromUtf8(" × ATR"));
        bracket_stop_atr_->setValue(d.stop_atr);
        bracket_target_atr_ = new QDoubleSpinBox(lim);
        bracket_target_atr_->setObjectName(store::keys::bracket_target_atr.name);
        bracket_target_atr_->setRange(0.1, 50);
        bracket_target_atr_->setSingleStep(0.1);
        bracket_target_atr_->setDecimals(1);
        bracket_target_atr_->setSuffix(QString::fromUtf8(" × ATR"));
        bracket_target_atr_->setValue(d.target_atr);
        bracket_stop_limit_ticks_ = new QSpinBox(lim);
        bracket_stop_limit_ticks_->setObjectName(store::keys::bracket_stop_limit_ticks.name);
        bracket_stop_limit_ticks_->setRange(0, 100);
        bracket_stop_limit_ticks_->setSuffix(" ticks");
        bracket_stop_limit_ticks_->setValue(d.stop_limit_ticks);
        bracket_stop_atr_->setToolTip("A new bracket's stop loss starts this far from the entry, in ATR(14) of the chart's bars.");
        bracket_target_atr_->setToolTip("A new bracket's take profit starts this far from the entry, in ATR(14) of the chart's bars.");
        bracket_stop_limit_ticks_->setToolTip("The limit of a stop-limit starts this many ticks past its stop: a bracket's stop loss, and the order ticket's Stop limit.");
        lf->addRow("Bracket stop loss starts at", bracket_stop_atr_);
        lf->addRow("Bracket take profit starts at", bracket_target_atr_);
        lf->addRow("Stop-limit's limit starts at", bracket_stop_limit_ticks_);
        // Option brackets (B10): what a new bracket's exits watch on the underlying, and when.
        bracket_trigger_method_ = new QComboBox(lim);
        bracket_trigger_method_->setObjectName(store::keys::bracket_trigger_method.name);
        bracket_trigger_method_->addItem("Last trade", int(market::TriggerMethod::Last));
        bracket_trigger_method_->addItem("Midpoint", int(market::TriggerMethod::Midpoint));
        bracket_trigger_method_->setCurrentIndex(bracket_trigger_method_->findData(int(d.trigger_method)));
        bracket_trigger_method_->setToolTip("An option bracket's exits start watching this price of the underlying: its last trade, or "
                                            "the midpoint of its bid and ask. Each bracket can change it.");
        bracket_trigger_rth_ = new QCheckBox("Option bracket exits watch regular hours only", lim);
        bracket_trigger_rth_->setObjectName(store::keys::bracket_trigger_rth.name);
        bracket_trigger_rth_->setChecked(d.trigger_rth);
        bracket_trigger_rth_->setToolTip("On: the broker judges an option bracket's levels only in the underlying's regular trading "
                                         "hours. Each bracket can change it.");
        lf->addRow("Option bracket exits watch", bracket_trigger_method_);
        lf->addRow(bracket_trigger_rth_);
        // Dragging a working order's line (B7, decision 0018): ask first (default), or send on release.
        order_drag_confirm_ = new QCheckBox("Ask before a dragged order line changes the order", lim);
        order_drag_confirm_->setObjectName(store::keys::chart_order_drag_confirm.name);
        order_drag_confirm_->setChecked(drag_confirm(ctx_.user));
        order_drag_confirm_->setToolTip("On: a working order's line dragged on the chart asks \"Send modify / Undo\" before anything "
                                        "is sent. Off: letting go of the line sends the modify (a warning still asks first).");
        lf->addRow(order_drag_confirm_);
        // Quick Trade TP / SL (QB3, decision 0020): where a new bracket's levels start, in whole percent of the entry price,
        // and its stop's type. The stop-limit's ticks, the trigger method and regular hours are the chart's, above.
        const auto q = QuickTradeTpslDefaults::load(ctx_.user);
        qt_tp_pct_ = new QSpinBox(lim);
        qt_tp_pct_->setObjectName(store::keys::quick_trade_tp_pct.name);
        qt_tp_pct_->setRange(1, 500);
        qt_tp_pct_->setPrefix("+");
        qt_tp_pct_->setSuffix(" %");
        qt_tp_pct_->setValue(q.tp_pct);
        qt_tp_pct_->setToolTip("A new Quick Trade bracket's take profit starts this far above the entry price.");
        qt_sl_pct_ = new QSpinBox(lim);
        qt_sl_pct_->setObjectName(store::keys::quick_trade_sl_pct.name);
        qt_sl_pct_->setRange(1, 95);
        qt_sl_pct_->setPrefix(QString::fromUtf8("−"));
        qt_sl_pct_->setSuffix(" %");
        qt_sl_pct_->setValue(q.sl_pct);
        qt_sl_pct_->setToolTip("A new Quick Trade bracket's stop loss starts this far below the entry price.");
        qt_stop_type_ = new QComboBox(lim);
        qt_stop_type_->setObjectName(store::keys::quick_trade_stop_type.name);
        for (const auto t : QuickTradeTpslDefaults::stop_types())
            qt_stop_type_->addItem(t == market::OrderType::StopLimit ? "Stop limit" : "Stop", int(t));
        qt_stop_type_->setCurrentIndex(qt_stop_type_->findData(int(q.stop_type)));
        qt_stop_type_->setToolTip("The stop loss of a Quick Trade bracket on the option's own price. A stop-limit's limit is the "
                                  "stop-limit ticks (above) below its stop.");
        lf->addRow("Quick Trade TP starts at", qt_tp_pct_);
        lf->addRow("Quick Trade SL starts at", qt_sl_pct_);
        lf->addRow("Quick Trade SL type", qt_stop_type_);
    }
    lf->addRow(new QLabel("Closing an existing position, up to its size, is never blocked by these limits.", lim));
    v->addWidget(lim);
    // Fee estimates (the trade history's D6): for each broker that doesn't report commissions. Its router says so when it
    // is connected, else its registry entry.
    QStringList fee_brokers;
    if (ctx_.brokers)
        for (const auto& e : ctx_.brokers->entries()) {
            const auto* r = svc ? svc->router(e.id) : nullptr;
            if (r ? !r->capabilities().reports_commission : !e.reports_commission) fee_brokers << e.id;
        }
    if (!fee_brokers.isEmpty()) {
        auto* fees = new QGroupBox("Fee estimates (trade history only; orders don't use them)", this);
        fees->setObjectName("fee_estimates");
        auto* ff = new QFormLayout(fees);
        auto* note = new QLabel("These brokers don't report commissions. The trade history estimates each fill's fee as the rate "
                                "times its quantity and marks it with \"≈\". Leave a field empty for no rate: fees then show "
                                "\"—\" and Net equals Gross.",
                                fees);
        note->setWordWrap(true);
        ff->addRow(note);
        auto make_rate = [&](const QString& broker, bool per_share) {
            auto* e = new QLineEdit(fees);
            e->setObjectName(trades::fee_setting_key(broker, per_share));
            e->setPlaceholderText("no rate");
            e->setText(ctx_.user ? ctx_.user->setting(trades::fee_setting_key(broker, per_share)).toString().trimmed() : QString());
            e->setToolTip(per_share ? "Dollars per share, e.g. 0.005" : "Dollars per option contract, e.g. 0.65");
            connect(e, &QLineEdit::textChanged, e, [e](const QString& t) {
                const bool good = t.trimmed().isEmpty() || trades::parse_fee_rate(t);
                e->setStyleSheet(good ? QString() : "border: 1px solid #c5221f;");
            });
            return e;
        };
        for (const auto& b : fee_brokers) {
            QString name = b;
            if (const auto* e = ctx_.brokers->entry(b)) name = e->name;
            fee_contract_.insert(b, make_rate(b, false));
            fee_share_.insert(b, make_rate(b, true));
            ff->addRow(name + ", per option contract ($)", fee_contract_.value(b));
            ff->addRow(name + ", per share ($)", fee_share_.value(b));
        }
        v->addWidget(fees);
    }
    v->addStretch(1);
}

void TradingPage::save() {
    // The fee estimates first: they don't need an order service. A value that isn't a number of zero or more is refused
    // and the field goes back to what is stored.
    if (auto* u = ctx_.user)
        for (auto* map : {&fee_contract_, &fee_share_})
            for (auto it = map->begin(); it != map->end(); ++it) {
                const QString key = trades::fee_setting_key(it.key(), map == &fee_share_);
                const QString t = it.value()->text().trimmed();
                if (t.isEmpty()) {
                    u->set_setting(key, QString());
                } else if (const auto v = trades::parse_fee_rate(t)) {
                    u->set_setting(key, QString::number(*v, 'g', 10));
                    it.value()->setText(QString::number(*v, 'g', 10));
                } else {
                    it.value()->setText(u->setting(key).toString().trimmed());
                }
            }
    auto* svc = ctx_.orders;
    if (!svc) return;
    const bool retry = ctx_.user && ctx_.user->unsaved_settings().contains(store::keys::trading_enabled.name);
    for (auto it = boxes_.begin(); it != boxes_.end(); ++it) {
        if (!it.value()->isEnabled()) continue;  // greyed out: the stored setting stays as it was
        const QString broker = it.key().section('/', 0, 0), account = it.key().section('/', 1);
        if (retry || svc->account_enabled(broker, account) != it.value()->isChecked()) svc->set_account_enabled(broker, account, it.value()->isChecked());
    }
    orders::OrderService::Limits l;
    l.max_contracts = max_contracts_->value();
    l.max_shares = max_shares_->value();
    l.max_notional = max_notional_->value();
    l.market_quote_max_age_s = market_quote_age_->value();
    l.allow_short_stock = allow_short_stock_->isChecked();
    svc->set_limits(l);
    // The quantity buttons: a value that isn't four positive whole numbers is refused and the field goes back to what is stored.
    auto* u = ctx_.user;
    if (!u) return;
    BracketDefaults b;
    b.stop_atr = bracket_stop_atr_->value();
    b.target_atr = bracket_target_atr_->value();
    b.stop_limit_ticks = bracket_stop_limit_ticks_->value();
    b.trigger_method = market::TriggerMethod(bracket_trigger_method_->currentData().toInt());
    b.trigger_rth = bracket_trigger_rth_->isChecked();
    b.save(*u);
    store::set_setting(*u, store::keys::chart_order_drag_confirm, order_drag_confirm_->isChecked());
    QuickTradeTpslDefaults q;
    q.tp_pct = qt_tp_pct_->value();
    q.sl_pct = qt_sl_pct_->value();
    q.stop_type = market::OrderType(qt_stop_type_->currentData().toInt());
    q.save(*u);
    for (const bool option : {false, true}) {
        auto* edit = option ? qty_options_ : qty_shares_;
        const auto parsed = parse_qty_buttons(edit->text());
        if (parsed.isEmpty()) {
            QStringList parts;
            for (int n : qty_buttons_for(ctx_, option)) parts << QString::number(n);
            edit->setText(parts.join(", "));
            continue;
        }
        QStringList parts;
        for (int n : parsed) parts << QString::number(n);
        store::set_setting(*u, option ? store::keys::trading_qty_buttons_options : store::keys::trading_qty_buttons_shares, parts.join(", "));
        edit->setText(parts.join(", "));
    }
}

// ================================================================ data browser
DataBrowserDialog::DataBrowserDialog(AppContext& ctx, QWidget* parent) : QDialog(parent), ctx_(ctx) {
    setWindowTitle("Data Browser (local store)");
    resize(820, 600);
    auto* v = new QVBoxLayout(this);
    auto* row = new QHBoxLayout();
    query_ = new QComboBox(this);
    query_->addItems({"eod", "intraday", "search", "coverage"});
    symbol_ = new QLineEdit("DEMO1", this);
    from_ = new QLineEdit(QDate::currentDate().addDays(-30).toString(Qt::ISODate), this);
    to_ = new QLineEdit(QDate::currentDate().toString(Qt::ISODate), this);
    interval_ = new QComboBox(this);
    interval_->addItems({"1m", "5m", "1h"});
    auto* run = new QPushButton("Run", this);
    row->addWidget(query_);
    row->addWidget(symbol_, 1);
    row->addWidget(new QLabel("from", this));
    row->addWidget(from_);
    row->addWidget(new QLabel("to", this));
    row->addWidget(to_);
    row->addWidget(interval_);
    row->addWidget(run);
    v->addLayout(row);
    v->addWidget(new QLabel("Queries are served only from the local store and never trigger a network request.", this));
    out_ = new QPlainTextEdit(this);
    out_->setReadOnly(true);
    out_->setFont(QFont("Consolas", 9));
    v->addWidget(out_, 3);
    usage_ = new QTableWidget(0, 2, this);
    usage_->setHorizontalHeaderLabels({"Instrument", "Stored bars"});
    usage_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    v->addWidget(new QLabel(QString("Storage: %1 MB").arg(fmt::number(ctx_.market->file_size() / 1048576.0, 1)), this));
    v->addWidget(usage_, 1);
    for (const auto& u : ctx_.market->usage()) {
        const int r = usage_->rowCount();
        usage_->insertRow(r);
        usage_->setItem(r, 0, new QTableWidgetItem(u.symbol));
        usage_->setItem(r, 1, new QTableWidgetItem(QString::number(u.bars)));
    }
    connect(run, &QPushButton::clicked, this, &DataBrowserDialog::run);
}

void DataBrowserDialog::run() {
    const QString q = query_->currentText(), s = symbol_->text().trimmed();
    const QDate from = QDate::fromString(from_->text(), Qt::ISODate), to = QDate::fromString(to_->text(), Qt::ISODate);
    QJsonDocument doc;
    auto* api = ctx_.local_api;
    if (q == "eod") doc = QJsonDocument(api->eod(s, from, to));
    else if (q == "intraday")
        doc = QJsonDocument(api->intraday(s, interval_->currentText(), QDateTime(from, QTime(0, 0), QTimeZone::UTC).toSecsSinceEpoch(),
                                          QDateTime(to.addDays(1), QTime(0, 0), QTimeZone::UTC).toSecsSinceEpoch()));
    else if (q == "search") doc = QJsonDocument(api->search(s, 30));
    else doc = QJsonDocument(api->coverage(s));
    QString text = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    if (text.size() > 400000) text = text.left(400000) + "\n... (truncated)";
    out_->setPlainText(text);
}

bool confirm_plugin_trust(QWidget* parent, const QString& path, const QString& sha256, const QString& name) {
    QMessageBox box(parent);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle("Load native indicator plugin?");
    box.setText("This indicator is native code. It runs with your user privileges inside SWA and is <b>not sandboxed</b>.");
    box.setInformativeText(QString("Path: %1\nSHA-256: %2\nSelf-declared name: %3\nSignature not checked.\n\nLoad it only if you trust its source.")
                               .arg(path, sha256, name.isEmpty() ? QString("unknown until loaded") : name));
    box.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
    box.setDefaultButton(QMessageBox::No);
    return box.exec() == QMessageBox::Yes;
}

}  // namespace swa::ui
