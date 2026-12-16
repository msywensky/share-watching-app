# 0017: Quick Trade on the option chain

Status: accepted (owner, 2026-12-15). The plan and its phases Q0 to Q4 are in
[`docs/quick-trade-plan.md`](../quick-trade-plan.md). The mockup is
[`docs/mockups/quicktrade-v2.png`](../mockups/quicktrade-v2.png) (source `quicktrade-v2.html`; the owner's sketch, a capture
with real market data, is kept outside the repo).

## Context

The Option Chain window opens the floating Order Ticket from a right-click or a double-click on Bid or Ask. The owner
asked for a trade form docked beside the chain: a click on a call or a put loads it, and Buy or Sell goes through the
existing confirmation and order path. Nothing in the order service, the journal, the broker adapters or the stores
changes. The panel is a second face over the ticket's own logic, which Q0 moves into `ui::OrderFormCore`.

## Decisions (owner, 2026-12-15)

- **Q-A, Quick Trade only sells what is held.** Sell is for a long position, less the working, pending and Unknown
  sells against it (`OrderService::available_to_close`). No naked shorts, covered calls or cash-secured puts from the
  panel. The full ticket is unchanged: it still allows them with the uncovered-short warning (0013, A4).
- **Loading.** A click on a Bid cell loads the contract following the bid, on an Ask cell following the ask, on any
  other cell of that side following the mid. The Strike column loads nothing. The form is bound to the contract, not the
  row: re-centring or another expiry never changes what is loaded.
- **Price mode.** One drop-down: Ask, Mid, Bid. `↑` marks the item being followed. Choosing it again, or changing the
  price by hand, turns following off.
- **Account.** In the panel header: a PAPER or LIVE badge and the masked account, with a drop-down. LIVE adds a red top
  edge.
- **Buttons** are plain `BUY` and `SELL`. **A new contract** resets the quantity to 1, the price mode and the
  acknowledged warnings. **Every order** goes through the confirmation dialog (for now).
- **D1, double-click.** Removed from the chain. A single click on Bid or Ask loads the panel; the full ticket stays on
  the right-click menu.
- **D2, a new underlying clears the form.** A linked chart switching the chain from TSLA to AAPL clears a loaded TSLA
  contract. Expiry, strike-count and re-centre changes keep it.
- **D3, the mid rounds to the nearest tick** (a tie rounds down) for either side, and the price sent is exactly the
  price shown when the button was pressed. The ticket keeps its passive-side rounding: its side is chosen first.

## Review changes (second review, 2026-12-15)

- **The order is frozen at the press.** The panel builds one draft when BUY or SELL is pressed; `confirm` binds it and
  `submit` sends that same `Confirmation`. The panel keeps following the quote while the dialog is open, without
  touching the order. If the panel's account or contract changes while the dialog is open, the dialog closes and
  nothing is sent.
- **Sell fails closed across a reconnect.** A position list counts only if it is complete for the router's current
  connection generation (`OrderService::positions_complete`, already so). The sell must be pinned as a Close by
  `confirm`; `submit` refuses it if that would change.
- **A loaded contract follows only its own quote**, through the form's own hold, and shows its own expiry. While
  following, a stale, one-sided, crossed or missing price turns BUY and SELL off with the reason. A typed price lifts
  that rule.
- **Keyboard and accidental sends** are settled in Q2, before BUY is enabled.

## Consequences

- `OrderFormCore` (Q0) holds the instrument, its contract and lookup, the quote hold, the account-pick rule, the
  followed price (`followed_price`, `follow_problem`) and the send sequence. The ticket's tests pass unedited on it,
  and its screenshots are byte-identical to before.
- The chain's double-click test changes in Q1 (D1).
