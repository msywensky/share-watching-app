// SPDX-License-Identifier: Apache-2.0
// swa_ib: the option chain from IB (docs/ib-alpaca-trading-plan.md, Phase 6).
//
// - Expiries, strikes and trading classes: reqSecDefOptParams on the underlying's contract id, SMART only, every
//   trading class as an option root (the default class is OptionChainService's default_root()).
// - An expiry's contracts: one reqContractDetails (OPT, the expiry and the trading class; strike and right blank),
//   mapped to Instruments by their OCC local symbol. The IB details go to the contract cache, so streaming a row
//   later asks IB for nothing more. IB reports no open interest here: it streams with the row (generic tick 101).
//
// The provider returns data only: storage, the per-day cache, merging and generations are OptionChainService's.
#pragma once

#include <QObject>

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <unordered_map>

#include "ib/ib_client.hpp"
#include "ib/ib_contracts.hpp"
#include "market/market.hpp"

namespace swa::ib {

class IbOptionChainProvider final : public QObject, public market::IOptionChainProvider {
    Q_OBJECT
public:
    static constexpr int kTimeoutMs = 60000;  // an expiry of a large chain takes seconds; past this it has failed

    // Registers its handlers on `client`: construct it before client.start().
    IbOptionChainProvider(IbClient& client, IbContracts& contracts, market::BrokerContractCache& cache, market::MarketCalendar& cal,
                          QObject* parent = nullptr);

    QString id() const override;
    QString feed() const override { return "ib"; }
    // Call on the GUI thread. `done` runs once, on the GUI thread or IB's connection thread.
    void expiries(const Instrument& underlying, quint64 generation, std::function<void(market::ChainSpec)> done) override;
    void contracts(const Instrument& underlying, const QDate& expiry, const QString& root, quint64 generation,
                   std::function<void(market::ChainContracts)> done) override;

    // The chain from IB's answers: SMART only, expiries from `today`, every trading class as a root.
    static market::ChainSpec spec_from(const QVector<ibproto::OptionParams>& params, const QDate& today);
    // One contract as an Instrument (compact OCC code, expiry, strike, right, multiplier, trading class); nothing
    // for an answer that is not an option with an OCC local symbol.
    static std::optional<Instrument> instrument_from(const ibproto::ContractDetails& d, InstrumentId underlying);
    static ibproto::Contract chain_request(const Instrument& underlying, const QDate& expiry, const QString& root);

    void set_timeout_ms(int ms) { timeout_ms_ = ms; }  // tests
    int requests_sent() const { return requests_; }

private:
    struct SecDef {
        QVector<ibproto::OptionParams> got;
        std::function<void(market::ChainSpec)> done;
        quint64 generation{0};
        QDate today;
    };
    void finish_sec_def(int req_id, market::FetchError err, const QString& message);

    IbClient& client_;
    IbContracts& contracts_;
    market::BrokerContractCache& cache_;
    market::MarketCalendar& cal_;
    int timeout_ms_{kTimeoutMs};
    std::mutex m_;
    std::unordered_map<int, SecDef> sec_defs_;  // by request id; IB's connection thread and the GUI thread
    std::atomic<int> requests_{0};
};

}  // namespace swa::ib
