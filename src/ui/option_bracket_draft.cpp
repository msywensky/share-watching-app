// SPDX-License-Identifier: Apache-2.0
#include "ui/option_bracket_draft.hpp"

#include <cmath>

#include "market/black_scholes.hpp"

namespace swa::ui {

using market::OrderType;

std::optional<double> option_iv(double underlying, double strike, double years, double rate, bool call, double mid) {
    if (!(underlying > 0) || !(strike > 0) || !(years > 0) || !(mid > 0) || !std::isfinite(rate)) return std::nullopt;
    return market::bs::implied_vol(market::bs::Inputs{underlying, strike, years, rate, 0, call}, mid);
}

double option_estimate(double level, double strike, double years, double rate, bool call, double iv) {
    if (!(level > 0) || !(strike > 0) || !(years > 0) || !(iv > 0) || !std::isfinite(rate)) return kNaN;
    return market::bs::price(market::bs::Inputs{level, strike, years, rate, iv, call});
}

std::optional<double> option_level_for(double premium, double strike, double years, double rate, bool call, double iv) {
    if (!(premium > 0) || !(strike > 0) || !(years > 0) || !(iv > 0) || !std::isfinite(rate)) return std::nullopt;
    return market::bs::underlying_for_price(market::bs::Inputs{0, strike, years, rate, iv, call}, premium);
}

namespace {
orders::BracketDraft entry_of(const OptionBracketEntry& e) {
    orders::BracketDraft d;
    auto& r = d.entry;
    r.broker = e.broker;
    r.account = e.account;
    r.instrument = e.option;
    if (e.option_contract) r.contract = *e.option_contract;
    r.side = market::Side::Buy;
    r.quantity = e.quantity;
    r.type = e.type == OrderType::Market ? OrderType::Market : OrderType::Limit;
    r.tif = market::Tif::Day;
    r.limit_price = r.type == OrderType::Limit ? e.limit : kNaN;
    return d;
}
}  // namespace

orders::BracketDraft option_bracket_draft(const OptionBracketEntry& e, const UnderlyingExits& x) {
    auto d = entry_of(e);
    orders::OptionExits o;
    o.underlying = x.underlying;
    if (x.underlying_contract) o.underlying_ref = x.underlying_contract->ref;
    o.method = x.method;
    o.regular_hours_only = x.regular_hours_only;
    o.target_level = x.target_level;
    o.stop_level = x.stop_level;
    o.exit_type = x.exit_type;
    o.target_limit = x.exit_type == OrderType::Limit ? x.target_limit : kNaN;
    o.stop_limit = x.exit_type == OrderType::Limit ? x.stop_limit : kNaN;
    d.option = o;
    d.exit_basis = market::ExitBasis::Underlying;  // decision 0020: said, never inferred
    return d;
}

orders::BracketDraft option_bracket_draft(const OptionBracketEntry& e, const PremiumExits& x) {
    auto d = entry_of(e);
    d.target_price = x.target;
    d.stop_type = x.stop_type;
    d.stop_price = x.stop;
    d.stop_limit_price = x.stop_type == OrderType::StopLimit ? x.stop_limit : kNaN;
    d.exit_basis = market::ExitBasis::Premium;
    return d;
}

}  // namespace swa::ui
