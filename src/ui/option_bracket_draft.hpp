// SPDX-License-Identifier: Apache-2.0
// swa_ui: what the two forms that place option brackets share (docs/quick-trade-tpsl-plan.md QB3, decision 0020): the
// chart's bracket ticket (B10, exits on the underlying's price) and the option chain's Quick Trade panel (exits on the
// underlying's price or on the option's own). The draft for the service, the "≈" estimate of the option's price with the
// underlying elsewhere (the chart's order lines use it too), and what the confirmation says. No widgets.
#pragma once

#include <cmath>
#include <optional>

#include "base/types.hpp"
#include "market/broker.hpp"
#include "trading/order_service.hpp"

namespace swa::ui {

struct AppContext;
struct BracketConfirmDetails;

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

// Which quotes an estimate may be made from (decision 0021, D2 and O1).
enum class EstimateRule {
    Strict,   // the forms: each mid only from a live, fresh two-sided quote (follow_problem). What they show leads to an order
    Display,  // the chart's order lines: quotes of any age, none delayed, and only while the options market is open
};
// What an estimate is made from, taken together: the underlying's price, the option's mid, the time to expiry (at least a
// minute), the rate, and the IV they give. A price that can't be used is NaN, and its issue says why when there was a quote.
struct OptionEstimateInputs {
    double und{kNaN}, mid{kNaN}, iv{kNaN}, years{kNaN}, rate{0}, strike{kNaN};
    bool call{true};
    QString und_issue, mid_issue;
    bool ok() const { return std::isfinite(iv); }
    double at(double level) const { return option_estimate(level, strike, years, rate, call, iv); }  // NaN without an IV
    std::optional<double> level_for(double premium) const { return option_level_for(premium, strike, years, rate, call, iv); }
    QString problem(const QString& underlying) const;  // why there is no estimate; empty when there is one
};
// `underlying_quote` nullopt: none. `chart_close`: Display's last resort for the underlying's price.
OptionEstimateInputs option_estimate_inputs(const AppContext& ctx, EstimateRule rule, const Instrument& option,
                                            const std::optional<market::MarketQuote>& option_quote,
                                            const std::optional<market::MarketQuote>& underlying_quote, Millis now,
                                            double chart_close = kNaN);

// ---- the confirmation
// What an option bracket's confirmation shows beyond its three orders, for either form and either basis: the cost, the loss
// and gain at the exits, the quotes now, the cautions and today's close. Everything is read from the confirmation itself
// (`c`, what will be sent) and from quotes taken now. `currency`: the underlying's (empty: dollars).
BracketConfirmDetails option_bracket_confirm_details(const AppContext& ctx, const orders::BracketConfirmation& c,
                                                     const QVector<orders::Issue>& issues, const Instrument& underlying,
                                                     const std::optional<market::MarketQuote>& option_quote,
                                                     const OptionEstimateInputs& estimate, const QString& currency, Millis now);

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
