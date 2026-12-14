// SPDX-License-Identifier: Apache-2.0
// swa_ui: which columns a table shows, in which order and how wide, chosen by the user and kept by column name.
//
// One ColumnChooser sits on one QTableView whose model holds every column (a column is hidden in the header, never
// removed from the model, so a change never resets the model). The user changes the layout in three ways: dragging a
// header (reorder), the header's right-click menu (tick a column on or off, "Columns…", "Reset columns"), and the
// "Columns…" dialog (tick and drag a list). The layout is saved as one user setting holding the order, the hidden
// names and the widths the user set, all by name: a column added in a later version appears next to the column that
// precedes it in the default order, and one that was removed is dropped, where Qt's own saved header state would be
// discarded whole when the column count changes.
//
// A column can depend on the view (the Portfolio's Account column shows only in the All view): the panel hides it
// with set_forced_hidden, which is never saved, so it does not overwrite the user's choice.
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

#include <memory>

class QHeaderView;
class QMenu;
class QPoint;
class QTableView;
class QTimer;
class QWidget;

namespace swa::store {
class UserStore;
}

namespace swa::ui {

struct ColumnOptions {
    // Columns that start hidden (and are hidden again by Reset columns).
    QStringList default_hidden;
    // Columns that depend on the view, with the note the menu and the dialog add after the name ("All view only").
    // They don't count as a visible column: at least one other column always stays shown.
    QHash<QString, QString> view_dependent;
    // Columns the user has not widened are sized to their contents (the panel calls refit() after the rows change).
    bool fit_to_contents{false};
};

class ColumnChooser : public QObject {
    Q_OBJECT
public:
    using Options = ColumnOptions;

    // `view` has its model set; `key` is the user setting that holds the layout. `user` may be null (nothing is kept).
    ColumnChooser(QTableView* view, store::UserStore* user, const QString& key, const Options& options = {});

    QStringList order() const;                  // every column, left to right, hidden ones in their place
    QStringList shown() const;                  // the columns the user chose to show, left to right
    bool is_shown(const QString& name) const;  // chosen: a view-dependent column may still be hidden by the view
    bool can_hide(const QString& name) const;  // another column that doesn't depend on the view stays shown
    bool set_shown(const QString& name, bool on);  // false: refused (the last column) or unknown
    void set_layout(const QStringList& order, const QStringList& shown);  // saved at once
    void reset();                               // default order, default columns, widths forgotten
    void set_forced_hidden(const QString& name, bool hidden);
    bool has_width(const QString& name) const { return widths_.contains(name); }  // the user sized it
    void refit();  // size the columns the user has not sized to their contents (only with Options::fit_to_contents)

    // The right-click menu: a checkable entry per column in the current order, then "Columns…" and "Reset columns".
    std::unique_ptr<QMenu> make_menu(QWidget* parent);
    void show_menu(const QPoint& global_pos);
    void edit();  // the "Columns…" dialog (modal)

private:
    QString name_of(int logical) const { return names_.value(logical); }
    int logical_of(const QString& name) const { return names_.indexOf(name); }
    QStringList merged_order(const QStringList& saved) const;
    void load();
    void save();
    void apply_order(const QStringList& order);
    void apply_visibility();
    void apply_widths();
    QString label(const QString& name) const;

    QTableView* view_;
    QHeaderView* header_;
    store::UserStore* user_;
    QString key_;
    Options options_;
    QStringList names_;           // the model's columns in model order: the default order
    QSet<QString> hidden_;        // the user's choice
    QSet<QString> forced_;        // hidden by the view, not saved
    QHash<QString, int> widths_;  // set by the user, not by refit()
    bool applying_{false};        // our own changes to the header are not the user's
    QTimer* timer_{nullptr};      // saves a while after dragging settles
};

}  // namespace swa::ui
