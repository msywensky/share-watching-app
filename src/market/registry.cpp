// SPDX-License-Identifier: Apache-2.0
#include "market/registry.hpp"

#include <QDateTime>

#include <algorithm>

#include "base/base.hpp"

namespace swa::market {

QString feature_key(Feature f) {
    switch (f) {
    case History: return "history";
    case Live: return "live";
    case Symbols: return "symbols";
    case OptionChain: return "chain";
    case Account: return "account";
    case Orders: return "orders";
    }
    return {};
}

QString feature_label(Feature f) {
    switch (f) {
    case History: return "Stock history";
    case Live: return "Live stocks";
    case Symbols: return "Symbols";
    case OptionChain: return "Option chain";
    case Account: return "Account";
    case Orders: return "Orders";
    }
    return {};
}

void BrokerRegistry::add(BrokerEntry e) {
    for (auto& x : entries_)
        if (x.id == e.id) {
            x = std::move(e);
            return;
        }
    entries_.push_back(std::move(e));
}

const BrokerEntry* BrokerRegistry::entry(const QString& id) const {
    for (const auto& e : entries_)
        if (e.id == id) return &e;
    return nullptr;
}

QVector<const BrokerEntry*> BrokerRegistry::providing(Feature f) const {
    QVector<const BrokerEntry*> out;
    for (const auto& e : entries_)
        if (e.provides(f)) out.push_back(&e);
    return out;
}

BrokerSettings BrokerRegistry::settings(const QString& id, store::UserStore& user) const {
    BrokerSettings s;
    const auto* e = entry(id);
    if (!e) return s;
    for (const auto& f : e->fields) {
        const QString name = setting_name(id, f.key);
        if (f.secret) {
            QString source;
            s.values.insert(f.key, base::SecretStore::read(name, &source));
            s.secret_source.insert(f.key, source);
        } else {
            s.values.insert(f.key, user.setting(name, f.default_value));
        }
    }
    return s;
}

void BrokerRegistry::save(const QString& id, const BrokerSettings& s, store::UserStore& user) const {
    const auto* e = entry(id);
    if (!e) return;
    for (const auto& f : e->fields) {
        if (!s.values.contains(f.key)) continue;
        const QString name = setting_name(id, f.key);
        if (f.secret) {
            const QString v = s.values.value(f.key).toString().trimmed();
            if (v.isEmpty()) base::SecretStore::remove(name);
            else base::SecretStore::write(name, v);
            if (!v.isEmpty()) base::add_secret(v);
        } else {
            // The default with nothing stored isn't a change (store::set_setting).
            if (user.has_setting(name) || s.values.value(f.key) != f.default_value) user.set_setting(name, s.values.value(f.key));
        }
    }
}

bool BrokerRegistry::configured(const QString& id, store::UserStore& user) const {
    const auto* e = entry(id);
    if (!e) return false;
    if (!e->configured) return true;
    return e->configured(settings(id, user));
}

QString BrokerRegistry::default_for(Feature f, store::UserStore& user, const QString& fallback) const {
    const BrokerEntry* best = nullptr;
    for (const auto* e : providing(f)) {
        if (!configured(e->id, user)) continue;
        if (!best || e->default_rank < best->default_rank) best = e;
    }
    return best ? best->id : fallback;
}

QString BrokerRegistry::selected(Feature f, store::UserStore& user, const QString& fallback) const {
    const QString id = chosen(f, user);
    if (!id.isEmpty())
        if (const auto* e = entry(id); e && e->provides(f)) return id;
    return default_for(f, user, fallback);
}

QString BrokerRegistry::chosen(Feature f, store::UserStore& user) { return user.setting(use_for_name(f)).toString(); }

void BrokerRegistry::set_selected(Feature f, store::UserStore& user, const QString& id) {
    if (!id.isEmpty() || user.has_setting(use_for_name(f))) user.set_setting(use_for_name(f), id);
}

// ================================================================ contract cache
std::optional<BrokerContractCache::Row> BrokerContractCache::get(const QString& broker, const QString& symbol,
                                                                 qint64 max_age_ms) const {
    auto r = user_.broker_contract(broker, symbol);
    if (!r) return std::nullopt;
    if (max_age_ms >= 0 && QDateTime::currentMSecsSinceEpoch() - r->fetched_at > max_age_ms) return std::nullopt;
    return r;
}

void BrokerContractCache::resolve(const QString& broker, const QString& symbol, qint64 max_age_ms, const Fetch& fetch,
                                  std::function<void(std::optional<Row>)> done) {
    if (auto r = get(broker, symbol, max_age_ms)) {
        done(r);
        return;
    }
    const QString key = broker + '\x1f' + symbol.toUpper();
    merger_.request(key, std::move(done), [this, fetch, alive = std::weak_ptr<bool>(alive_)](std::function<void(std::optional<Row>)> complete) {
        fetch([this, complete, alive](std::optional<Row> row) {
            if (alive.expired()) return;  // the cache is gone: nothing to store, nobody left to tell
            if (row) put(*row);
            complete(row);
        });
    });
}

}  // namespace swa::market
