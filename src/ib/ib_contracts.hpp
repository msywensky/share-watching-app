// SPDX-License-Identifier: Apache-2.0
// swa_ib: resolves an Instrument to the exact IB contract with reqContractDetails, and keeps the answer in
// market::BrokerContractCache (broker "ib") so a contract is asked for once a day. Concurrent requests for one
// symbol are merged. Stocks are STK on SMART in USD, with the primary exchange when it is a known IB venue;
// options are OPT by the padded OCC symbol as localSymbol.
//
// Only an exact answer is returned: no match, or several that cannot be told apart, is nothing (fail closed).
#pragma once

#include <QJsonObject>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

#include "base/types.hpp"
#include "ib/ib_client.hpp"
#include "ibproto/ib_messages.hpp"
#include "market/registry.hpp"

namespace swa::ib {

struct ResolvedContract {
    ibproto::Contract contract;  // exact: con_id, local symbol, trading class, multiplier, ...
    double min_tick{0};
    QString market_rule_ids;     // comma-separated, one per valid exchange; the SMART one is chosen by the caller
    QString liquid_hours, trading_hours, time_zone_id;
    qint64 under_con_id{0};
    QString sec_type() const { return contract.sec_type; }
};

class IbContracts {
public:
    // Registers its handlers on `client`: construct it before client.start().
    IbContracts(IbClient& client, market::BrokerContractCache& cache);

    // The request for an instrument; nothing for a form IB cannot be asked for (an unconverted share class, a
    // malformed option symbol).
    static std::optional<ibproto::Contract> request_for(const Instrument& in);
    static store::BrokerContractRow to_row(const Instrument& in, const ResolvedContract& rc);
    static std::optional<ResolvedContract> from_row(const store::BrokerContractRow& row);
    static QString primary_exchange_for_ib(const QString& listing_venue);

    // Call on the GUI thread (the cache is read and written there). `done` always runs later on the GUI thread,
    // never inside resolve(), whether the answer comes from the cache, from IB or is nothing.
    void resolve(const Instrument& in, std::function<void(std::optional<ResolvedContract>)> done, qint64 max_age_ms = 24LL * 3600 * 1000);
    int requests_sent() const { return requests_; }

private:
    struct Pending {
        QString symbol;
        ibproto::Contract asked;
        std::vector<ibproto::ContractDetails> got;
        std::function<void(std::optional<store::BrokerContractRow>)> complete;
        Instrument instrument;
    };
    void fail_all();
    void finish(int req_id, bool ok);

    IbClient& client_;
    market::BrokerContractCache& cache_;
    std::mutex m_;
    std::unordered_map<int, Pending> pending_;
    std::atomic<int> requests_{0};
};

}  // namespace swa::ib
