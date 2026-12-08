// SPDX-License-Identifier: Apache-2.0
#include "ui/link_button.hpp"

#include <QMenu>

#include <algorithm>

namespace swa::ui {

namespace {
const QColor kLinkColours[kLinkGroups] = {QColor(128, 128, 128), QColor(239, 83, 80), QColor(38, 166, 154), QColor(41, 98, 255),
                                          QColor(255, 235, 59)};
const char* kLinkNames[kLinkGroups] = {"No link", "Red", "Green", "Blue", "Yellow"};
}  // namespace

QColor link_colour(int group) { return kLinkColours[std::clamp(group, 0, kLinkGroups - 1)]; }
QString link_name(int group) { return QString::fromLatin1(kLinkNames[std::clamp(group, 0, kLinkGroups - 1)]); }

LinkButton::LinkButton(QWidget* parent) : QToolButton(parent) {
    setText(QStringLiteral("●"));
    setAutoRaise(true);
    // Scoped to the button, so its group menu keeps the application's style.
    setObjectName("linkButton");
    auto* menu = new QMenu(this);
    for (int i = 0; i < kLinkGroups; ++i) {
        QPixmap dot(12, 12);
        dot.fill(link_colour(i));
        menu->addAction(QIcon(dot), link_name(i), this, [this, i] {
            set_group(i);
            Q_EMIT group_chosen(i);
        });
    }
    setMenu(menu);
    setPopupMode(QToolButton::InstantPopup);
    set_group(0);
}

void LinkButton::set_group(int g) {
    group_ = std::clamp(g, 0, kLinkGroups - 1);
    setStyleSheet(QString("QToolButton#linkButton { color: %1; font-size: 14px; }").arg(link_colour(group_).name()));
    setToolTip(QString("Symbol-link group: %1").arg(link_name(group_)));
}

}  // namespace swa::ui
