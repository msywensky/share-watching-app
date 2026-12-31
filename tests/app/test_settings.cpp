// SPDX-License-Identifier: Apache-2.0
// The settings catalogue (store/setting_keys.hpp; decision 0021, D4): each key keeps its type and default, a damaged value
// reads as the default, and a value outside a key's range is what its rule says.
#include <catch_amalgamated.hpp>

#include <QSet>

#include <chrono>
#include <future>
#include <thread>
#include <utility>
#include <vector>

#include "test_support.hpp"

#include "market/registry.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"
#include "trades/round_trips.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"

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
    CHECK(names.size() == 56);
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

// ---------------------------------------------------------------- DE4: read from memory, written behind (0021, D5)
namespace {
// What the file holds for a key, read through a connection of its own.
QString on_disk(const QString& path, const QString& key) {
    auto db = store::Db::open(path, true);
    REQUIRE(db);
    auto s = db->prepare("SELECT value FROM setting WHERE key = ?1");
    s.bind(1, key);
    return s.step() ? s.text(0) : QString();
}

// Holds the store's writer inside a job until let go, so what waits for it and what doesn't can be told apart.
struct HeldWriter {
    explicit HeldWriter(store::UserStore& u) {
        auto reached = std::make_shared<std::promise<void>>();
        auto in = reached->get_future();
        u.writer().post([reached, go = go_.get_future().share()](store::Db&) {
            reached->set_value();
            go.wait();
        });
        in.wait();
    }
    ~HeldWriter() { release(); }
    void release() {
        if (!std::exchange(released_, true)) go_.set_value();
    }

private:
    std::promise<void> go_;
    bool released_{false};
};
}  // namespace

TEST_CASE("only the settings that gate trading or choose a broker wait for the disk", "[settings][store][trading]") {
    QSet<QString> waiting;
    keys::for_each([&](const auto& k) {
        CHECK(keys::waits(k.name) == k.waits);
        if (k.waits) waiting.insert(k.name);
    });
    CHECK(waiting == QSet<QString>{"trading_enabled", "trading_accounts_seen", "trading_max_contracts", "trading_max_shares",
                                   "trading_max_notional", "trading_market_quote_max_age_s", "trading_allow_short_stock", "chart_order_drag_confirm",
                                   "portfolio_mark_freshness_s"});
    CHECK(keys::waits(market::BrokerRegistry::setting_name("ib", "port")));
    CHECK(keys::waits(market::BrokerRegistry::use_for_name(market::Orders)));
    CHECK_FALSE(keys::waits(trades::history_start_key("ib", "DU1")));
    CHECK_FALSE(keys::waits(keys::chart_button("live").name));
}

TEST_CASE("a display setting is read back at once while its write is still queued", "[settings][store]") {
    TempStores s;
    const QString path = s.dir.path() + "/user.db";
    {
        HeldWriter held(*s.user);
        store::set_setting(*s.user, keys::watchlist_widths, "{\"Symbol\":90}");  // returns with the writer held
        CHECK(store::get_setting(*s.user, keys::watchlist_widths) == "{\"Symbol\":90}");
        CHECK(on_disk(path, keys::watchlist_widths.name).isEmpty());
    }
    s.user->writer().flush();
    CHECK(on_disk(path, keys::watchlist_widths.name) == "[\"{\\\"Symbol\\\":90}\"]");
}

TEST_CASE("switching an account off is on disk when the write returns", "[settings][store][trading]") {
    TempStores s;
    const QString path = s.dir.path() + "/user.db";
    store::set_setting(*s.user, keys::trading_enabled, {{"demo/DEMO001", true}});
    CHECK(on_disk(path, "trading_enabled") == "[{\"demo/DEMO001\":true}]");

    HeldWriter held(*s.user);
    auto off = std::async(std::launch::async, [&] { store::set_setting(*s.user, keys::trading_enabled, {{"demo/DEMO001", false}}); });
    CHECK(off.wait_for(std::chrono::milliseconds(200)) == std::future_status::timeout);  // it waits for the commit
    CHECK(store::get_setting(*s.user, keys::theme) == "dark");  // and a read on another thread doesn't wait with it
    held.release();
    off.get();
    CHECK(on_disk(path, "trading_enabled") == "[{\"demo/DEMO001\":false}]");
}

TEST_CASE("closing the store saves every queued setting, and a reopened store reads the same values and types", "[settings][store]") {
    TempStores s;
    const QString path = s.dir.path() + "/user.db";
    QHash<QString, QVariant> before;
    keys::for_each([&](const auto& k) { store::set_setting(*s.user, k, other(k)); });
    s.user->set_setting("raw_long", qint64(1'800'000'000'000));
    s.user->set_setting("raw_null", QVariant());
    keys::for_each([&](const auto& k) { before.insert(k.name, s.user->setting(k.name)); });
    for (const char* k : {"raw_long", "raw_null"}) before.insert(k, s.user->setting(k));
    // The last write is still queued when the store starts to close.
    HeldWriter held(*s.user);
    s.user->set_setting("raw_last", "queued");
    before.insert("raw_last", "queued");
    std::thread letting_go([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        held.release();
    });
    s.user.reset();
    letting_go.join();
    s.user = store::UserStore::open(path);
    REQUIRE(s.user);
    for (auto it = before.cbegin(); it != before.cend(); ++it) {
        INFO(it.key().toStdString());
        const QVariant after = s.user->setting(it.key(), "absent");
        CHECK(after == it.value());
        CHECK(after.typeId() == it.value().typeId());
    }
    keys::for_each([&](const auto& k) {
        INFO(k.name.toStdString());
        CHECK((store::get_setting(*s.user, k) == other(k)));
    });
}

TEST_CASE("a settings row that isn't a one-value JSON array reads as absent after a restart", "[settings][store]") {
    TempStores s;
    const QString path = s.dir.path() + "/user.db";
    s.user.reset();
    {
        auto db = store::Db::open(path);
        REQUIRE(db);
        REQUIRE(db->exec("INSERT INTO setting (key, value) VALUES ('trading_max_contracts', 'junk'), ('theme', '[]'), ('chain_strikes', '[7]')"));
    }
    s.user = store::UserStore::open(path);
    REQUIRE(s.user);
    CHECK(s.user->setting("trading_max_contracts", "fallback") == "fallback");
    CHECK(store::get_setting(*s.user, keys::trading_max_contracts) == 10);
    CHECK(store::get_setting(*s.user, keys::theme) == "dark");
    CHECK(store::get_setting(*s.user, keys::chain_strikes) == 7);
}

TEST_CASE("threads writing one setting leave the file with the value a read returns", "[settings][store]") {
    TempStores s;
    const QString path = s.dir.path() + "/user.db";
    for (int round = 0; round < 20; ++round) {
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back([&, t] {
                for (int i = 0; i < 25; ++i) store::set_setting(*s.user, keys::chain_strikes, round * 1000 + t * 100 + i);
            });
        for (auto& t : threads) t.join();
        s.user->writer().flush();
        REQUIRE(on_disk(path, "chain_strikes") == QString("[%1]").arg(store::get_setting(*s.user, keys::chain_strikes)));
    }
}

// ---------------------------------------------------------------- after the trading-safety review of DE4
namespace {
void on_db(store::UserStore& u, const QString& sql) {
    std::lock_guard lock(u.mutex());
    REQUIRE(u.db().exec(sql));
}
// Every write of `key` fails until allow().
void refuse_writes(store::UserStore& u, const QString& key) {
    on_db(u, QString("CREATE TRIGGER refuse BEFORE INSERT ON setting WHEN NEW.key = '%1' BEGIN SELECT RAISE(ABORT, 'refused'); END").arg(key));
}
void allow_writes(store::UserStore& u) { on_db(u, "DROP TRIGGER refuse"); }

struct Service {
    explicit Service(store::UserStore& u) : journal(u), orders(hub, journal, &u) {}
    hub::DataHub hub;
    swa::orders::OrderJournal journal;
    swa::orders::OrderService orders;
};
}  // namespace

TEST_CASE("a second window with an old copy of the settings puts back nothing its user didn't change", "[settings][store][trading]") {
    TempStores s;
    const QString path = s.dir.path() + "/user.db";
    store::set_setting(*s.user, keys::chart_order_drag_confirm, false);
    store::set_setting(*s.user, keys::trading_enabled, {{"ib/A", true}, {"ib/B", false}});
    auto old = store::UserStore::open(path);  // the second window
    REQUIRE(old);
    Service first(*s.user), second(*old);

    // The first window turns the safeguards on.
    CHECK(store::set_setting(*s.user, keys::chart_order_drag_confirm, true));
    first.orders.set_account_enabled("ib", "A", false);
    CHECK(store::set_setting(*s.user, keys::theme, "light"));
    s.user->writer().flush();
    // The second saves the values it knows, unchanged, and switches another account.
    CHECK(store::set_setting(*old, keys::chart_order_drag_confirm, false));
    CHECK(store::set_setting(*old, keys::theme, "dark"));  // the default, and nothing was stored when it started
    second.orders.set_account_enabled("ib", "B", true);
    old->writer().flush();

    CHECK(on_disk(path, "chart_order_drag_confirm") == "[true]");
    CHECK(on_disk(path, "theme") == "[\"light\"]");
    CHECK(on_disk(path, "trading_enabled") == "[{\"ib/A\":false,\"ib/B\":true}]");
}

TEST_CASE("a trading limit that can't be read refuses opening orders until it is set again", "[settings][trading]") {
    TempStores s;
    on_db(*s.user, "INSERT INTO setting (key, value) VALUES ('trading_max_contracts', 'junk'), ('trading_max_notional', '[\"lots\"]')");
    s.user.reset();
    s.user = store::UserStore::open(s.dir.path() + "/user.db");
    REQUIRE(s.user);
    {
        Service svc(*s.user);
        CHECK(svc.orders.limits().max_contracts == 0);
        CHECK(svc.orders.limits().max_notional == 0);
        CHECK(svc.orders.limits().max_shares == keys::trading_max_shares.def);  // absent, not damaged
        auto l = svc.orders.limits();
        l.max_contracts = keys::trading_max_contracts.def;  // the default is written too: the damaged row must go
        l.max_notional = 1000;
        svc.orders.set_limits(l);
    }
    CHECK_FALSE(store::setting_damaged(*s.user, keys::trading_max_contracts));
    CHECK(on_disk(s.dir.path() + "/user.db", "trading_max_contracts") == "[10]");
    Service again(*s.user);
    CHECK(again.orders.limits().max_contracts == 10);
    CHECK(again.orders.limits().max_notional == 1000);
}

TEST_CASE("a switch-off or a limit that can't be saved says so, and is saved when tried again", "[settings][store][trading]") {
    TempStores s;
    const QString path = s.dir.path() + "/user.db";
    {
        Service svc(*s.user);
        svc.orders.set_account_enabled("demo", "DEMO001", true);
        refuse_writes(*s.user, "trading_enabled");
        svc.orders.set_account_enabled("demo", "DEMO001", false);
        CHECK_FALSE(svc.orders.account_enabled("demo", "DEMO001"));  // off in this session all the same
        CHECK(s.user->unsaved_settings() == QStringList{"trading_enabled"});
        CHECK(on_disk(path, "trading_enabled") == "[{\"demo/DEMO001\":true}]");
        allow_writes(*s.user);
        svc.orders.set_account_enabled("demo", "DEMO001", false);
        CHECK(s.user->unsaved_settings().isEmpty());

        refuse_writes(*s.user, "trading_max_shares");
        auto l = svc.orders.limits();
        l.max_shares = 7;
        svc.orders.set_limits(l);
        CHECK(s.user->unsaved_settings() == QStringList{"trading_max_shares"});
        CHECK_FALSE(store::set_setting(*s.user, keys::trading_max_shares, 7));  // still refused: tried, not skipped as unchanged
        allow_writes(*s.user);
        svc.orders.set_limits(l);  // the same limits again
        CHECK(s.user->unsaved_settings().isEmpty());
    }
    s.user.reset();
    s.user = store::UserStore::open(path);
    REQUIRE(s.user);
    Service after(*s.user);
    CHECK_FALSE(after.orders.account_enabled("demo", "DEMO001"));
    CHECK(after.orders.limits().max_shares == 7);
}

TEST_CASE("a store whose settings can't be read doesn't open", "[settings][store]") {
    TempStores s;
    const QString path = s.dir.path() + "/user.db";
    s.user.reset();
    {
        auto db = store::Db::open(path);
        REQUIRE(db);
        REQUIRE(db->exec("ALTER TABLE setting RENAME TO setting_gone"));
    }
    QString error;
    CHECK_FALSE(store::UserStore::open(path, &error));
    CHECK(error.startsWith("the settings can't be read"));
}

TEST_CASE("a commit that fails leaves nothing for a later one to save", "[store]") {
    QTemporaryDir dir;
    auto db = store::Db::open(dir.path() + "/t.db");
    REQUIRE(db);
    REQUIRE(db->exec("CREATE TABLE parent (id INTEGER PRIMARY KEY);"
                     "CREATE TABLE child (p INTEGER REFERENCES parent(id) DEFERRABLE INITIALLY DEFERRED)"));
    {
        store::Transaction tx(*db);
        REQUIRE(db->exec("INSERT INTO child VALUES (1)"));
        CHECK_FALSE(tx.commit());  // no such parent
    }
    {
        store::Transaction tx(*db);
        REQUIRE(db->exec("INSERT INTO parent VALUES (1)"));  // with the child still there, this commit would save both
        CHECK(tx.commit());
    }
    auto n = db->prepare("SELECT COUNT(*) FROM child");
    REQUIRE(n.step());
    CHECK(n.i64(0) == 0);
}
