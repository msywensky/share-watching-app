// SPDX-License-Identifier: Apache-2.0
// swa_market: the broker registry and the broker contract cache (docs/ib-alpaca-trading-plan.md,
// "Adding a broker later" and "Shared components").
//
// Each registry entry declares an id and display name, which features it provides (history, live,
// symbols, option chain, account, orders), its settings fields and a factory. Settings → Brokers,
// the "Use for" choices, the provider defaults and Test connection are built from the entries, never
// written per broker. Non-secret fields are stored as user settings "broker_<id>_<key>"; secret
// fields go to base::SecretStore under the same name.
#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include "base/inflight.hpp"
#include "market/providers.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"

namespace swa::hub {
class DataHub;
}

namespace swa::market {

class IHistoryProvider;
class ISymbolProvider;
class MarketCalendar;
class IBrokerAccount;
class IOrderRouter;

enum Feature : int { History = 1, Live = 2, Symbols = 4, OptionChain = 8, Account = 16, Orders = 32 };
QString feature_key(Feature f);    // "history" | "live" | "symbols" | "chain" | "account" | "orders"
QString feature_label(Feature f);  // "Stock history", "Live stocks", ...

struct BrokerField {
    enum class Kind { Text, Number, Bool, Choice };
    QString key, label, placeholder, help;
    Kind kind{Kind::Text};
    bool secret{false};
    QStringList choices;  // Choice: the stored values
    QVariant default_value;
};

// Resolved settings of one entry: field key -> value (secrets included, read from SecretStore).
struct BrokerSettings {
    QHash<QString, QVariant> values;
    QHash<QString, QString> secret_source;  // secret field -> "keychain" | "session" | "environment" | ""
    QVariant value(const QString& key, const QVariant& fallback = {}) const { return values.value(key, fallback); }
    QString text(const QString& key) const { return values.value(key).toString().trimmed(); }
};

// What a factory builds. The instance owns its providers; any accessor may return null.
class BrokerInstance {
public:
    virtual ~BrokerInstance() = default;
    virtual IHistoryProvider* history() { return nullptr; }
    virtual ILiveProvider* live() { return nullptr; }
    virtual ISymbolProvider* symbols() { return nullptr; }
    virtual IOptionChainProvider* chain() { return nullptr; }
    virtual IBrokerAccount* account() { return nullptr; }  // positions, balances, P&L and fills (Phase 7)
    virtual IOrderRouter* router() { return nullptr; }     // orders for this broker's accounts (Phase 8)
    // Instruments the master must contain before anything opens (the demo's synthetic symbols).
    virtual QVector<Instrument> builtin_instruments() { return {}; }
    virtual void start() {}  // connect streams, publish BrokerStatusTopic
    virtual void stop() {}
    // Observed trading days from the provider (e.g. Alpaca /v2/calendar), for
    // MarketCalendar::apply_overrides. Calls `done` with nothing when the provider has no calendar.
    virtual void fetch_calendar(const QDate& from, const QDate& to, std::function<void(QVector<store::CalendarDay>)> done) {
        done({});
    }
    // The provider's own list of US stocks and ETFs (Alpaca /v2/assets): the fallback when the Nasdaq
    // Trader symbol files can't be fetched. Calls `done` with nothing when there is none.
    virtual void fetch_symbols(std::function<void(QVector<Instrument>)> done) { done({}); }
    virtual QString feed() const { return {}; }  // e.g. "sip", for labels
};

struct BrokerContext {
    hub::DataHub* hub{nullptr};
    MarketCalendar* calendar{nullptr};
    store::UserStore* user{nullptr};
    QObject* parent{nullptr};
    store::MarketStore* market{nullptr};  // the market cache of this run (instrument rows, e.g. IB head timestamps)
};

struct BrokerEntry {
    QString id, name;
    int features{0};  // Feature flags
    QVector<BrokerField> fields;
    // Whether the settings are complete enough to use the entry (e.g. both Alpaca keys present).
    std::function<bool(const BrokerSettings&)> configured;
    std::function<std::unique_ptr<BrokerInstance>(const BrokerSettings&, const BrokerContext&)> create;
    // One cheap authenticated call (and a stream auth where there is one); `done` on the GUI thread.
    std::function<void(const BrokerSettings&, std::function<void(bool ok, QString message)>)> test;
    // Default rank when several entries are configured (lower wins): IB 0, Alpaca 1, Demo 9.
    int default_rank{5};
    // The market cache file used while this entry provides stock history (each history provider has its own).
    QString market_db_file;
    // How to connect this broker for accounts and trading, for panels that have none yet ("" = says nothing).
    QString connect_hint;
    // Whether its executions come with a commission (IOrderRouter::Capabilities::reports_commission), known without a
    // connection: the trade history reads earlier runs' fills of a broker that isn't connected now.
    bool reports_commission{true};
    // Synthetic data (the demo): its accounts are listed in the trade history only in --demo.
    bool synthetic{false};
    bool provides(Feature f) const { return (features & f) != 0; }
};

class BrokerRegistry {
public:
    void add(BrokerEntry e);
    const QVector<BrokerEntry>& entries() const { return entries_; }
    const BrokerEntry* entry(const QString& id) const;
    QVector<const BrokerEntry*> providing(Feature f) const;

    static QString setting_name(const QString& broker, const QString& key) { return store::keys::kBrokerPrefix + broker + "_" + key; }
    BrokerSettings settings(const QString& id, store::UserStore& user) const;
    void save(const QString& id, const BrokerSettings& s, store::UserStore& user) const;
    bool configured(const QString& id, store::UserStore& user) const;

    // The entry used for a feature: the user's "Use for" choice (setting "use_for_<feature>") when it
    // names a registered entry that provides the feature, else the configured entry with the lowest
    // default rank (IB when configured, otherwise Alpaca), else `fallback`.
    QString selected(Feature f, store::UserStore& user, const QString& fallback = "demo") const;
    QString default_for(Feature f, store::UserStore& user, const QString& fallback = "demo") const;
    // The "Use for" choice as stored: "" = automatic.
    static QString use_for_name(Feature f) { return store::keys::kUseForPrefix + feature_key(f); }
    static QString chosen(Feature f, store::UserStore& user);
    static void set_selected(Feature f, store::UserStore& user, const QString& id);  // "" = automatic

private:
    QVector<BrokerEntry> entries_;
};

// Get/put in user2.db broker_contract by broker and symbol, merging concurrent fetches of the same
// key. A cache: rows can be dropped at any time. Thread-safe.
class BrokerContractCache {
public:
    using Row = store::BrokerContractRow;
    using Fetch = std::function<void(std::function<void(std::optional<Row>)> done)>;
    explicit BrokerContractCache(store::UserStore& user) : user_(user) {}
    // A stored row no older than `max_age_ms` (< 0: any age).
    std::optional<Row> get(const QString& broker, const QString& symbol, qint64 max_age_ms = -1) const;
    void put(const Row& row) { user_.put_broker_contract(row); }
    void put_many(const QVector<Row>& rows) { user_.put_broker_contracts(rows); }
    // Served from the store when fresh enough; otherwise `fetch` runs once for every concurrent
    // caller of the same broker and symbol, and its result is stored.
    void resolve(const QString& broker, const QString& symbol, qint64 max_age_ms, const Fetch& fetch,
                 std::function<void(std::optional<Row>)> done);
    int merged() const { return merger_.merged(); }

private:
    store::UserStore& user_;
    // A fetch's answer can arrive after the cache is gone (an IB instance released while a lookup was pending, the
    // completion queued to the GUI thread): it holds this weakly and drops itself once the cache has been destroyed.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    base::InflightMerger<QString, std::optional<Row>> merger_;
};

}  // namespace swa::market
