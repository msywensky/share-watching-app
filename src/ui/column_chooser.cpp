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
#include <QTreeView>
#include <QVBoxLayout>

#include <algorithm>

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

QHeaderView* header_of(QAbstractItemView* view) {
    if (auto* t = qobject_cast<QTableView*>(view)) return t->horizontalHeader();
    return qobject_cast<QTreeView*>(view)->header();
}

QStringList names_of(const QAbstractItemModel* model) {
    QStringList out;
    for (int i = 0; model && i < model->columnCount(); ++i) {
        const QString own = model->headerData(i, Qt::Horizontal, kColumnNameRole).toString();
        out << (own.isEmpty() ? model->headerData(i, Qt::Horizontal).toString() : own);
    }
    return out;
}

// The column that fills the space left at the right edge; -1 when none does.
int stretched_last(const QHeaderView* h) {
    if (!h->stretchLastSection()) return -1;
    for (int v = h->count() - 1; v >= 0; --v)
        if (const int logical = h->logicalIndex(v); !h->isSectionHidden(logical)) return logical;
    return -1;
}

bool sized_by_hand(const QHeaderView* h, int logical) {
    const auto mode = h->sectionResizeMode(logical);
    return mode != QHeaderView::Stretch && mode != QHeaderView::ResizeToContents && logical != stretched_last(h);
}

}  // namespace

QString column_layout_json(const QStringList& order, const QStringList& hidden, const QHash<QString, int>& widths) {
    QJsonObject w;
    for (auto it = widths.cbegin(); it != widths.cend(); ++it) w[it.key()] = it.value();
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"order", QJsonArray::fromStringList(order)},
                                                       {"hidden", QJsonArray::fromStringList(hidden)},
                                                       {"widths", w}})
                                 .toJson(QJsonDocument::Compact));
}

void convert_header_state(QAbstractItemView* view, store::UserStore* user, const QString& old_key, const QString& key,
                          const std::function<bool(const QString&)>& keep_width) {
    if (!user || !user->has_setting(old_key) || user->has_setting(key)) return;
    const QStringList names = names_of(view->model());
    // Restored on a header of its own: the state holds more than the layout (resize modes, sizes), and the table keeps its own.
    QHeaderView old(Qt::Horizontal);
    old.setModel(view->model());
    if (old.restoreState(QByteArray::fromBase64(user->setting(old_key).toString().toLatin1())) && old.count() == names.size()) {
        QStringList order;
        QHash<QString, int> widths;
        for (int v = 0; v < old.count(); ++v) {
            const int logical = old.logicalIndex(v);
            const QString& name = names[logical];
            order << name;
            const int w = old.sectionSize(logical);
            if (w > 0 && w != old.defaultSectionSize() && sized_by_hand(&old, logical) && (!keep_width || keep_width(name))) widths[name] = w;
        }
        user->set_setting(key, column_layout_json(order, {}, widths));
    }
    user->remove_setting(old_key);  // queued behind the new one
}

ColumnChooser::ColumnChooser(QAbstractItemView* view, store::UserStore* user, const QString& key, const Options& options)
    : QObject(view), view_(view), header_(header_of(view)), user_(user), key_(key), options_(options) {
    names_ = names_of(view->model());
    header_->setSectionsMovable(true);
    header_->setFirstSectionMovable(true);
    timer_ = new QTimer(this);
    timer_->setSingleShot(true);
    timer_->setInterval(400);  // dragging changes widths and places often: save once it settles
    connect(timer_, &QTimer::timeout, this, &ColumnChooser::save);
    load();
    connect(header_, &QHeaderView::sectionMoved, this, [this] {
        if (applying_ || resetting_) return;
        order_ = with_absent(order());
        timer_->start();
        if (header_->stretchLastSection())  // another column may stretch now: the one before gets its own width back
            QTimer::singleShot(0, this, [this] {
                apply_widths();
                refit();
            });
    });
    connect(header_, &QHeaderView::sectionResized, this, [this](int logical, int, int size) {
        if (applying_ || resetting_ || size <= 0 || logical < 0 || logical >= names_.size() || header_->isSectionHidden(logical)) return;
        if (!sized_by_hand(header_, logical)) return;
        const QString name = name_of(logical);
        // The header putting back the width a column had before it stretched, not the user.
        if (!widths_.contains(name) && (size == fitted_.value(name) || size == header_->defaultSectionSize())) return;
        widths_[name] = size;  // the user dragged an edge (or double-clicked it to fit)
        timer_->start();
    });
    if (auto* model = view->model()) {
        connect(model, &QAbstractItemModel::modelAboutToBeReset, this, [this] { resetting_ = true; });
        connect(model, &QAbstractItemModel::modelReset, this, &ColumnChooser::columns_changed);  // after the header's own slot
    }
    header_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header_, &QHeaderView::customContextMenuRequested, this, [this](const QPoint& p) { show_menu(header_->mapToGlobal(p)); });
}

void ColumnChooser::columns_changed() {
    // A closing tree deletes its header, then its model, which resets as it goes.
    if (!header_) return;
    const QStringList names = names_of(view_->model());
    if (names != names_) {
        names_ = names;
        fitted_.clear();
    }
    apply_order(merged_order(order_));
    apply_visibility();
    apply_widths();
    resetting_ = false;
}

// `present` with the columns that aren't there now put back after the one that precedes them in the remembered order.
QStringList ColumnChooser::with_absent(QStringList present) const {
    if (!options_.columns_vary) return present;
    for (int i = 0; i < order_.size(); ++i) {
        if (present.contains(order_[i])) continue;
        const int before = i > 0 ? int(present.indexOf(order_[i - 1])) : -1;
        present.insert(before + 1, order_[i]);
    }
    return present;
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
                if ((options_.columns_vary || names_.contains(it.key())) && it.value().toInt() > 0) widths_[it.key()] = it.value().toInt();
        }
    }
    hidden_.clear();
    for (const auto& n : options_.default_hidden)
        if (names_.contains(n) && (!have || !saved_order.contains(n))) hidden_.insert(n);  // a column the user hasn't met yet
    for (const auto& n : saved_hidden)
        if (options_.hiding && names_.contains(n)) hidden_.insert(n);
    if (!can_hide(QString())) {  // a saved layout that shows nothing is no layout
        hidden_.clear();
        for (const auto& n : options_.default_hidden)
            if (names_.contains(n)) hidden_.insert(n);
    }
    Applying guard(applying_);
    order_ = saved_order;
    order_.removeDuplicates();
    apply_order(merged_order(order_));
    apply_visibility();
    apply_widths();
}

void ColumnChooser::save() {
    order_ = with_absent(order());
    if (!user_) return;
    QStringList hidden;
    for (const auto& n : order_)
        if (hidden_.contains(n)) hidden << n;
    QHash<QString, int> widths;
    for (auto it = widths_.cbegin(); it != widths_.cend(); ++it)
        if (options_.columns_vary || names_.contains(it.key())) widths[it.key()] = it.value();
    user_->set_setting(key_, column_layout_json(order_, hidden, widths));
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

void ColumnChooser::refit(bool grow_only) {
    if (!options_.fit_to_contents) return;
    Applying guard(applying_);
    if (!grow_only) fitted_.clear();
    for (int i = 0; i < names_.size(); ++i) {
        const QString& name = names_[i];
        if (header_->isSectionHidden(i) || widths_.contains(name)) continue;
        // As the views' resizeColumnToContents: the widest cell, or the header's text.
        const int want = std::max(view_->sizeHintForColumn(i), header_->sectionSizeHint(i));
        if (want <= 0 || (grow_only && want <= fitted_.value(name))) continue;
        fitted_[name] = want;
        header_->resizeSection(i, want);
    }
}

void ColumnChooser::fit_all() {
    widths_.clear();
    refit();
    save();
}

bool ColumnChooser::set_shown(const QString& name, bool on) {
    if (!options_.hiding || !names_.contains(name)) return false;
    const bool was = is_shown(name);
    if (on) hidden_.remove(name);
    else if (!can_hide(name)) return false;
    else hidden_.insert(name);
    apply_visibility();
    apply_widths();  // a column shown again comes back at the width the user gave it
    refit();
    save();
    if (was != on) Q_EMIT shown_changed();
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
    if (!options_.hiding) hidden.clear();
    const bool changed = hidden != hidden_;
    hidden_ = hidden;
    apply_order(merged_order(order));
    apply_visibility();
    apply_widths();
    refit();
    save();
    if (changed) Q_EMIT shown_changed();
}

void ColumnChooser::reset() {
    const auto was = hidden_;
    order_.clear();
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
    if (was != hidden_) Q_EMIT shown_changed();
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
    for (const auto& n : options_.hiding ? order() : QStringList()) {
        auto* a = menu->addAction(label(n));
        a->setCheckable(true);
        a->setChecked(is_shown(n));
        a->setData(n);
        a->setEnabled(!is_shown(n) || can_hide(n));  // the last column can't be hidden
        connect(a, &QAction::triggered, this, [this, n](bool on) { set_shown(n, on); });
    }
    if (options_.hiding) menu->addSeparator();
    // After the menu has closed, so the dialog isn't opened from inside a menu.
    connect(menu->addAction(options_.hiding ? "Columns…" : "Column order…"), &QAction::triggered, this, [this] { QTimer::singleShot(0, this, [this] { edit(); }); });
    if (options_.extra_actions) options_.extra_actions(*menu);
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
    d.setWindowTitle(options_.hiding ? "Columns" : "Column order");
    d.resize(380, 500);  // every column in view without scrolling
    auto* v = new QVBoxLayout(&d);
    v->addWidget(new QLabel(options_.hiding ? "Tick the columns to show. Drag a column to move it." : "Drag a column to move it.", &d));
    auto* list = new QListWidget(&d);
    list->setObjectName("columnsList");
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setDefaultDropAction(Qt::MoveAction);
    v->addWidget(list, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults, &d);
    v->addWidget(buttons);

    auto validate = [this, list, buttons] {  // at least one column that doesn't depend on the view
        bool ok = !options_.hiding;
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
                if (options_.hiding) it->setCheckState(hidden.contains(n) ? Qt::Unchecked : Qt::Checked);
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
        if (!options_.hiding || list->item(i)->checkState() == Qt::Checked) chosen << n;
    }
    set_layout(ord, chosen);
}

}  // namespace swa::ui
