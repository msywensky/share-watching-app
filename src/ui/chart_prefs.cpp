// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_prefs.hpp"

#include "store/stores.hpp"

namespace swa::ui {

const QVector<ChartToolbarButton>& chart_toolbar_buttons() {
    static const QVector<ChartToolbarButton> b = {
        {"search", "Search symbols (\U0001F50D)"}, {"type", "Chart type"},       {"session", "Regular / extended hours (RTH/ETH)"},
        {"live", "Live updates"},                   {"indicators", "Indicators"}, {"drawing", "Drawing tools (✎)"},
        {"trades", "Trades (your trades on the chart)"},
        {"layers", "Layer manager"},
        {"new_chart", "New chart (+ beside the chart's tab)"},
    };
    return b;
}

ChartPrefs load_chart_prefs(store::UserStore& user) {
    ChartPrefs p;
    p.default_interval = interval_from(user.setting("chart_default_interval", "5m").toString()).value_or(Interval::M5);
    p.show_name = user.setting("chart_show_name", false).toBool();
    p.show_outside_hours = user.setting("show_outside_hours_notice", false).toBool();
    p.new_chart_split = user.setting("chart_new_chart_split", false).toBool();
    p.chain_floating = user.setting("option_chain_floating", false).toBool();
    p.risk_free_rate_pct = user.setting("option_risk_free_rate_pct", 4.0).toDouble();
    for (const auto& b : chart_toolbar_buttons())
        if (!user.setting("chart_button_" + b.key, true).toBool()) p.hidden_buttons << b.key;
    return p;
}

void save_chart_prefs(store::UserStore& user, const ChartPrefs& p) {
    user.set_setting("chart_default_interval", interval_name(p.default_interval));
    user.set_setting("chart_show_name", p.show_name);
    user.set_setting("show_outside_hours_notice", p.show_outside_hours);
    user.set_setting("chart_new_chart_split", p.new_chart_split);
    user.set_setting("option_chain_floating", p.chain_floating);
    user.set_setting("option_risk_free_rate_pct", p.risk_free_rate_pct);
    for (const auto& b : chart_toolbar_buttons()) user.set_setting("chart_button_" + b.key, p.button_shown(b.key));
}

}  // namespace swa::ui
