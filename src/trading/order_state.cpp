// SPDX-License-Identifier: Apache-2.0
#include "trading/order_state.hpp"

#include "trading/journal.hpp"
#include "trading/order_service.hpp"

namespace swa::orders {

using market::OrderState;

namespace {

constexpr double kEps = 1e-9;

// O6: an error's Rejected never ends an order that has fills.
StateFold settle(const StateFold& f, double filled, double quantity) {
    if (f.state != OrderState::Rejected || !f.from_error) return f;
    const auto by_fills = fill_state(filled, quantity);
    return by_fills ? StateFold{*by_fills, false} : f;
}

Applied assign(TrackedOrder& o, const StateFold& f, bool settled) {
    const bool moved = f.state != o.state;
    o.state = f.state;
    o.final_from_error = f.from_error;
    return {moved, settled};
}

}  // namespace

bool is_working_evidence(OrderState s) {
    return s == OrderState::Working || s == OrderState::PartiallyFilled || s == OrderState::Filled;
}

bool outranks_error_rejection(OrderState event, bool event_is_error) {
    // IB's 202 ("Order Canceled") arrives as an error, but it is the broker's own word that the order ended.
    if (event == OrderState::Cancelled) return true;
    // Any other error can be about something else; broker evidence that the order exists is not an error.
    return !event_is_error && is_working_evidence(event);
}

StateFold fold_state(OrderState cur, bool cur_from_error, OrderState event, const QString& source) {
    const bool error = source == "error";
    const bool unsure = error || source == "lookup";  // its Rejected isn't the broker's own word
    if (!market::order_state_terminal(cur)) return {event, event == OrderState::Rejected && unsure};
    if (cur != OrderState::Rejected || !cur_from_error) return {cur, false};
    if (outranks_error_rejection(event, error)) return {event, false};
    // The app itself putting the order back to something live (a refused change undone, or an error on an acknowledged
    // order set aside as Unknown): what the app decided after the error stands over the error.
    if (source == "local" && !market::order_state_terminal(event)) return {event, false};
    // O5: the broker's own word that it rejected the order makes the error's Rejected final.
    return {cur, event != OrderState::Rejected || unsure};
}

std::optional<OrderState> fill_state(double filled, double quantity) {
    if (!(filled > 0)) return std::nullopt;
    return quantity > 0 && filled + kEps >= quantity ? OrderState::Filled : OrderState::PartiallyFilled;
}

Applied apply(TrackedOrder& o, OrderState event, const QString& source) {
    const StateFold folded = fold_state(o.state, o.final_from_error, event, source);
    const StateFold f = settle(folded, o.filled(), o.largest_quantity());
    return assign(o, f, f.state != folded.state);
}

Applied apply_fills(TrackedOrder& o) {
    const StateFold now{o.state, o.final_from_error};
    StateFold f = settle(now, o.filled(), o.largest_quantity());
    const bool settled = f.state != now.state;
    if (!settled && o.state != OrderState::PendingCancel && o.state != OrderState::PendingReplace)
        if (const auto by_fills = fill_state(o.filled(), o.largest_quantity())) f = fold_state(o.state, o.final_from_error, *by_fills, "execution");
    return assign(o, f, settled);
}

void apply_restore(TrackedOrder& o, const JournalOrder& j) {
    const OrderState st = j.state.value_or(OrderState::Submitting);
    const bool final_state = market::order_state_terminal(st);
    // Not proven filled, cancelled or rejected: Unknown until the broker's reconciliation says otherwise.
    o.state = final_state ? st : OrderState::Unknown;
    o.final_from_error = final_state && j.state_from_error;
}

void apply(JournalOrder& j, OrderState event, const QString& source) {
    const StateFold f = fold_state(j.state.value_or(OrderState::Submitting), j.state_from_error, event, source);
    j.state = f.state;
    j.state_from_error = f.from_error;
}

void apply_fills(JournalOrder& j, double quantity) {
    if (!j.state) return;
    const StateFold f = settle({*j.state, j.state_from_error}, j.filled, quantity);
    j.state = f.state;
    j.state_from_error = f.from_error;
}

}  // namespace swa::orders
