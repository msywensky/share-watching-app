// SPDX-License-Identifier: Apache-2.0
// swa_market: Black-Scholes prices, greeks and implied volatility for European options (no
// dividends). Used for the demo chain's prices and greeks, and for local IV/greeks from streamed
// option quotes (Phase 3). Textbook formulas (Black & Scholes 1973; Hull, "Options, Futures and
// Other Derivatives").
#pragma once

#include <optional>

namespace swa::market::bs {

struct Inputs {
    double spot{0};    // underlying price
    double strike{0};
    double years{0};   // time to expiry in years (> 0)
    double rate{0};    // continuously compounded risk-free rate, e.g. 0.04
    double vol{0};     // annualised volatility, e.g. 0.25
    bool call{true};
};

struct Greeks {
    double price{0};
    double delta{0};
    double gamma{0};
    double theta_per_day{0};  // change in price per calendar day
    double vega_per_point{0}; // change in price per 1 volatility point (0.01)
};

double norm_cdf(double x);
double norm_pdf(double x);
// NaN for invalid inputs (non-positive spot, strike, years or vol).
double price(const Inputs& in);
std::optional<Greeks> greeks(const Inputs& in);
// Implied volatility for `option_price` (in.vol is ignored). nullopt when the price is outside the
// no-arbitrage bounds or the solver doesn't converge. Result within [0.0001, 5.0].
std::optional<double> implied_vol(const Inputs& in, double option_price);
// The underlying's price at which the option is worth `option_price` at in.vol (in.spot is ignored): the inverse of price()
// in the spot, which a call's price rises with and a put's falls with. Searched between strike / 100 and strike × 100;
// nullopt when no spot in that range gives the price (a put's premium at or above what it is worth with the underlying
// near zero, a premium of zero or less) or without the inputs (non-positive strike, years or vol). Never an answer
// outside the range.
std::optional<double> underlying_for_price(const Inputs& in, double option_price);

}  // namespace swa::market::bs
