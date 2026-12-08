// SPDX-License-Identifier: Apache-2.0
// swa_market: provider-neutral types for the IB / Alpaca providers (docs/ib-alpaca-trading-plan.md,
// "New interfaces"). Later phases implement them rather than reshape them.
#pragma once

#include <QDate>
#include <QHash>
#include <QString>
#include <QVector>

#include <cstdint>
#include <functional>

#include "base/types.hpp"

namespace swa::market {

// ---------------------------------------------------------------- errors
// Providers map their own codes (HTTP status, stream error, IB error code) to one of these.
// User-facing text comes only from fetch_error_text().
enum class FetchError : std::uint8_t {
    None,
    Auth,           // bad or missing credentials
    NotEntitled,    // credentials fine, but the plan or subscription doesn't include this data
    UnknownSymbol,  // the provider doesn't know the instrument
    Pacing,         // rate limit or pacing violation; retried later by the scheduler
    Disconnected,   // network or connection failure
    NoData,         // the request succeeded and there is nothing in the range
    Unavailable,    // the provider can't serve this range or interval at all (e.g. before its history starts)
    Other,          // anything else; logged with the provider's own message
};
QString fetch_error_text(FetchError e);
QString fetch_error_name(FetchError e);  // stable identifier for logs and tests, e.g. "not_entitled"

// ---------------------------------------------------------------- live demand
// What a demand needs from the stream. Flags; combine with |.
enum Channel : std::uint8_t { Trades = 1, Quotes = 2, SessionBar = 4, FinalBars = 8 };

struct LiveDemand {
    Instrument instrument;
    int priority{0};             // lower = more important (Ticket=0, Chart=1, ...)
    std::uint8_t channels{0};    // Channel flags
    bool pinned{false};          // pinning applies within the demand's priority band only
    friend bool operator==(const LiveDemand& a, const LiveDemand& b) {
        return a.instrument.id == b.instrument.id && a.priority == b.priority && a.channels == b.channels &&
               a.pinned == b.pinned;
    }
};

// Only what changed since the last diff; generation bumps on every provider switch or reconnect.
struct DemandDiff {
    QVector<LiveDemand> added, changed;
    QVector<InstrumentId> removed;
    quint64 generation{0};
    bool empty() const { return added.isEmpty() && changed.isEmpty() && removed.isEmpty(); }
};

// Resources are declared by the provider, not assumed per instrument kind: IB stock and option
// lines are one pool. capacity < 0 means unlimited.
struct ResourcePool {
    QString id;
    int capacity{0};
};
struct ResourceCost {
    QString pool;
    int units{0};
};
enum class SubState : std::uint8_t { Desired, Acknowledged, Suspended };

struct SnapshotResult {
    InstrumentId id{0};
    bool ok{false};
    FetchError error{FetchError::None};
    Millis completed_at{0};
};

// Live data from a provider (docs/ib-alpaca-trading-plan.md, "New interfaces"). Streams run on the
// provider's FeedThread. Channels: Trades -> TradeTopic; Quotes -> QuoteTopic / OptionTickTopic;
// SessionBar -> session OHLCV and previous close on SnapshotTopic; FinalBars -> finished minute bars
// (and corrections) on LiveBarTopic with final = true. Every payload carries the provider id and the
// DemandDiff generation it was produced under. snapshot() is called only by SnapshotRotator;
// providers never run their own polling loops.
class ILiveProvider {
public:
    virtual ~ILiveProvider() = default;
    virtual QString id() const = 0;
    virtual QVector<ResourcePool> pools() const = 0;
    virtual QVector<ResourceCost> stream_cost(const LiveDemand& d) const = 0;  // per channel; may span pools
    virtual QVector<ResourceCost> snapshot_cost(const Instrument&) const { return {}; }
    virtual int snapshot_batch_max() const = 0;  // 1 for per-contract brokers
    virtual void apply(const DemandDiff& granted) = 0;  // only what changed, already allocated within the pools
    // Per-symbol completion or failure, by `deadline` at the latest. `done` runs on the GUI thread.
    virtual void snapshot(const QVector<Instrument>& batch, std::uint8_t missing_channels, Millis deadline,
                          std::function<void(QVector<SnapshotResult>)> done) = 0;
    virtual QHash<InstrumentId, SubState> states() const = 0;
    // Called (on any thread) when pools() changed: a refused connection (capacity 0) or a learned
    // lower capacity after a "too many subscriptions" refusal. LiveCoordinator re-allocates.
    virtual void set_pools_listener(std::function<void()> fn) {}
};

// ---------------------------------------------------------------- option chains
struct OptionRoot {
    QString root;             // IB trading class / Alpaca root symbol, e.g. "AAPL" or "AAPL1"
    double multiplier{100};
    bool standard{true};      // false for adjusted or non-standard deliverables (not tradable in v1)
};
struct ChainSpec {
    QString provider, feed;
    quint64 generation{0};
    FetchError error{FetchError::None};
    QString message;
    QVector<QDate> expiries;
    QVector<double> strikes;
    QVector<OptionRoot> roots;
};

// One contract of a chain: the instrument (compact OCC code, expiry, strike, right, multiplier,
// option_root; no id) and the previous day's open interest when the provider reports it.
struct ChainContract {
    Instrument instrument;
    double open_interest{kNaN};
    QDate oi_date;
};
struct ChainContracts {
    QVector<ChainContract> contracts;
    FetchError error{FetchError::None};
    QString message;
    quint64 generation{0};
};

class IOptionChainProvider {
public:
    virtual ~IOptionChainProvider() = default;
    virtual QString id() const = 0;
    virtual QString feed() const = 0;  // e.g. "opra", "indicative", "demo"; part of the chain cache key
    // Expiries, strikes and option roots. Providers return data only; OptionChainService stores it,
    // picks the default class and drops results whose generation is no longer current. `done` may run
    // on any thread; an empty spec with no expiries means nothing was found (or the request failed).
    virtual void expiries(const Instrument& underlying, quint64 generation, std::function<void(ChainSpec)> done) = 0;
    virtual void contracts(const Instrument& underlying, const QDate& expiry, const QString& root, quint64 generation,
                           std::function<void(ChainContracts)> done) = 0;
};

}  // namespace swa::market
