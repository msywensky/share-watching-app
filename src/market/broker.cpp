// SPDX-License-Identifier: Apache-2.0
#include "market/broker.hpp"

#include "base/format.hpp"
#include "market/providers.hpp"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace swa::market {

namespace {
// Index of the tier that applies at `price` (the last tier starting at or below it), or -1.
int tier_at(const TickLadder& l, double price) {
    int idx = -1;
    for (int i = 0; i < l.tiers.size(); ++i)
        if (price + kEps >= l.tiers[i].first) idx = i;
    return l.tiers.isEmpty() ? -1 : (idx < 0 ? 0 : idx);
}
}  // namespace

double TickLadder::increment_at(double price) const {
    const int i = tier_at(*this, price);
    return i < 0 ? 0.0 : tiers[i].second;
}

bool TickLadder::on_ladder(double price) const {
    const int i = tier_at(*this, price);
    if (i < 0 || !std::isfinite(price)) return false;
    const double inc = tiers[i].second;
    if (inc <= 0) return false;
    const double base = price + kEps >= tiers[i].first ? tiers[i].first : 0.0;
    const double n = (price - base) / inc;
    return std::abs(n - std::round(n)) < 1e-6;
}

double TickLadder::step(double price, int steps) const {
    if (tiers.isEmpty() || !std::isfinite(price)) return price;
    double p = price;
    for (int k = 0; k < std::abs(steps); ++k) {
        int i = tier_at(*this, p);
        if (steps > 0) {
            // The smallest valid price above p; landing past the next tier's start snaps to it.
            const double base = tiers[i].first, inc = tiers[i].second;
            if (inc <= 0) return p;
            double next = base + (std::floor((p - base) / inc + kEps) + 1) * inc;
            if (i + 1 < tiers.size() && next > tiers[i + 1].first - kEps) next = tiers[i + 1].first;
            p = next;
        } else {
            // The largest valid price below p. At a tier's start, step with the tier below.
            if (i > 0 && std::abs(p - tiers[i].first) < kEps) --i;
            const double base = tiers[i].first, inc = tiers[i].second;
            if (inc <= 0) return p;
            const double n = std::ceil((p - base) / inc - kEps) - 1;
            if (n < 0) return p;  // already at the lowest valid price
            p = base + n * inc;
        }
        p = std::round(p * 1e8) / 1e8;
    }
    return p;
}

namespace {

// One row per state. The key is what the journal stores on disk: never change one. The label is what the UI shows.
struct StateName {
    OrderState state;
    const char* key;
    const char* label;
};
constexpr StateName kStateNames[] = {
    {OrderState::Draft, "draft", "Draft"},
    {OrderState::Previewed, "previewed", "Previewed"},
    {OrderState::Submitting, "submitting", "Submitting"},
    {OrderState::Working, "working", "Working"},
    {OrderState::PartiallyFilled, "partially_filled", "Part filled"},
    {OrderState::PendingReplace, "pending_replace", "Amending"},
    {OrderState::Replaced, "replaced", "Replaced"},
    {OrderState::PendingCancel, "pending_cancel", "Cancelling"},
    {OrderState::Filled, "filled", "Filled"},
    {OrderState::Cancelled, "cancelled", "Cancelled"},
    {OrderState::Rejected, "rejected", "Rejected"},
    {OrderState::Unknown, "unknown", "Unknown"},
};

const StateName& name_of(OrderState s) {
    for (const auto& n : kStateNames)
        if (n.state == s) return n;
    return kStateNames[std::size(kStateNames) - 1];  // Unknown
}

}  // namespace

QString order_type_code(OrderType t) {
    switch (t) {
    case OrderType::Limit: return QStringLiteral("LMT");
    case OrderType::Market: return QStringLiteral("MKT");
    case OrderType::Stop: return QStringLiteral("STP");
    case OrderType::StopLimit: return QStringLiteral("STP LMT");
    }
    return QStringLiteral("LMT");
}

std::optional<OrderType> order_type_from_code(const QString& code) {
    for (auto t : {OrderType::Limit, OrderType::Market, OrderType::Stop, OrderType::StopLimit})
        if (order_type_code(t) == code) return t;
    return std::nullopt;
}

QString bracket_role_key(BracketRole r) {
    switch (r) {
    case BracketRole::Entry: return QStringLiteral("entry");
    case BracketRole::TakeProfit: return QStringLiteral("take_profit");
    case BracketRole::StopLoss: return QStringLiteral("stop_loss");
    case BracketRole::None: break;
    }
    return {};
}

QString exit_basis_key(ExitBasis b) {
    switch (b) {
    case ExitBasis::Underlying: return QStringLiteral("underlying");
    case ExitBasis::Premium: return QStringLiteral("premium");
    case ExitBasis::Unknown: return QStringLiteral("unknown");
    case ExitBasis::Own: break;
    }
    return {};
}

ExitBasis exit_basis_from_key(const QString& key) {
    if (key.isEmpty()) return ExitBasis::Own;
    if (key == QLatin1String("underlying")) return ExitBasis::Underlying;
    if (key == QLatin1String("premium")) return ExitBasis::Premium;
    return ExitBasis::Unknown;
}

namespace {
// The types and triggers two exits have on an instrument, by what their prices are in: a bracket's, and those of a position
// already held (decisions 0020 and 0024).
QString exit_types_problem(const Instrument& in, ExitBasis basis, const OrderRequest& tp, const OrderRequest& sl) {
    if (!in.is_option()) {
        if (in.kind != InstrumentKind::Stock && in.kind != InstrumentKind::Etf) return QObject::tr("brackets are for stocks, ETFs and options");
        if (basis != ExitBasis::Own) return QObject::tr("a stock's exits are its own prices");
        if (tp.trigger || sl.trigger) return QObject::tr("a stock's exit waits for another price");
        if (tp.type != OrderType::Limit || !has_stop(sl.type)) return QObject::tr("a stock's exits are a limit and a stop");
        return {};
    }
    switch (basis) {
    case ExitBasis::Underlying:
        if (!tp.trigger || !sl.trigger) return QObject::tr("an exit is missing the underlying's price it waits for");
        for (const auto* x : {&tp, &sl})
            if (x->type != OrderType::Market && x->type != OrderType::Limit)
                return QObject::tr("an exit that waits for the underlying is a market or limit order");
        return {};
    case ExitBasis::Premium:
        if (tp.trigger || sl.trigger) return QObject::tr("an exit on the option's own price waits for another price");
        if (tp.type != OrderType::Limit) return QObject::tr("the take profit on the option's own price is a limit order");
        if (!has_stop(sl.type)) return QObject::tr("the stop loss on the option's own price is a stop or stop-limit order");
        return {};
    case ExitBasis::Own: return QObject::tr("an option bracket's exits don't say what their prices are in");
    case ExitBasis::Unknown: break;
    }
    return QObject::tr("its exits are of a kind this version doesn't know");
}
}  // namespace

QString bracket_shape_problem(const OrderRequest& e, const OrderRequest& tp, const OrderRequest& sl) {
    if (e.bracket_role != BracketRole::Entry || tp.bracket_role != BracketRole::TakeProfit || sl.bracket_role != BracketRole::StopLoss)
        return QObject::tr("its orders aren't an entry, a take profit and a stop loss");
    if (tp.exit_basis != e.exit_basis || sl.exit_basis != e.exit_basis)
        return QObject::tr("its orders disagree on what the exits' prices are in");
    if (e.trigger) return QObject::tr("its entry waits for another price");
    if (e.exits_only || tp.exits_only || sl.exits_only) return QObject::tr("an order of it belongs to exits placed without an entry");
    if (tp.side == e.side || sl.side == e.side) return QObject::tr("an exit is on the entry's side");
    if (e.instrument.is_option()) {
        if (e.side != Side::Buy) return QObject::tr("an option bracket buys its option");
        if (e.type != OrderType::Limit && e.type != OrderType::Market)
            return QObject::tr("an option bracket's entry is a limit or market order");
    }
    return exit_types_problem(e.instrument, e.exit_basis, tp, sl);
}

QString exits_shape_problem(const OrderRequest& tp, const OrderRequest& sl, bool as_placed) {
    if (tp.bracket_role != BracketRole::TakeProfit || sl.bracket_role != BracketRole::StopLoss)
        return QObject::tr("its orders aren't a take profit and a stop loss");
    if (!tp.exits_only || !sl.exits_only) return QObject::tr("its orders aren't both marked as exits without an entry");
    if (!tp.parent_ref.isEmpty() || !sl.parent_ref.isEmpty()) return QObject::tr("an exit without an entry names one");
    if (tp.bracket_id != sl.bracket_id || tp.broker != sl.broker || tp.account != sl.account)
        return QObject::tr("its orders aren't of one group and account");
    if (tp.instrument.code != sl.instrument.code || tp.instrument.kind != sl.instrument.kind || tp.contract.ref != sl.contract.ref)
        return QObject::tr("its orders are for different contracts");
    if (tp.side != sl.side) return QObject::tr("its orders are on different sides");
    if (tp.exit_basis != sl.exit_basis) return QObject::tr("its orders disagree on what the exits' prices are in");
    if (as_placed && std::abs(tp.quantity - sl.quantity) > kEps) return QObject::tr("its orders are for different quantities");
    if (tp.instrument.is_option() && tp.side != Side::Sell) return QObject::tr("an option's exits sell it");
    // The two sides of one price: a call's take profit waits for a rise and its stop loss for a fall, a put's the other way.
    if (tp.trigger && sl.trigger &&
        (tp.trigger->contract_ref != sl.trigger->contract_ref || tp.trigger->at_or_above == sl.trigger->at_or_above ||
         tp.trigger->at_or_above != (tp.instrument.right.toUpper() == QChar('C'))))
        return QObject::tr("its orders don't wait for the two sides of one price");
    return exit_types_problem(tp.instrument, tp.exit_basis, tp, sl);
}

QString trigger_method_key(TriggerMethod m) {
    return m == TriggerMethod::Midpoint ? QStringLiteral("mid") : QStringLiteral("last");
}

std::optional<TriggerMethod> trigger_method_from_key(const QString& key) {
    if (key == QLatin1String("last")) return TriggerMethod::Last;
    if (key == QLatin1String("mid")) return TriggerMethod::Midpoint;
    return std::nullopt;
}

bool same_trigger_shape(const std::optional<PriceTrigger>& a, const std::optional<PriceTrigger>& b) {
    if (!a || !b) return !a && !b;
    return a->contract_ref == b->contract_ref && a->at_or_above == b->at_or_above && a->method == b->method &&
           a->regular_hours_only == b->regular_hours_only;
}

bool same_trigger(const std::optional<PriceTrigger>& a, const std::optional<PriceTrigger>& b) {
    return same_trigger_shape(a, b) && (!a || std::abs(a->price - b->price) < kEps);
}

double trigger_increment(double level) { return std::abs(level) < 1 ? 0.0001 : 0.01; }

bool on_trigger_grid(double level) {
    if (!valid_price(level)) return false;
    const double inc = trigger_increment(level);
    const double n = level / inc;
    return std::abs(n - std::round(n)) < 1e-6;  // 1e-6 of a tick: a cent level read back from a double is never further off
}

double snap_trigger(double level) {
    if (!std::isfinite(level)) return level;
    const double inc = trigger_increment(level);
    const int dec = inc < 0.001 ? 4 : 2;
    const double p = std::pow(10.0, dec);
    return std::round(std::round(level / inc) * inc * p) / p;
}

QString trigger_text(const PriceTrigger& t, int decimals) {
    const int grid = valid_price(t.price) && t.price < 1.0 ? 4 : 2;
    return QString("%1 %2 %3").arg(t.symbol.isEmpty() ? QObject::tr("the underlying") : t.symbol,
                                   t.at_or_above ? QString::fromUtf8("≥") : QString::fromUtf8("≤"),
                                   fmt::price(t.price, std::max(decimals, grid)));
}

QString trigger_method_name(TriggerMethod m) {
    return m == TriggerMethod::Midpoint ? QObject::tr("midpoint") : QObject::tr("last trade");
}

BracketRole bracket_role_from_key(const QString& key) {
    if (key == QLatin1String("entry")) return BracketRole::Entry;
    if (key == QLatin1String("take_profit")) return BracketRole::TakeProfit;
    if (key == QLatin1String("stop_loss")) return BracketRole::StopLoss;
    return BracketRole::None;
}

QString order_state_name(OrderState s) { return QString::fromLatin1(name_of(s).label); }

QString order_state_key(OrderState s) { return QString::fromLatin1(name_of(s).key); }

std::optional<OrderState> order_state_from_key(const QString& key) {
    for (const auto& n : kStateNames)
        if (key == QLatin1String(n.key)) return n.state;
    return std::nullopt;
}

bool order_state_terminal(OrderState s) {
    return s == OrderState::Filled || s == OrderState::Cancelled || s == OrderState::Rejected ||
           s == OrderState::Replaced;
}

namespace {
// How far a quote's time stamp may run ahead of this clock before it is taken for a future (not fresh) quote.
constexpr Millis kClockSkewMs = 1000;
}  // namespace

PriceCheck price_for(const MarketQuote& q, Side side, Strictness strictness, Millis now, Millis freshness_ms) {
    const bool buy = side == Side::Buy;
    const double exec = buy ? q.ask : q.bid;
    const Millis exec_time = buy ? q.ask_time : q.bid_time;
    if (strictness == Strictness::Estimate) {
        if (valid_price(exec)) return {exec, {}};
        if (valid_price(q.bid) && valid_price(q.ask) && q.ask >= q.bid) return {(q.bid + q.ask) / 2, {}};
        if (valid_price(q.last)) return {q.last, {}};
        return {std::nullopt, QObject::tr("No price to estimate from")};
    }
    const QString side_name = buy ? QObject::tr("ask") : QObject::tr("bid");
    if (!valid_price(exec)) return {std::nullopt, QObject::tr("No %1 to trade at").arg(side_name)};
    if (q.delayed) return {std::nullopt, QObject::tr("The quote is delayed")};
    if (!q.stream) return {std::nullopt, QObject::tr("The quote is a snapshot, not a real-time stream")};
    if (exec_time <= 0 || now - exec_time > freshness_ms)
        return {std::nullopt, QObject::tr("The %1 is older than %2 s").arg(side_name).arg(freshness_ms / 1000)};
    // The stamp is the broker's clock, not ours: a little ahead is skew, not a fresh quote from the future.
    if (exec_time > now + kClockSkewMs) return {std::nullopt, QObject::tr("The %1 is time-stamped in the future").arg(side_name)};
    if (valid_price(q.bid) && valid_price(q.ask) && q.bid > q.ask) return {std::nullopt, QObject::tr("The market is crossed (bid above ask)")};
    return {exec, {}};
}

QString op_problem(const OrderOp& op, quint64 current_generation, const QString& blocked, Millis now, Millis deadline,
                   const QString& late, bool conditional_exits) {
    if (op.kind != OrderOp::Cancel && op.request.trigger) {
        if (!conditional_exits) return QObject::tr("This broker can't hold an order that waits for another contract's price.");
        const PriceTrigger& t = *op.request.trigger;
        if (t.contract_ref.isEmpty() || !valid_price(t.price))
            return QObject::tr("The price this order waits for is incomplete: its contract or its level is missing.");
    }
    if (op.connection_generation != current_generation) return QObject::tr("The connection changed since the order was confirmed.");
    if (!blocked.isEmpty()) return blocked;
    if (deadline > 0 && now > deadline) return late;
    if (op.still_valid) return op.still_valid();
    return {};
}

QString fetch_error_text(FetchError e) {
    switch (e) {
    case FetchError::None: return {};
    case FetchError::Auth: return QObject::tr("The broker rejected the credentials. Check the keys in Settings → Brokers.");
    case FetchError::NotEntitled: return QObject::tr("Your data plan or subscription doesn't include this data.");
    case FetchError::UnknownSymbol: return QObject::tr("The data provider doesn't know this symbol.");
    case FetchError::Pacing: return QObject::tr("The data provider's request limit was reached; retrying shortly.");
    case FetchError::Disconnected: return QObject::tr("Not connected to the data provider.");
    case FetchError::NoData: return QObject::tr("No data in this range.");
    case FetchError::Unavailable: return QObject::tr("The data provider has no data for this range or interval.");
    case FetchError::Other: return QObject::tr("The data request failed.");
    }
    return {};
}

QString fetch_error_name(FetchError e) {
    switch (e) {
    case FetchError::None: return "none";
    case FetchError::Auth: return "auth";
    case FetchError::NotEntitled: return "not_entitled";
    case FetchError::UnknownSymbol: return "unknown_symbol";
    case FetchError::Pacing: return "pacing";
    case FetchError::Disconnected: return "disconnected";
    case FetchError::NoData: return "no_data";
    case FetchError::Unavailable: return "unavailable";
    case FetchError::Other: return "other";
    }
    return "other";
}

}  // namespace swa::market
