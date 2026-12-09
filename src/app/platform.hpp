// SPDX-License-Identifier: Apache-2.0
// The Qt platform on Linux. On a Wayland session the app runs through XWayland ("xcb") when it can: the
// docking library's floating windows need to place themselves, which Wayland does not allow, and a floating
// window there showed doubled title bars, covered the charts and once froze the desktop (GNOME, Fedora).
// Setting QT_QPA_PLATFORM yourself (for example to "wayland") always wins.
#pragma once

#include <QByteArray>

namespace swa::app {

// The platform to use instead of Qt's choice, or empty to leave it to Qt. Pure, for the tests; main() passes
// the environment.
inline QByteArray linux_platform_override(const QByteArray& qt_qpa_platform, const QByteArray& xdg_session_type,
                                          const QByteArray& wayland_display, const QByteArray& display) {
    if (!qt_qpa_platform.isEmpty()) return {};  // the user's choice
    const bool wayland = xdg_session_type.toLower() == "wayland" || !wayland_display.isEmpty();
    if (!wayland || display.isEmpty()) return {};  // not Wayland, or no XWayland to fall back to
    return "xcb";
}

}  // namespace swa::app
