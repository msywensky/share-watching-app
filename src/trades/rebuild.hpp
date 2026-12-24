// SPDX-License-Identifier: Apache-2.0
// What the trade history derives from its fill rows, and the two ways to bring it up to date (DE8, decision 0021): all of
// it, or only what the brokers with new rows touch. Pure functions over an Env; TradeHistoryService runs them on the GUI
// thread or a worker. After either the result is the same, order included (test_trades_rebuild.cpp).
#pragma once

#include "trades/round_trips.hpp"

#include <QHash>
#include <QMap>
#include <QSet>

namespace swa::trades {

// The rows read, by broker, each in id order. "" holds the rows whose broker isn't known.
using RowsByBroker = QHash<QString, QVector<orders::FillRow>>;

struct Derived {
    // One broker's rows, normalised. Its accounts are listed before D18's start leaves fills out, so a cleared paper
    // account stays in the account box, empty.
    struct Part {
        Normalised normalised;
        QVector<Account> accounts;
    };
    QMap<QString, Part> parts;
    Normalised normalised;  // the parts', in id order
    Trades trades;
    QVector<Account> accounts;
};

// Where a rebuild's time went, in microseconds.
struct RebuildCost {
    qint64 normalise{0}, accounts{0}, trades{0}, merge{0}, total{0};
    int rows{0};  // the rows normalised
};

// Everything, from every row.
Derived rebuild_all(const RowsByBroker& rows, const Env& env, bool include_demo, RebuildCost* cost = nullptr);

// The rows of `brokers` again, and the trades of the contracts whose fills changed with them. Everything else in `d` stays
// as it is, so env must answer for the other brokers as it did before, and no option may have expired since: else use
// rebuild_all. Returns the underlyings whose trades may have changed (Fill::underlying, upper case).
QSet<QString> rebuild_brokers(Derived& d, const RowsByBroker& rows, const QSet<QString>& brokers, const Env& env, bool include_demo,
                              RebuildCost* cost = nullptr);

}  // namespace swa::trades
