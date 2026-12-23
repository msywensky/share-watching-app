// SPDX-License-Identifier: Apache-2.0
#include "ui/option_bracket_draft.hpp"

#include <algorithm>
#include <cmath>

#include "base/format.hpp"
#include "hub/hub.hpp"
#include "market/black_scholes.hpp"
#include "market/registry.hpp"
#include "market/market.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_working.hpp"
#include "ui/order_form.hpp"
#include "ui/order_ticket.hpp"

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

QString OptionEstimateInputs::problem(const QString& underlying) const {
    const QString sym = underlying.isEmpty() ? QString("the underlying") : underlying;
    if (!mid_issue.isEmpty()) return QString("No estimate for %1 from the option's quote: %2.").arg(sym, mid_issue);
    if (!std::isfinite(mid)) return QString("No estimate for %1: no option quote.").arg(sym);
    if (!und_issue.isEmpty()) return QString("No estimate for %1 from its quote: %2.").arg(sym, und_issue);
    if (!std::isfinite(und)) return QString("No estimate for %1: no %1 quote.").arg(sym);
    if (!std::isfinite(years)) return QString("No estimate for %1: no time to expiry.").arg(sym);
    if (!ok()) return QString("No estimate for %1: the option's price gives no volatility.").arg(sym);
    return {};
}

namespace {
constexpr Millis kStrictQuoteMs = 15000;

// " (delayed)", " (snapshot)" or " (1 min old)" for a quote that isn't live, else nothing.
QString not_live_text(const market::MarketQuote& q, Millis now) {
    if (q.delayed) return " (delayed)";
    if (!q.stream) return " (snapshot)";
    const Millis t = std::max(q.bid_time, q.ask_time);
    return t > 0 && now - t > kStrictQuoteMs ? QString(" (%1 old)").arg(fmt::age(now - t)) : QString();
}

double two_sided_mid(const market::MarketQuote& q) {
    return market::valid_price(q.bid) && market::valid_price(q.ask) && q.ask >= q.bid ? (q.bid + q.ask) / 2 : kNaN;
}
}  // namespace

OptionEstimateInputs option_estimate_inputs(const AppContext& ctx, EstimateRule rule, const Instrument& option,
                                            const std::optional<market::MarketQuote>& option_quote,
                                            const std::optional<market::MarketQuote>& underlying_quote, Millis now, double chart_close) {
    OptionEstimateInputs s;
    s.strike = option.strike;
    s.call = option.right.toUpper() == QChar('C');
    if (rule == EstimateRule::Strict) {
        // As a followed price: an estimate from a stale, delayed or snapshot quote would show levels and a loss the market
        // no longer gives.
        // Never older than 15 s, whatever the portfolio's display setting allows (up to 10 minutes): limits start from it.
        const Millis fresh = std::min<Millis>(ctx.orders ? ctx.orders->freshness_ms() : kStrictQuoteMs, kStrictQuoteMs);
        auto mid_of = [&](const std::optional<market::MarketQuote>& q, QString* issue) {
            if (!q) return kNaN;
            if (const QString p = follow_problem(q, Follow::Mid, now, fresh); !p.isEmpty()) {
                *issue = p.left(1).toLower() + p.mid(1);
                return kNaN;
            }
            return (q->bid + q->ask) / 2;
        };
        s.und = mid_of(underlying_quote, &s.und_issue);
        s.mid = mid_of(option_quote, &s.mid_issue);
    } else {
        // Hours that aren't known count as open.
        if (ctx.calendar && !ctx.calendar->is_open(option.exchange, now).value_or(true)) s.mid_issue = "the options market is closed";
        else if (option_quote && option_quote->delayed) s.mid_issue = "quote is delayed, not live";
        else if (option_quote) s.mid = two_sided_mid(*option_quote);
        if (underlying_quote && underlying_quote->delayed) {
            s.und_issue = "quote is delayed, not live";
        } else {
            if (underlying_quote) s.und = market::valid_price(underlying_quote->last) ? underlying_quote->last : two_sided_mid(*underlying_quote);
            if (!std::isfinite(s.und)) s.und = chart_close;
        }
    }
    if (ctx.calendar && option.expiry.isValid()) s.years = std::max(ctx.calendar->years_to_expiry(option.expiry, now), 1.0 / (365.0 * 24 * 60));
    s.rate = hub::risk_free_rate(ctx.hub ? ctx.hub->last(hub::OptionModelTopic{}) : std::nullopt);
    if (const auto iv = option_iv(s.und, s.strike, s.years, s.rate, s.call, s.mid)) s.iv = *iv;
    return s;
}

BracketConfirmDetails option_bracket_confirm_details(const AppContext& ctx, const orders::BracketConfirmation& c,
                                                     const QVector<orders::Issue>& issues, const Instrument& underlying,
                                                     const std::optional<market::MarketQuote>& option_quote,
                                                     const OptionEstimateInputs& estimate, const QString& currency, Millis now) {
    BracketConfirmDetails d;
    const auto& legs = c.legs;
    const auto& entry = legs[0];
    const auto& in = entry.instrument;
    const QString sym = underlying.symbol(), about = QString::fromUtf8("≈ ");
    const auto* e = ctx.brokers ? ctx.brokers->entry(entry.broker) : nullptr;
    d.broker_name = e ? e->name : entry.broker;
    const double mult = entry.contract.multiplier > 0 ? entry.contract.multiplier : in.multiplier > 0 ? in.multiplier : 1;
    const double units = entry.quantity * mult;
    // A market entry is reckoned at the ask now: "≈" what it costs, and the loss and gain from there.
    const bool market_entry = entry.type == OrderType::Market;
    const double paid = market_entry ? (option_quote && market::valid_price(option_quote->ask) ? option_quote->ask : kNaN) : entry.limit_price;
    if (std::isfinite(paid)) d.cost = (market_entry ? about : QString()) + fmt::money(paid * units, currency);
    const bool premium = c.draft.exit_basis == market::ExitBasis::Premium;
    if (premium) {
        if (std::isfinite(paid)) {
            const QString approx = market_entry ? about : QString();
            d.max_loss = approx + fmt::money_signed((legs[2].stop_price - paid) * units, currency);
            d.gain = approx + fmt::money_signed((legs[1].limit_price - paid) * units, currency);
        }
    } else if (std::isfinite(paid)) {
        // Exits on the underlying's price: the option's price there is only an estimate.
        auto at = [&](int leg, const char* whose) {
            const double p = legs[leg].trigger ? estimate.at(legs[leg].trigger->price) : kNaN;
            // A limit exit never sells below its limit, and may sell there: the figure is at the limit.
            if (const double limit = legs[leg].limit_price; legs[leg].type == OrderType::Limit && std::isfinite(limit))
                return (market_entry ? about : QString()) + fmt::money_signed((limit - paid) * units, currency) +
                       QString(" (at its limit %1, the least it sells for%2)")
                           .arg(fmt::price(limit), std::isfinite(p) ? QString::fromUtf8("; ≈ %1 at the %2's level").arg(fmt::price(p, 2), whose)
                                                                    : QString());
            if (!std::isfinite(p)) return QString();
            return about + fmt::money_signed((p - paid) * units, currency) +
                   QString(" (estimated, if it sells near %1 at the %2's level)").arg(fmt::price(p, 2), whose);
        };
        d.max_loss = at(2, "stop");
        d.gain = at(1, "target");
    }
    QStringList quotes;
    if (option_quote && (std::isfinite(option_quote->bid) || std::isfinite(option_quote->ask)))
        quotes << QString("option bid %1 · ask %2%3")
                      .arg(fmt::price(option_quote->bid), fmt::price(option_quote->ask), not_live_text(*option_quote, now));
    if (std::isfinite(estimate.und)) quotes << QString("%1 %2").arg(sym, fmt::price(estimate.und));
    d.quote_now = quotes.join(QString::fromUtf8(" · "));
    for (const auto& i : issues)
        if (i.level == orders::Issue::Notice && ((i.code.endsWith("spread") && i.highlight) || i.code == "bracket.option.hours")) d.cautions << i.text;
    if (market_entry)
        d.cautions << QString("A market entry buys at the option's ask when it arrives, whatever it is then (%1 now). With a wide "
                              "spread or in a fast market it can cost well above the mid.")
                          .arg(std::isfinite(paid) ? fmt::price(paid) : QString("no ask"));
    if (premium) {
        if (legs[2].type == OrderType::StopLimit)
            d.cautions << "A stop-limit may not fill if the option's price gaps through its limit. The position then has no stop.";
        else
            d.cautions << QString("The stop becomes a market order once triggered, and sells at the option's bid: in a fast or "
                                  "thin market well below %1.").arg(fmt::price(legs[2].stop_price));
    } else {
        if (legs[1].type == OrderType::Market)
            d.cautions << QString("A market exit sells at the option's bid once %1 reaches its level. In a fast market the bid can be "
                                  "far below the estimate.").arg(sym);
        else
            d.cautions << QString("A limit exit may not fill once %1 reaches its level. The position then has no exit.").arg(sym);
        if (estimate.ok())
            d.cautions << QString::fromUtf8("The ≈ prices are Black-Scholes estimates at IV %1: real fills move with volatility and decay.")
                              .arg(fmt::percent(estimate.iv));
        else
            d.cautions << estimate.problem(sym) +
                              (legs[1].type == OrderType::Limit ? "" : " The loss at the stop and the gain at the target can't be shown.");
    }
    // When the exits end (QB3, T6), from the calendar's close for the option today.
    if (const auto end = calendar_close(ctx.calendar)(in, now)) d.session_close = end->text;
    d.expires_today = in.expiry.isValid() && in.expiry == exchange_date(ctx.calendar, in, now);
    return d;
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
