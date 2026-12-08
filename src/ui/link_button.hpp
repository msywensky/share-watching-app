// SPDX-License-Identifier: Apache-2.0
// The symbol-link button (a coloured dot with a group menu), shared by chart windows and the panels
// that send symbols to charts (watchlist, portfolio, later the option chain). Windows and panels in
// the same colour group follow each other's symbol; group 0 is "No link".
#pragma once

#include <QColor>
#include <QString>
#include <QToolButton>

namespace swa::ui {

constexpr int kLinkGroups = 5;  // No link, Red, Green, Blue, Yellow
QColor link_colour(int group);
QString link_name(int group);

class LinkButton : public QToolButton {
    Q_OBJECT
public:
    explicit LinkButton(QWidget* parent = nullptr);
    int group() const { return group_; }
    // Sets the group without emitting group_chosen (restoring state).
    void set_group(int g);

Q_SIGNALS:
    void group_chosen(int group);  // the user picked a group from the menu

private:
    int group_{0};
};

}  // namespace swa::ui
