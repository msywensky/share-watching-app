// SPDX-License-Identifier: Apache-2.0
#include "ui/ui_font.hpp"

#include <QApplication>
#include <QHash>

#include <algorithm>

#include "store/setting_keys.hpp"
#include "store/stores.hpp"

namespace swa::ui {

QFont system_ui_font() {
    static const QFont f = QApplication::font();
    return f;
}

namespace {
// Widget classes the platform may give a font of their own (Windows: menus, the status bar, item
// views, tooltips, message boxes...). The application font alone doesn't reach them, so each is
// set too, scaled like the main font so the usual proportions stay.
constexpr const char* kClassFonts[] = {"QMenu",       "QMenuBar",       "QMessageBox",       "QTipLabel",   "QStatusBar",
                                       "QHeaderView", "QAbstractItemView", "QComboMenuItem", "QTabBar",     "QDockWidget",
                                       "QLabel",      "QAbstractButton", "QLineEdit",        "QComboBox",   "QAbstractSpinBox",
                                       "QGroupBox",   "QSmallFont",      "QMiniFont"};

const QHash<QString, QFont>& system_class_fonts() {
    static const QHash<QString, QFont> fonts = [] {
        QHash<QString, QFont> h;
        for (const char* c : kClassFonts) h.insert(QString::fromLatin1(c), QApplication::font(c));
        return h;
    }();
    return fonts;
}
}  // namespace

UiFont load_ui_font(store::UserStore& user) {
    UiFont f;
    f.family = store::get_setting(user, store::keys::ui_font_family).trimmed();
    const double size = store::get_setting(user, store::keys::ui_font_size);
    f.size = size > 0 ? std::clamp(size, UiFont::kMinSize, UiFont::kMaxSize) : 0;
    return f;
}

void save_ui_font(store::UserStore& user, const UiFont& f) {
    store::set_setting(user, store::keys::ui_font_family, f.family);
    store::set_setting(user, store::keys::ui_font_size, f.size > 0 ? std::clamp(f.size, UiFont::kMinSize, UiFont::kMaxSize) : 0.0);
}

QFont resolve_ui_font(const UiFont& u) {
    QFont f = system_ui_font();
    if (!u.family.isEmpty()) f.setFamily(u.family);
    if (u.size > 0) f.setPointSizeF(std::clamp(u.size, UiFont::kMinSize, UiFont::kMaxSize));
    return f;
}

void apply_ui_font(const UiFont& u) {
    const QFont sys = system_ui_font();  // captured before the first change
    const auto& classes = system_class_fonts();
    const QFont f = resolve_ui_font(u);
    QApplication::setFont(f);
    const double scale = sys.pointSizeF() > 0 ? f.pointSizeF() / sys.pointSizeF() : 1.0;
    for (auto it = classes.begin(); it != classes.end(); ++it) {
        QFont cf = it.value();
        if (!u.family.isEmpty()) cf.setFamily(u.family);
        if (cf.pointSizeF() > 0) cf.setPointSizeF(std::max(UiFont::kMinSize * 0.75, cf.pointSizeF() * scale));
        QApplication::setFont(cf, it.key().toLatin1().constData());
    }
}

}  // namespace swa::ui
