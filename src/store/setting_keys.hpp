// SPDX-License-Identifier: Apache-2.0
// Every setting the app keeps in the user store: its key, type and default, in one place (decision 0021, D4).
// docs/data-model/orm.json F22 has the encoding and what each one means. A key built at run time has its prefix here and is
// built by the module that owns it. Broker fields (broker_<id>_<field>) take their types and defaults from their entry.
#pragma once

#include <QString>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <type_traits>

namespace swa::store {

class UserStore;

template <class T>
struct SettingKey {
    QString name;
    T def{};
    T (*in_range)(T) = nullptr;  // what a stored value outside the key's range reads as
    bool waits = false;          // set_setting returns once it is on disk (0021 D5); the others are saved in the background
};

// The stored value; the default when there is none, or when it isn't a T (a damaged row never reads as 0 or off).
template <class T>
T get_setting(UserStore& u, const SettingKey<T>& key);
template <class T>
T get_setting(UserStore* u, const SettingKey<T>& key) {
    return u ? get_setting(*u, key) : key.def;
}
// True once the value is on disk, or queued for a key that doesn't wait; false when it could not be saved. A value that is
// already the stored one (or the default, with nothing stored) isn't written: a second window of the app, whose copy may be
// old, then puts back nothing its user didn't change.
template <class T>
bool set_setting(UserStore& u, const SettingKey<T>& key, const std::type_identity_t<T>& value);
// A value is stored and it isn't a T: get_setting reads the default. Where that isn't safe (a trading limit), ask this.
template <class T>
bool setting_damaged(UserStore& u, const SettingKey<T>& key);

namespace keys {

// For SettingKey::waits: a setting that gates trading or undoes a safeguard, so a crash of the app can't lose a switch-off.
inline constexpr bool kWaits = true;

// ---------------------------------------------------------------- keys built at run time
inline constexpr const char* kBrokerPrefix = "broker_";    // broker_<id>_<field>: market::BrokerRegistry
inline constexpr const char* kUseForPrefix = "use_for_";   // use_for_<feature>: market::BrokerRegistry
inline constexpr const char* kFeePerContractPrefix = "trade_history_fee_per_contract.";  // .<broker>: trades::fee_setting_key
inline constexpr const char* kFeePerSharePrefix = "trade_history_fee_per_share.";        // .<broker>: trades::fee_setting_key
inline constexpr const char* kHistoryStartPrefix = "trade_history_start.";  // .<broker>.<account>: trades::history_start_key
// One per button of ui::chart_toolbar_buttons(): whether it is shown.
inline SettingKey<bool> chart_button(const QString& button) { return {"chart_button_" + button, true}; }
// A script's saved inputs and style for new layers.
inline SettingKey<QVariantMap> indicator_defaults(const QString& script_id) { return {"indicator_defaults/" + script_id, {}}; }

// ---------------------------------------------------------------- display and machine
inline const SettingKey<QString> theme{"theme", "dark"};  // "dark" or "light"
inline const SettingKey<QString> ui_font_family{"ui_font_family", ""};  // "": the system's
inline const SettingKey<double> ui_font_size{"ui_font_size", 0};        // 0: the system's
inline const SettingKey<QString> chart_default_interval{"chart_default_interval", "5m"};
inline const SettingKey<bool> chart_show_name{"chart_show_name", false};
inline const SettingKey<bool> show_outside_hours_notice{"show_outside_hours_notice", false};
inline const SettingKey<bool> chart_new_chart_split{"chart_new_chart_split", false};
inline const SettingKey<bool> option_chain_floating{"option_chain_floating", false};
inline const SettingKey<double> option_risk_free_rate_pct{"option_risk_free_rate_pct", 4.0};
inline const SettingKey<QStringList> live_muted{"live_muted", {}};
inline const SettingKey<QString> chart_trades_account{"chart_trades_account", ""};

// ---------------------------------------------------------------- scripts and the cache
inline const SettingKey<bool> build_on_save{"build_on_save", true};
inline const SettingKey<QString> tool_cmake{"tool_cmake", ""};  // "": the one found
inline const SettingKey<QString> tool_ninja{"tool_ninja", ""};
inline const SettingKey<QString> tool_cxx{"tool_cxx", ""};
// Read only: no page writes them.
inline const SettingKey<int> retention_1m_days{"retention_1m_days", 400, [](int v) { return std::max(30, v); }};
inline const SettingKey<int> retention_5m_days{"retention_5m_days", 1095, [](int v) { return std::max(30, v); }};
inline const SettingKey<QString> ib_learned_lines{"ib_learned_lines", ""};  // "<configured>:<learned>"

// ---------------------------------------------------------------- tables
// Every table's columns: ui::ColumnChooser's JSON {order, hidden, widths}, by column name.
inline const SettingKey<QString> watchlist_layout{"watchlist_layout", ""};
inline const SettingKey<QString> chain_layout{"chain_layout", ""};
inline const SettingKey<QString> live_symbols_layout{"live_symbols_layout", ""};
inline const SettingKey<QString> trigger_events_layout{"trigger_events_layout", ""};
inline const SettingKey<QString> portfolio_positions_layout{"portfolio_positions_layout", ""};
inline const SettingKey<QString> orders_positions_layout{"orders_positions_layout", ""};
inline const SettingKey<QString> portfolio_transactions_layout{"portfolio_transactions_layout", ""};
// What the first four replaced (DE5): read once, converted, then removed.
inline const SettingKey<QStringList> watchlist_columns{"watchlist_columns", {"Symbol", "Last", "Chg", "Chg %", "Currency", "Status"}};
inline const SettingKey<QString> watchlist_widths{"watchlist_widths", ""};
inline const SettingKey<QString> chain_columns{"chain_columns", ""};
inline const SettingKey<QString> live_symbols_columns{"live_symbols_columns", ""};
inline const SettingKey<QString> trigger_event_columns{"trigger_event_columns", ""};
inline const SettingKey<int> watchlist_decimals{"watchlist_decimals", -1};  // -1: automatic
inline const SettingKey<bool> watchlist_flash{"watchlist_flash", true};
inline const SettingKey<bool> watchlist_live{"watchlist_live", true};
inline const SettingKey<QStringList> chain_fields{"chain_fields", {}};  // none: the default fields
inline constexpr int kDefaultChainStrikes = 10;
inline const SettingKey<int> chain_strikes{"chain_strikes", kDefaultChainStrikes};
inline const SettingKey<int> portfolio_mark_freshness_s{"portfolio_mark_freshness_s", 15, nullptr, kWaits};  // also how old an estimate's quote may be

// ---------------------------------------------------------------- trading: the switches and limits (OrderService)
inline const SettingKey<QVariantMap> trading_enabled{"trading_enabled", {}, nullptr, kWaits};  // <broker>/<account>: on
inline const SettingKey<QStringList> trading_accounts_seen{"trading_accounts_seen", {}, nullptr, kWaits};
inline const SettingKey<int> trading_max_contracts{"trading_max_contracts", 10, nullptr, kWaits};
inline const SettingKey<int> trading_max_shares{"trading_max_shares", 500, nullptr, kWaits};
inline const SettingKey<double> trading_max_notional{"trading_max_notional", 10000, nullptr, kWaits};
inline const SettingKey<int> trading_market_quote_max_age_s{"trading_market_quote_max_age_s", 5, [](int v) { return std::clamp(v, 1, 15); },
                                                              kWaits};
// Whether a stock sale may open a short position (0013, 2026-12-31). Off: a sale only closes shares held.
inline const SettingKey<bool> trading_allow_short_stock{"trading_allow_short_stock", false, nullptr, kWaits};

// ---------------------------------------------------------------- trading: where a form starts
// Four positive whole numbers.
inline const SettingKey<QString> trading_qty_buttons_shares{"trading_qty_buttons_shares", "1, 5, 10, 100"};
inline const SettingKey<QString> trading_qty_buttons_options{"trading_qty_buttons_options", "1, 2, 5, 10"};
// A bracket drafted on the chart (docs/bracket-orders-plan.md, "Store changes"): its stop and target in ATR(14) of the
// chart's bars, and a stop-limit's limit in ticks past its stop. Out of range reads as the default.
inline const SettingKey<double> bracket_stop_atr{"bracket_stop_atr", 1.0, [](double v) { return v >= 0.1 && v <= 20 ? v : 1.0; }};
inline const SettingKey<double> bracket_target_atr{"bracket_target_atr", 2.0, [](double v) { return v >= 0.1 && v <= 50 ? v : 2.0; }};
inline const SettingKey<int> bracket_stop_limit_ticks{"bracket_stop_limit_ticks", 10, [](int v) { return v >= 0 && v <= 100 ? v : 10; }};
// B10: what an option bracket's exits watch, "last" or "mid", and whether only in regular hours.
inline const SettingKey<QString> bracket_trigger_method{"bracket_trigger_method", "last"};
inline const SettingKey<bool> bracket_trigger_rth{"bracket_trigger_rth", true};
// Whether a working order's line dragged on a chart asks before the modify is sent.
inline const SettingKey<bool> chart_order_drag_confirm{"chart_order_drag_confirm", true, nullptr, kWaits};
// Quick Trade's TP / SL: whole percent above and below the entry (both positive), and the stop's type, "stop" or "stop_limit".
inline const SettingKey<int> quick_trade_tp_pct{"quick_trade_tp_pct", 50, [](int v) { return v >= 1 && v <= 500 ? v : 50; }};
inline const SettingKey<int> quick_trade_sl_pct{"quick_trade_sl_pct", 25, [](int v) { return v >= 1 && v <= 95 ? v : 25; }};
inline const SettingKey<QString> quick_trade_stop_type{"quick_trade_stop_type", "stop"};

// Every key above but those built at run time.
template <class F>
void for_each(F&& f) {
    f(theme), f(ui_font_family), f(ui_font_size), f(chart_default_interval), f(chart_show_name), f(show_outside_hours_notice);
    f(chart_new_chart_split), f(option_chain_floating), f(option_risk_free_rate_pct), f(live_muted), f(chart_trades_account);
    f(build_on_save), f(tool_cmake), f(tool_ninja), f(tool_cxx), f(retention_1m_days), f(retention_5m_days), f(ib_learned_lines);
    f(watchlist_columns), f(watchlist_decimals), f(watchlist_flash), f(watchlist_live), f(watchlist_widths), f(chain_columns);
    f(chain_fields), f(chain_strikes), f(live_symbols_columns), f(trigger_event_columns), f(portfolio_positions_layout);
    f(orders_positions_layout), f(portfolio_transactions_layout), f(portfolio_mark_freshness_s);
    f(watchlist_layout), f(chain_layout), f(live_symbols_layout), f(trigger_events_layout);
    f(trading_enabled), f(trading_accounts_seen), f(trading_max_contracts), f(trading_max_shares), f(trading_max_notional);
    f(trading_market_quote_max_age_s), f(trading_allow_short_stock), f(trading_qty_buttons_shares), f(trading_qty_buttons_options);
    f(bracket_stop_atr), f(bracket_target_atr), f(bracket_stop_limit_ticks), f(bracket_trigger_method), f(bracket_trigger_rth);
    f(chart_order_drag_confirm), f(quick_trade_tp_pct), f(quick_trade_sl_pct), f(quick_trade_stop_type);
}

// Whether a write of this key waits for the commit: the keys marked above, and every broker's fields and "Use for" choices.
bool waits(const QString& name);

}  // namespace keys
}  // namespace swa::store
