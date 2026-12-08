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
// search, type, session, live, indicators, drawing, layers, and new_chart (the + beside the chart's tab,
// which belongs to the dock area rather than the chart's toolbar).
const QVector<ChartToolbarButton>& chart_toolbar_buttons();

struct ChartPrefs {
    Interval default_interval{Interval::M5};  // new chart windows
    bool show_name{false};                    // the company name beside the symbol
    bool show_outside_hours{false};           // the "source bars outside the session hidden" note
    QVector<QString> hidden_buttons;          // keys from chart_toolbar_buttons()
    bool new_chart_split{false};              // a chart's "new chart": split beside it (else a tab in its area)
    // The Option Chain window (Phase 3, owner decision): opens docked below the charts (default) or
    // floating; and the risk-free rate, in percent, for local IV and greeks.
    bool chain_floating{false};
    double risk_free_rate_pct{4.0};
    bool button_shown(const QString& key) const { return !hidden_buttons.contains(key); }
};

ChartPrefs load_chart_prefs(store::UserStore& user);
void save_chart_prefs(store::UserStore& user, const ChartPrefs& p);

}  // namespace swa::ui
