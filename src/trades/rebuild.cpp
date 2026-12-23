// SPDX-License-Identifier: Apache-2.0
#include "trades/rebuild.hpp"

#include <QElapsedTimer>

#include <algorithm>
#include <limits>
#include <utility>

namespace swa::trades {

namespace {

// A broker's contracts (account, symbol): with the broker, build_trades' key.
using Contracts = QSet<std::pair<QString, QString>>;

struct Lap {
    QElapsedTimer t;
    Lap() { t.start(); }
    void add(qint64& to) {
        to += t.nsecsElapsed() / 1000;
        t.restart();
    }
};

Derived::Part make_part(const QVector<orders::FillRow>& rows, const Env& env, bool include_demo, RebuildCost& cost) {
    Lap lap;
    Derived::Part p;
    p.normalised = normalise(rows, env);
    cost.rows += int(rows.size());
    lap.add(cost.normalise);
    p.accounts = accounts(p.normalised.fills, include_demo ? std::function<bool(const QString&)>{} : env.is_demo);
    apply_history_start(p.normalised, env);
    lap.add(cost.accounts);
    return p;
}

// The parts' fills (from id `from` on; the ones before it are unchanged), skips, counts and accounts.
void join(Derived& d, qint64 from) {
    QVector<const Normalised*> parts;
    d.accounts.clear();
    for (const auto& p : std::as_const(d.parts)) {
        parts.push_back(&p.normalised);
        d.accounts += p.accounts;  // no two brokers share an account key
    }
    merge_normalised(d.normalised, parts, from);
    sort_accounts(d.accounts);
}

// Both in id order: the contracts and underlyings of every fill added, gone or different, and the lowest id of them.
void compare(const QVector<Fill>& before, const QVector<Fill>& after, Contracts& contracts, QSet<QString>& underlyings, qint64& from) {
    auto note = [&](const Fill& f) {
        contracts.insert({f.account, f.symbol});
        underlyings.insert(f.underlying.toUpper());
        from = std::min(from, f.id);
    };
    auto a = before.cbegin(), b = after.cbegin();
    while (a != before.cend() || b != after.cend()) {
        if (b == after.cend() || (a != before.cend() && a->id < b->id)) note(*a++);
        else if (a == before.cend() || b->id < a->id) note(*b++);
        else {
            if (!(*a == *b)) note(*a);  // the same execution: its contract and underlying don't change
            ++a;
            ++b;
        }
    }
}

// The changed contracts' trades out, their new ones in, in `before`'s order.
template <class Before>
void replace(QVector<Trade>& list, QVector<Trade>&& fresh, const QHash<QString, Contracts>& changed, Before before) {
    list.removeIf([&](const Trade& t) {
        const auto it = changed.constFind(t.broker);
        return it != changed.cend() && it->contains({t.account, t.symbol});
    });
    if (fresh.isEmpty()) return;
    const auto kept = list.size();
    list.append(std::move(fresh));
    std::inplace_merge(list.begin(), list.begin() + kept, list.end(), before);
}

}  // namespace

Derived rebuild_all(const RowsByBroker& rows, const Env& env, bool include_demo, RebuildCost* out) {
    RebuildCost cost;
    Lap all, lap;
    Derived d;
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) d.parts.insert(it.key(), make_part(*it, env, include_demo, cost));
    lap.t.restart();
    join(d, 0);
    lap.add(cost.merge);
    d.trades = build_trades(d.normalised.fills, env);
    lap.add(cost.trades);
    all.add(cost.total);
    if (out) *out = cost;
    return d;
}

QSet<QString> rebuild_brokers(Derived& d, const RowsByBroker& rows, const QSet<QString>& brokers, const Env& env, bool include_demo,
                              RebuildCost* out) {
    RebuildCost cost;
    Lap all, lap;
    QSet<QString> underlyings;
    QHash<QString, Contracts> changed;
    QVector<Fill> again;  // every fill of a changed contract
    qint64 from = std::numeric_limits<qint64>::max();
    for (const auto& b : brokers) {
        Derived::Part next = make_part(rows.value(b), env, include_demo, cost);
        lap.t.restart();
        Contracts contracts;
        compare(d.parts.value(b).normalised.fills, next.normalised.fills, contracts, underlyings, from);
        for (const auto& f : std::as_const(next.normalised.fills))
            if (contracts.contains({f.account, f.symbol})) again.push_back(f);
        if (!contracts.isEmpty()) changed.insert(b, std::move(contracts));
        d.parts.insert(b, std::move(next));
        lap.add(cost.merge);
    }
    lap.t.restart();
    join(d, from);
    lap.add(cost.merge);
    if (!changed.isEmpty()) {
        Trades fresh = build_trades(again, env);
        lap.add(cost.trades);
        replace(d.trades.closed, std::move(fresh.closed), changed, closes_before);
        replace(d.trades.open, std::move(fresh.open), changed, opens_before);
        lap.add(cost.merge);
    }
    all.add(cost.total);
    if (out) *out = cost;
    return underlyings;
}

}  // namespace swa::trades
