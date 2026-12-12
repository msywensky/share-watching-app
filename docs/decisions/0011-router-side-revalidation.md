# 0011: Revalidate a live order at the router's write

Status: accepted (Phase 8 follow-up, PR #31; plan in `docs/trading-cleanup-plan.md`).

## Context

An order is validated once, in `OrderService::submit()`, and then journaled. The router sends it later: after the
journal commit, while IB resolves the contract, while the op waits for the feed thread or the rate limit. During that
wait the account, a position, the order it changes, or a market quote can change, so an order that was valid at
confirmation can be unsafe at the write. Re-running the full `validate_order()` at the write is not possible: the
write happens on the IB feed thread, and the rules read the order service's state, which only the GUI thread may touch.

## Decision

- Each `market::OrderOp` carries `still_valid`, a `std::function<QString()>` that returns "" when the op may still
  be written and the reason when it may not.
- The service sets it at hand-off. It captures a copy of the market quote (market orders on a live account only), the
  clock, and the current value of a shared atomic **epoch**. The callback refuses the op when the epoch has moved, or
  when the quote copy is no longer fresh under the strict rule.
- The epoch moves on every change an order's validity can depend on: any order state change (`changed()`), a change of
  holdings in a position list (quantities, completeness or the connection generation; marks and as-of times do not
  count), an account being switched on or off, and the live sign-off.
- Routers call the check at the write and again when the op leaves a queue (IB's rate limit). `DemoBroker` calls it
  where it would transmit. It runs on the router's thread, so it may read only what was copied and the atomic epoch,
  never the order service's state.
- Cancels are never checked: they reduce risk, and a cancel must go out whatever changed.

## What is not checked at the write

- Limit notional and the per-order limits are not recomputed. Only a market order's quote freshness is.
- The `OrderService` re-run of `validate_order()` at the journal commit is not added: `submit()` is synchronous, so no
  event can change state between validation and the commit.

## Consequences

- The check is conservative. Any unrelated order change during the wait refuses the op, and the user is asked to
  confirm again. On an account with a busy order book this can refuse more than strictly necessary; that is the
  accepted cost.
- A refused op is answered through the normal "not transmitted" path, so the order does not stay Submitting.
- Each router must call the check at its write point. The shared helper planned in Phase 3e of the plan keeps the
  checks in one place.
