// SPDX-License-Identifier: Apache-2.0
// The one rule for an order's state (docs/RUNTIME_MODEL.md §2.1; decision 0021 D12, O4 to O6). OrderService applies it to
// what happens while the app runs, and the journal's replay to the same events after a restart, so both reach the same
// state. Nothing outside order_state.cpp assigns TrackedOrder::state or JournalOrder::state.
//
// OrderService decides what happened (which pending change an update answers, whether an error is about the order at all);
// this file decides what that makes of the state.
#pragma once

#include <optional>

#include <QString>

#include "market/broker.hpp"

namespace swa::orders {

struct TrackedOrder;
struct JournalOrder;

struct StateFold {
    market::OrderState state;
    bool from_error;  // the state is a Rejected that came only from an error
};

// How a state moves when a state event arrives (`source` as in order_event.source):
//  - A final state stays: a late status after Filled is kept in the log and changes nothing.
//  - Except a Rejected that only came from an error report (source "error"): the broker's own evidence that the order
//    is working or filled (any event that isn't an error), or cancelled (IB's 202, which arrives as an error), outranks
//    it. Any other error can be about something else.
//  - So does what the app decided after the error (a refused change undone, an acknowledged order set aside as Unknown).
//  - The broker's own Rejected clears the error flag, and no later error reopens it (O5).
//  - A "lookup" that found no order isn't the broker rejecting one: it may have been too early (Alpaca registering a
//    replacement just after). Its Rejected gives way to the broker's evidence as an error's does.
//  - Inactive-style statuses arrive as Unknown, which is not final, so working evidence after them applies freely.
StateFold fold_state(market::OrderState cur, bool cur_from_error, market::OrderState event, const QString& source);
// Working, PartiallyFilled or Filled: states that say the order exists at the broker.
bool is_working_evidence(market::OrderState s);
// Whether an event outranks a Rejected that only an error report said: IB's 202 (Cancelled) does, and so does broker
// evidence that the order exists (a working or filled state; pass event_is_error false for an execution). Other errors don't.
bool outranks_error_rejection(market::OrderState event, bool event_is_error);
// The state the fills alone give: Filled when they cover `quantity`, else PartiallyFilled; nullopt with none.
std::optional<market::OrderState> fill_state(double filled, double quantity);

struct Applied {
    bool moved{false};    // the state changed
    // The fills overruled an error's Rejected (O6): the event alone doesn't say the state, so the caller journals it.
    bool settled{false};
};

// ---- the running app
// A state event: a new order's Submitting, a broker's report, or what the app decided itself (source "local").
Applied apply(TrackedOrder& o, market::OrderState event, const QString& source);
// The order's fills changed: they move it forward, never back from a final state, and not while a change to it is pending.
// The caller journals the state when it moved (an order can be filled by its executions alone).
Applied apply_fills(TrackedOrder& o);
// The state an order read from the journal starts with: its final state, else Unknown until the broker reports it.
void apply_restore(TrackedOrder& o, const JournalOrder& j);

// ---- the journal's replay
void apply(JournalOrder& j, market::OrderState event, const QString& source);
// After an order's last event: fills under a Rejected that only an error said overrule it (O6). The running app journals
// what it made of them, so this is for rows from before it did, and for a stop between the two rows. `quantity`: the
// largest on record, so an order whose amend may not have landed isn't called Filled too early.
void apply_fills(JournalOrder& j, double quantity);

}  // namespace swa::orders
