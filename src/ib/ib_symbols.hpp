// SPDX-License-Identifier: Apache-2.0
// swa_ib: IB symbols and trading days (docs/ib-alpaca-trading-plan.md, Phase 5 items 4 and 5).
//
// The master list is the Nasdaq Trader list (market::NasdaqSymbolSource), as with Alpaca. A typed search that
// finds too little locally asks reqMatchingSymbols, at most once a second; only US stocks and ETFs in USD are
// kept. Contracts themselves are resolved lazily (IbContracts).
//
// The calendar comes from ContractDetails.liquidHours of SPY ("20261210:0930-20261210:1600;20261212:CLOSED"),
// in the contract's time zone (US/Eastern), as store::CalendarDay rows for MarketCalendar::apply_overrides("ib").
#pragma once

#include <QObject>
#include <QTimer>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include "ib/ib_client.hpp"
#include "market/market.hpp"
#include "market/nasdaq.hpp"

namespace swa::ib {

// The days in `liquid_hours` (one entry per day; a day may have several sessions, joined here into the first
// open and the last close). An entry that cannot be read is skipped.
QVector<store::CalendarDay> parse_liquid_hours(const QString& liquid_hours);
// Whether an IB time-zone id is New York time (the calendar's exchange time).
bool is_new_york_zone(const QString& time_zone_id);

class IbSymbolProvider final : public QObject, public market::ISymbolProvider {
    Q_OBJECT
public:
    static constexpr int kMinIntervalMs = 1000;  // reqMatchingSymbols: one a second
    static constexpr int kTimeoutMs = 5000;

    // Registers its handlers on `client`: construct it before client.start().
    IbSymbolProvider(IbClient& client, std::unique_ptr<market::HttpTransport> nasdaq_transport, QObject* parent = nullptr);

    bool available() const override { return true; }
    // Answers once, on the GUI thread. A search waiting for its turn is answered empty when a newer one replaces it.
    void search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) override;
    void refresh_master(std::function<void(QVector<Instrument>)> done) override { nasdaq_.refresh_master(std::move(done)); }

    // A match as an instrument: US stocks and ETFs in USD only.
    static std::optional<Instrument> to_instrument(const ibproto::SymbolMatch& m);
    int requests_sent() const { return requests_; }

private:
    struct Search {
        QString q;
        int limit{0};
        std::function<void(QVector<Instrument>)> done;
    };
    void send_next();
    void answer(int req_id, QVector<Instrument> found);

    IbClient& client_;
    market::NasdaqSymbolSource nasdaq_;
    QTimer turn_;           // GUI thread: the next search waits for its turn
    qint64 last_sent_{0};   // GUI thread
    std::optional<Search> queued_;
    int requests_{0};

    std::mutex m_;
    QHash<int, Search> in_flight_;  // by request id
};

}  // namespace swa::ib
