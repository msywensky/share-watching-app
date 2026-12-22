// SPDX-License-Identifier: Apache-2.0
// swa_ui: what the two forms that place option brackets share (docs/quick-trade-tpsl-plan.md QB3, decision 0020): the
// chart's bracket ticket (B10, exits on the underlying's price) and the option chain's Quick Trade panel (exits on the
// underlying's price or on the option's own). The draft for the service, and the "≈" estimate of the option's price with
// the underlying elsewhere. Pure: no widgets, no services.
#pragma once

#include <optional>

#include "base/types.hpp"
#include "market/broker.hpp"
#include "trading/order_service.hpp"

namespace swa::ui {

// ---- the "≈" option prices (B10, the plan's "Option brackets on IB")
// The implied volatility of an option's mid with the underlying at `underlying`, `years` to expiry; nothing outside the
// no-arbitrage bounds or without the inputs.
std::optional<double> option_iv(double underlying, double strike, double years, double rate, bool call, double mid);
// Black-Scholes at `iv`, with the underlying at `level`, at the same time to expiry (today's: decay isn't modelled); NaN
// without the inputs.
double option_estimate(double level, double strike, double years, double rate, bool call, double iv);
// The inverse (QB3): the underlying's level at which the option's ≈ price is `premium`, at the same IV and time; nothing
// when no level gives it (market::bs::underlying_for_price) or without the inputs.
std::optional<double> option_level_for(double premium, double strike, double years, double rate, bool call, double iv);

// ---- the draft
// The entry every option bracket has: the option bought to open, Day, at its limit or at the market.
struct OptionBracketEntry {
    QString broker, account;
    Instrument option;
    std::optional<market::BrokerContract> option_contract;
    double quantity{0};
    market::OrderType type{market::OrderType::Limit};  // Limit or Market
    double limit{kNaN};                                 // a limit entry's limit
};
// Exits on the underlying's price (B10): each sells the option when the underlying reaches its level, a condition the
// broker holds on the underlying (`underlying` by `underlying_contract`'s broker identity).
struct UnderlyingExits {
    Instrument underlying;
    std::optional<market::BrokerContract> underlying_contract;
    market::TriggerMethod method{market::TriggerMethod::Last};
    bool regular_hours_only{true};
    double target_level{kNaN}, stop_level{kNaN};             // on the trigger grid
    market::OrderType exit_type{market::OrderType::Market};  // Market or Limit
    double target_limit{kNaN}, stop_limit{kNaN};             // Limit exits only
};
// Exits on the option's own price (QB2): a limit sell at the target, a stop (or stop-limit) sell at the stop.
struct PremiumExits {
    double target{kNaN};
    market::OrderType stop_type{market::OrderType::Stop};  // Stop or StopLimit
    double stop{kNaN};
    double stop_limit{kNaN};  // StopLimit only
};
// The service's draft: the entry, and the exits built from it by BracketDraft::legs(). The basis is said, never inferred.
orders::BracketDraft option_bracket_draft(const OptionBracketEntry& e, const UnderlyingExits& x);
orders::BracketDraft option_bracket_draft(const OptionBracketEntry& e, const PremiumExits& x);

}  // namespace swa::ui
