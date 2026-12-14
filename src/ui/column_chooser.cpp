// SPDX-License-Identifier: Apache-2.0
#include "ui/column_chooser.hpp"

#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include "store/stores.hpp"

namespace swa::ui {

namespace {

// Our own changes to the header are not the user's: they are neither saved as widths nor start a save.
struct Applying {
    bool& flag;
    bool before;
    explicit Applying(bool& f) : flag(f), before(f) { flag = true; }
    ~Applying() { flag = before; }
};

}  // namespace

ColumnChooser::ColumnChooser(QTableView* view, store::UserStore* user, const QString& key, const Options& options)
    : QObject(view), view_(view), header_(view->horizontalHeader()), user_(user), key_(key), options_(options) {
    if (auto* model = view->model())
        for (int i = 0; i < model->columnCount(); ++i) names_ << model->headerData(i, Qt::Horizontal).toString();
    header_->setSectionsMovable(true);
    header_->setFirstSectionMovable(true);
    timer_ = new QTimer(this);
    timer_->setSingleShot(true);
    timer_->setInterval(400);  // dragging changes widths and places often: save once it settles
    connect(timer_, &QTimer::timeout, this, &ColumnChooser::save);
    load();
    connect(header_, &QHeaderView::sectionMoved, this, [this] {
        if (!applying_) timer_->start();
    });
    connect(header_, &QHeaderView::sectionResized, this, [this](int logical, int, int size) {
        if (applying_ || size <= 0 || logical < 0 || logical >= names_.size() || header_->isSectionHidden(logical)) return;
        widths_[name_of(logical)] = size;  // the user dragged an edge (or double-clicked it to fit)
        timer_->start();
    });
    header_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header_, &QHeaderView::customContextMenuRequested, this, [this](const QPoint& p) { show_menu(header_->mapToGlobal(p)); });
}

QStringList ColumnChooser::order() const {
    QStringList out;
    for (int v = 0; v < header_->count(); ++v) out << name_of(header_->logicalIndex(v));
    return out;
}

QStringList ColumnChooser::shown() const {
    QStringList out;
    for (const auto& n : order())
        if (!hidden_.contains(n)) out << n;
    return out;
}

bool ColumnChooser::is_shown(const QString& name) const { return names_.contains(name) && !hidden_.contains(name); }

bool ColumnChooser::can_hide(const QString& name) const {
    for (const auto& n : names_)
        if (n != name && is_shown(n) && !options_.view_dependent.contains(n)) return true;
    return false;
}

QString ColumnChooser::label(const QString& name) const {
    const auto it = options_.view_dependent.constFind(name);
    return it == options_.view_dependent.constEnd() ? name : QString("%1 (%2)").arg(name, *it);
}

// The saved order, then every column it doesn't know (a later version's) after the column that precedes it in the
// default order. A saved name that is no longer a column is dropped.
QStringList ColumnChooser::merged_order(const QStringList& saved) const {
    QStringList out;
    for (const auto& n : saved)
        if (names_.contains(n) && !out.contains(n)) out << n;
    for (int i = 0; i < names_.size(); ++i) {
        if (out.contains(names_[i])) continue;
        int at = 0;
        for (int j = i - 1; j >= 0; --j)
            if (const int p = out.indexOf(names_[j]); p >= 0) {
                at = p + 1;
                break;
            }
        out.insert(at, names_[i]);
    }
    return out;
}

void ColumnChooser::load() {
    QStringList saved_order, saved_hidden;
    bool have = false;
    widths_.clear();
    const QString raw = user_ ? user_->setting(key_).toString() : QString();
    if (!raw.isEmpty()) {
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(raw.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            have = true;
            const auto o = doc.object();
            for (const auto& v : o["order"].toArray()) saved_order << v.toString();
            for (const auto& v : o["hidden"].toArray()) saved_hidden << v.toString();
            const auto w = o["widths"].toObject();
            for (auto it = w.begin(); it != w.end(); ++it)
                if (names_.contains(it.key()) && it.value().toInt() > 0) widths_[it.key()] = it.value().toInt();
        }
    }
    hidden_.clear();
    for (const auto& n : options_.default_hidden)
        if (names_.contains(n) && (!have || !saved_order.contains(n))) hidden_.insert(n);  // a column the user hasn't met yet
    for (const auto& n : saved_hidden)
        if (names_.contains(n)) hidden_.insert(n);
    if (!can_hide(QString())) {  // a saved layout that shows nothing is no layout
        hidden_.clear();
        for (const auto& n : options_.default_hidden)
            if (names_.contains(n)) hidden_.insert(n);
    }
    Applying guard(applying_);
    apply_order(merged_order(saved_order));
    apply_visibility();
    apply_widths();
}

void ColumnChooser::save() {
    if (!user_) return;
    QJsonArray ord, hidden;
    for (const auto& n : order()) {
        ord << n;
        if (hidden_.contains(n)) hidden << n;
    }
    QJsonObject widths;
    for (auto it = widths_.begin(); it != widths_.end(); ++it)
        if (names_.contains(it.key())) widths[it.key()] = it.value();
    user_->set_setting(key_, QString::fromUtf8(QJsonDocument(QJsonObject{{"order", ord}, {"hidden", hidden}, {"widths", widths}}).toJson(QJsonDocument::Compact)));
}

void ColumnChooser::apply_order(const QStringList& order) {
    Applying guard(applying_);
    for (int i = 0; i < order.size(); ++i) {
        const int logical = logical_of(order[i]);
        if (logical < 0) continue;
        const int visual = header_->visualIndex(logical);
        if (visual != i) header_->moveSection(visual, i);
    }
}

void ColumnChooser::apply_visibility() {
    Applying guard(applying_);
    for (int i = 0; i < names_.size(); ++i) {
        const bool want = hidden_.contains(names_[i]) || forced_.contains(names_[i]);
        if (header_->isSectionHidden(i) != want) header_->setSectionHidden(i, want);
    }
}

void ColumnChooser::apply_widths() {
    Applying guard(applying_);
    for (auto it = widths_.begin(); it != widths_.end(); ++it)
        if (const int logical = logical_of(it.key()); logical >= 0 && !header_->isSectionHidden(logical)) header_->resizeSection(logical, it.value());
}

void ColumnChooser::refit() {
    if (!options_.fit_to_contents) return;
    Applying guard(applying_);
    for (int i = 0; i < names_.size(); ++i)
        if (!header_->isSectionHidden(i) && !widths_.contains(names_[i])) view_->resizeColumnToContents(i);
}

bool ColumnChooser::set_shown(const QString& name, bool on) {
    if (!names_.contains(name)) return false;
    if (on) hidden_.remove(name);
    else if (!can_hide(name)) return false;
    else hidden_.insert(name);
    apply_visibility();
    apply_widths();  // a column shown again comes back at the width the user gave it
    refit();
    save();
    return true;
}

void ColumnChooser::set_layout(const QStringList& order, const QStringList& shown) {
    QSet<QString> hidden;
    bool any = false;
    for (const auto& n : names_) {
        if (shown.contains(n)) any = any || !options_.view_dependent.contains(n);
        else hidden.insert(n);
    }
    if (!any) return;  // at least one column that doesn't depend on the view
    hidden_ = hidden;
    apply_order(merged_order(order));
    apply_visibility();
    apply_widths();
    refit();
    save();
}

void ColumnChooser::reset() {
    hidden_.clear();
    for (const auto& n : options_.default_hidden)
        if (names_.contains(n)) hidden_.insert(n);
    widths_.clear();
    apply_order(names_);
    apply_visibility();
    {
        Applying guard(applying_);
        for (int i = 0; i < names_.size(); ++i) header_->resizeSection(i, header_->defaultSectionSize());
    }
    refit();
    save();
}

void ColumnChooser::set_forced_hidden(const QString& name, bool hidden) {
    if (hidden == forced_.contains(name)) return;
    if (hidden) forced_.insert(name);
    else forced_.remove(name);
    apply_visibility();
    refit();
}

std::unique_ptr<QMenu> ColumnChooser::make_menu(QWidget* parent) {
    auto menu = std::make_unique<QMenu>(parent);
    for (const auto& n : order()) {
        auto* a = menu->addAction(label(n));
        a->setCheckable(true);
        a->setChecked(is_shown(n));
        a->setData(n);
        a->setEnabled(!is_shown(n) || can_hide(n));  // the last column can't be hidden
        connect(a, &QAction::triggered, this, [this, n](bool on) { set_shown(n, on); });
    }
    menu->addSeparator();
    // After the menu has closed, so the dialog isn't opened from inside a menu.
    connect(menu->addAction("Columns…"), &QAction::triggered, this, [this] { QTimer::singleShot(0, this, [this] { edit(); }); });
    connect(menu->addAction("Reset columns"), &QAction::triggered, this, [this] { reset(); });
    return menu;
}

void ColumnChooser::show_menu(const QPoint& global_pos) {
    const auto menu = make_menu(view_);
    menu->exec(global_pos);
}

void ColumnChooser::edit() {
    QDialog d(view_->window());
    d.setObjectName("columnsDialog");
    d.setWindowTitle("Columns");
    d.resize(380, 500);  // every column in view without scrolling
    auto* v = new QVBoxLayout(&d);
    v->addWidget(new QLabel("Tick the columns to show. Drag a column to move it.", &d));
    auto* list = new QListWidget(&d);
    list->setObjectName("columnsList");
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setDefaultDropAction(Qt::MoveAction);
    v->addWidget(list, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults, &d);
    v->addWidget(buttons);

    auto validate = [this, list, buttons] {  // at least one column that doesn't depend on the view
        bool ok = false;
        for (int i = 0; i < list->count(); ++i) {
            const auto* it = list->item(i);
            if (it->checkState() == Qt::Checked && !options_.view_dependent.contains(it->data(Qt::UserRole).toString())) ok = true;
        }
        buttons->button(QDialogButtonBox::Ok)->setEnabled(ok);
    };
    auto fill = [this, list, validate](const QStringList& order, const QSet<QString>& hidden) {
        {
            const QSignalBlocker block(list);
            list->clear();
            for (const auto& n : order) {
                auto* it = new QListWidgetItem(label(n), list);
                it->setData(Qt::UserRole, n);
                it->setCheckState(hidden.contains(n) ? Qt::Unchecked : Qt::Checked);
            }
        }
        validate();
    };
    fill(order(), hidden_);
    connect(list, &QListWidget::itemChanged, &d, validate);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &d, [this, fill] {
        QSet<QString> hidden;
        for (const auto& n : options_.default_hidden)
            if (names_.contains(n)) hidden.insert(n);
        fill(names_, hidden);
    });
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;
    QStringList ord, chosen;
    for (int i = 0; i < list->count(); ++i) {
        const QString n = list->item(i)->data(Qt::UserRole).toString();
        ord << n;
        if (list->item(i)->checkState() == Qt::Checked) chosen << n;
    }
    set_layout(ord, chosen);
}

}  // namespace swa::ui
