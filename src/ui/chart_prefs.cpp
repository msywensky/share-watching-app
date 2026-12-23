// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_prefs.hpp"

#include "store/setting_keys.hpp"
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
    p.default_interval = interval_from(store::get_setting(user, store::keys::chart_default_interval)).value_or(Interval::M5);
    p.show_name = store::get_setting(user, store::keys::chart_show_name);
    p.show_outside_hours = store::get_setting(user, store::keys::show_outside_hours_notice);
    p.new_chart_split = store::get_setting(user, store::keys::chart_new_chart_split);
    p.chain_floating = store::get_setting(user, store::keys::option_chain_floating);
    p.risk_free_rate_pct = store::get_setting(user, store::keys::option_risk_free_rate_pct);
    for (const auto& b : chart_toolbar_buttons())
        if (!store::get_setting(user, store::keys::chart_button(b.key))) p.hidden_buttons << b.key;
    return p;
}

void save_chart_prefs(store::UserStore& user, const ChartPrefs& p) {
    store::set_setting(user, store::keys::chart_default_interval, interval_name(p.default_interval));
    store::set_setting(user, store::keys::chart_show_name, p.show_name);
    store::set_setting(user, store::keys::show_outside_hours_notice, p.show_outside_hours);
    store::set_setting(user, store::keys::chart_new_chart_split, p.new_chart_split);
    store::set_setting(user, store::keys::option_chain_floating, p.chain_floating);
    store::set_setting(user, store::keys::option_risk_free_rate_pct, p.risk_free_rate_pct);
    for (const auto& b : chart_toolbar_buttons()) store::set_setting(user, store::keys::chart_button(b.key), p.button_shown(b.key));
}

}  // namespace swa::ui
