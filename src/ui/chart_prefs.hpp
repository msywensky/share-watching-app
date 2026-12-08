// SPDX-License-Identifier: Apache-2.0
// Settings -> Charts: preferences every chart window follows (stored in the user database, so per
// machine). Each chart's own settings dialog still changes that chart; these are the defaults and
// what its toolbar shows.
#pragma once

#include <QString>
#include <QVector>

#include "base/types.hpp"

namespace swa::store {
class UserStore;
}

namespace swa::ui {

// A toolbar button that can be hidden. The link dot, symbol box, timeframe and the chart settings
// button (the way back to chart type and session) are always shown.
struct ChartToolbarButton {
    QString key, label;
};
const QVector<ChartToolbarButton>& chart_toolbar_buttons();  // search, type, session, live, indicators, drawing, layers

struct ChartPrefs {
    Interval default_interval{Interval::M5};  // new chart windows
    bool show_name{false};                    // the company name beside the symbol
    bool show_outside_hours{false};           // the "source bars outside the session hidden" note
    QVector<QString> hidden_buttons;          // keys from chart_toolbar_buttons()
    bool button_shown(const QString& key) const { return !hidden_buttons.contains(key); }
};

ChartPrefs load_chart_prefs(store::UserStore& user);
void save_chart_prefs(store::UserStore& user, const ChartPrefs& p);

}  // namespace swa::ui
