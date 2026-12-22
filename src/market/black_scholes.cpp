// SPDX-License-Identifier: Apache-2.0
#include "market/black_scholes.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace swa::market::bs {

namespace {
constexpr double kInvSqrt2 = 0.70710678118654752440;
constexpr double kInvSqrt2Pi = 0.39894228040143267794;

bool valid(const Inputs& in) {
    return in.spot > 0 && in.strike > 0 && in.years > 0 && in.vol > 0 && std::isfinite(in.spot) &&
           std::isfinite(in.strike) && std::isfinite(in.years) && std::isfinite(in.vol) && std::isfinite(in.rate);
}
struct D {
    double d1, d2;
};
D d12(const Inputs& in) {
    const double sv = in.vol * std::sqrt(in.years);
    const double d1 = (std::log(in.spot / in.strike) + (in.rate + 0.5 * in.vol * in.vol) * in.years) / sv;
    return {d1, d1 - sv};
}
}  // namespace

double norm_cdf(double x) { return 0.5 * std::erfc(-x * kInvSqrt2); }
double norm_pdf(double x) { return kInvSqrt2Pi * std::exp(-0.5 * x * x); }

double price(const Inputs& in) {
    if (!valid(in)) return std::numeric_limits<double>::quiet_NaN();
    const auto [d1, d2] = d12(in);
    const double df = std::exp(-in.rate * in.years);
    return in.call ? in.spot * norm_cdf(d1) - in.strike * df * norm_cdf(d2)
                   : in.strike * df * norm_cdf(-d2) - in.spot * norm_cdf(-d1);
}

std::optional<Greeks> greeks(const Inputs& in) {
    if (!valid(in)) return std::nullopt;
    const auto [d1, d2] = d12(in);
    const double df = std::exp(-in.rate * in.years);
    const double sqrt_t = std::sqrt(in.years);
    Greeks g;
    g.price = price(in);
    g.delta = in.call ? norm_cdf(d1) : norm_cdf(d1) - 1.0;
    g.gamma = norm_pdf(d1) / (in.spot * in.vol * sqrt_t);
    const double decay = -in.spot * norm_pdf(d1) * in.vol / (2.0 * sqrt_t);
    const double theta_year = in.call ? decay - in.rate * in.strike * df * norm_cdf(d2)
                                      : decay + in.rate * in.strike * df * norm_cdf(-d2);
    g.theta_per_day = theta_year / 365.0;
    g.vega_per_point = in.spot * norm_pdf(d1) * sqrt_t / 100.0;
    return g;
}

std::optional<double> implied_vol(const Inputs& in, double option_price) {
    Inputs x = in;
    x.vol = 0.2;
    if (!(in.spot > 0 && in.strike > 0 && in.years > 0) || !std::isfinite(option_price)) return std::nullopt;
    const double df = std::exp(-in.rate * in.years);
    // No-arbitrage bounds for a European option.
    const double lower = in.call ? std::max(0.0, in.spot - in.strike * df) : std::max(0.0, in.strike * df - in.spot);
    const double upper = in.call ? in.spot : in.strike * df;
    if (option_price <= lower + 1e-12 || option_price >= upper) return std::nullopt;

    constexpr double kLo = 0.0001, kHi = 5.0;
    double lo = kLo, hi = kHi;
    x.vol = kLo;
    if (price(x) > option_price) return std::nullopt;
    x.vol = kHi;
    if (price(x) < option_price) return std::nullopt;

    // Newton steps, kept inside a shrinking bisection bracket so it always converges.
    double v = 0.3;
    for (int i = 0; i < 100; ++i) {
        x.vol = v;
        const double diff = price(x) - option_price;
        if (std::abs(diff) < 1e-13) return v;
        if (diff > 0) hi = v;
        else lo = v;
        const auto [d1, d2] = d12(x);
        (void)d2;
        const double vega = in.spot * norm_pdf(d1) * std::sqrt(in.years);
        double next = vega > 1e-12 ? v - diff / vega : 0.5 * (lo + hi);
        if (!(next > lo && next < hi)) next = 0.5 * (lo + hi);
        if (std::abs(next - v) < 1e-12) return next;
        v = next;
    }
    return std::abs(hi - lo) < 1e-6 ? std::optional<double>(0.5 * (lo + hi)) : std::nullopt;
}

std::optional<double> underlying_for_price(const Inputs& in, double option_price) {
    if (!(in.strike > 0 && in.years > 0 && in.vol > 0) || !std::isfinite(in.strike) || !std::isfinite(in.years) ||
        !std::isfinite(in.vol) || !std::isfinite(in.rate) || !std::isfinite(option_price) || !(option_price > 0))
        return std::nullopt;
    Inputs x = in;
    // Bisection on the log of the spot: the price is monotonic in it (rising for a call, falling for a put).
    double lo = std::log(in.strike / 100.0), hi = std::log(in.strike * 100.0);
    auto at = [&](double log_spot) {
        x.spot = std::exp(log_spot);
        return price(x);
    };
    const double p_lo = at(lo), p_hi = at(hi);
    if (!std::isfinite(p_lo) || !std::isfinite(p_hi)) return std::nullopt;
    const double small = std::min(p_lo, p_hi), large = std::max(p_lo, p_hi);
    if (option_price < small || option_price > large) return std::nullopt;  // outside what the range reaches
    const bool rising = in.call;
    for (int i = 0; i < 200 && hi - lo > 1e-13; ++i) {
        const double mid = 0.5 * (lo + hi);
        const double p = at(mid);
        if ((p < option_price) == rising) lo = mid;
        else hi = mid;
    }
    return std::exp(0.5 * (lo + hi));
}

}  // namespace swa::market::bs
