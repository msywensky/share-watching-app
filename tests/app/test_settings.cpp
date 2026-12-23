// SPDX-License-Identifier: Apache-2.0
// The settings catalogue (store/setting_keys.hpp; decision 0021, D4): each key keeps its type and default, a damaged value
// reads as the default, and a value outside a key's range is what its rule says.
#include <catch_amalgamated.hpp>

#include <QSet>

#include "test_support.hpp"

#include "market/registry.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"
#include "trades/round_trips.hpp"

using namespace swa_test;
namespace keys = swa::store::keys;
using swa::store::SettingKey;

namespace {
bool other(const SettingKey<bool>& k) { return !k.def; }
int other(const SettingKey<int>& k) { return k.def + 1; }
double other(const SettingKey<double>& k) { return k.def + 1.5; }
QString other(const SettingKey<QString>& k) { return k.def + "x"; }
QStringList other(const SettingKey<QStringList>&) { return {"one", "two, three"}; }
QVariantMap other(const SettingKey<QVariantMap>&) { return {{"a/b", true}, {"n", 2.5}}; }

// Values of another type than the key's, as a damaged row or another program could leave them.
QVariantList damaged(const SettingKey<bool>&) { return {"maybe", QStringList{"true"}, 7}; }
QVariantList damaged(const SettingKey<int>&) { return {"lots", "", QStringList{"1"}}; }
QVariantList damaged(const SettingKey<double>&) { return {"lots", "", QStringList{"1"}}; }
QVariantList damaged(const SettingKey<QString>&) { return {QVariant(QStringList{"a", "b"}), QVariant(QVariantMap{{"a", 1}})}; }
QVariantList damaged(const SettingKey<QStringList>&) { return {"one", 3}; }
QVariantList damaged(const SettingKey<QVariantMap>&) { return {"one", QVariant(QStringList{"a"})}; }
}  // namespace

TEST_CASE("every settings key keeps its type, and reads as its default when it is absent or damaged", "[settings][store]") {
    TempStores s;
    QSet<QString> names;
    auto check = [&](const auto& k) {
        INFO(k.name.toStdString());
        CHECK_FALSE(names.contains(k.name));
        names.insert(k.name);
        CHECK((store::get_setting(*s.user, k) == k.def));
        const auto v = other(k);
        store::set_setting(*s.user, k, v);
        CHECK((store::get_setting(*s.user, k) == v));
        for (const auto& bad : damaged(k)) {
            s.user->set_setting(k.name, bad);
            CHECK((store::get_setting(*s.user, k) == k.def));
        }
        s.user->set_setting(k.name, QVariant());
        CHECK((store::get_setting(*s.user, k) == k.def));
    };
    keys::for_each(check);
    check(keys::chart_button("live"));
    check(keys::indicator_defaults("swa.ma"));
    CHECK(names.size() == 51);
}

TEST_CASE("a settings value outside its key's range is clamped or the default, as the key says", "[settings][store]") {
    TempStores s;
    auto read = [&](const auto& k, const QVariant& stored) {
        s.user->set_setting(k.name, stored);
        return store::get_setting(*s.user, k);
    };
    CHECK(read(keys::trading_market_quote_max_age_s, 0) == 1);
    CHECK(read(keys::trading_market_quote_max_age_s, 60) == 15);
    CHECK(read(keys::retention_1m_days, 3) == 30);
    CHECK(read(keys::retention_5m_days, -1) == 30);
    CHECK(read(keys::bracket_stop_atr, 21) == 1.0);
    CHECK(read(keys::bracket_target_atr, 0.05) == 2.0);
    CHECK(read(keys::bracket_stop_limit_ticks, 101) == 10);
    CHECK(read(keys::bracket_stop_limit_ticks, 0) == 0);
    CHECK(read(keys::quick_trade_tp_pct, 501) == 50);
    CHECK(read(keys::quick_trade_sl_pct, 96) == 25);
    // The switches read a clear yes or no, however it is written.
    CHECK_FALSE(read(keys::chart_order_drag_confirm, " Off "));
    CHECK_FALSE(read(keys::bracket_trigger_rth, 0));
    CHECK(read(keys::watchlist_live, "yes"));
}

TEST_CASE("the keys built at run time keep the names stores already hold", "[settings][store]") {
    CHECK(market::BrokerRegistry::setting_name("ib", "port") == "broker_ib_port");
    CHECK(market::BrokerRegistry::use_for_name(market::History) == "use_for_history");
    CHECK(trades::fee_setting_key("alpaca", false) == "trade_history_fee_per_contract.alpaca");
    CHECK(trades::fee_setting_key("alpaca", true) == "trade_history_fee_per_share.alpaca");
    CHECK(trades::history_start_key("ib", "DU1") == "trade_history_start.ib.DU1");
    CHECK(keys::chart_button("live").name == "chart_button_live");
    CHECK(keys::indicator_defaults("swa.ma").name == "indicator_defaults/swa.ma");
    TempStores s;
    CHECK(market::BrokerRegistry::chosen(market::Live, *s.user).isEmpty());
    market::BrokerRegistry::set_selected(market::Live, *s.user, "alpaca");
    CHECK(market::BrokerRegistry::chosen(market::Live, *s.user) == "alpaca");
}
