// SPDX-License-Identifier: Apache-2.0
// The user interface font (Settings -> Display): a family and a point size, each "system default"
// when unset. Stored in the user database, so every machine keeps its own (a size that suits a
// Windows desktop can be too small on a Linux one).
#pragma once

#include <QFont>
#include <QString>

namespace swa::store {
class UserStore;
}

namespace swa::ui {

struct UiFont {
    QString family;     // "" = the system's
    double size{0};     // points; 0 = the system's
    static constexpr double kMinSize = 6, kMaxSize = 32;
};

// The font the app started with (the platform's default), captured on the first call.
QFont system_ui_font();
UiFont load_ui_font(store::UserStore& user);
void save_ui_font(store::UserStore& user, const UiFont& f);
// The system font with the user's family and size applied.
QFont resolve_ui_font(const UiFont& f);
// Sets the application font; every widget without a font of its own follows it.
void apply_ui_font(const UiFont& f);

}  // namespace swa::ui
