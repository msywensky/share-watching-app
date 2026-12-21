# Plan: Quick Trade panel on the option chain

Status: **Accepted by the owner, 2026-12-15** (decision 0017); progress per phase is in `STATUS.md`. Written 2026-12-15, checked against `main` at `915e1e9`.
Revised the same day after a second review: the order is frozen at confirmation, Sell fails closed across a reconnect, a
kept contract follows only its own quote, and the keyboard tests move to Q2.
Mockup: [`mockups/quicktrade-v2.png`](mockups/quicktrade-v2.png) (source `mockups/quicktrade-v2.html`; the owner's original
sketch, a capture with real market data, is kept outside the repo). Phases are numbered **Q0 to Q4**. Decisions go in
`docs/decisions/0017-quick-trade.md`. When a phase starts, `STATUS.md` changes in the same change.

## What it is

A trade form docked to the right of the Option Chain window. Clicking a call or a put loads that contract into the form.
Buy or Sell opens the existing confirmation dialog, and the order goes through the existing order path.

## Decided

| | |
|---|---|
| Loading | A click on a **Bid** cell loads the contract following the bid, on an **Ask** cell following the ask, on any other cell of that side following the mid. The **Strike** column loads nothing. |
| Price mode | One dropdown: Ask / Mid / Bid. `↑` means the price is following the quote. Choosing the active item again, or changing the price by hand, turns following off and the arrow goes away. |
| Account | In the panel header: PAPER or LIVE badge, masked account number, dropdown. LIVE also gets a red top edge. |
| Contract | `TSLA 347.5 CALL` and its expiry (`16 Dec 2026`), with CALL in teal and PUT in red. The expiry is always shown and is highlighted when the chain is showing a different one. |
| Buttons | Plain `BUY` and `SELL`. |
| Selling | Quick Trade **only sells what is held**: a long position, less working sell orders. No naked shorts, covered calls or cash-secured puts from this panel. The full order ticket is unchanged. |
| New contract | Loading a different contract resets quantity to 1, resets the price mode and clears acknowledged warnings. |
| Selection | The form is bound to a contract, not a row. Re-centring or changing expiry never changes what is in the form. |
| Sending | Every order goes through the confirmation dialog (for now). What is sent is frozen when the button is pressed: see "Freezing the order". |
| Feedback | One status line under the buttons: why a button is off, warnings (with their acknowledge box), "Order sent". |

## Open questions for review

Each has a recommendation. Say nothing and the recommendation is what gets built.

**D1. What happens to double-click?** Today, double-clicking a Bid opens the order ticket to *sell* and double-clicking an
Ask opens it to *buy* (`src/ui/option_chain.cpp:356`). With Quick Trade, a single click on those same cells loads the panel,
so a double-click would load the panel *and* pop the floating ticket on top of it.
*Recommendation: remove the double-click. The full ticket stays on the right-click menu.*

**D2. What happens to the form when the chain changes symbol?** A linked chart can switch the chain from TSLA to AAPL while a
TSLA call is loaded. Keeping it means a form that can send a TSLA order while sitting next to an AAPL chain.
*Recommendation: clear the form when the underlying changes. Keep it on expiry, strike-count and re-centre changes.*

**D3. Which way does Mid round?** The ticket rounds the mid to the tick on the passive side: down for a buy, up for a sell.
It can, because the side is chosen first. Quick Trade doesn't know the side until a button is pressed. With 18.80 / 19.85 the
mid is 19.325, between 19.30 and 19.35.
*Recommendation: show the nearest tick (a tie rounds down) and send exactly the price shown, for either side. The
alternative, re-rounding when the button is pressed, means the confirmation shows a price that was never on the panel.*

## What already exists

| Need | Already in the code |
|---|---|
| Validation, refusals, warnings | `orders::OrderService::validate` |
| Bound, expiring confirmation; re-check at send; journal before dispatch | `OrderService::confirm` / `submit`, `OrderConfirmDialog`. The `Confirmation` holds the draft, and `submit` sends that draft. It re-validates without repricing, and refuses on a changed payload hash, connection generation, account or paper flag, or open/close effect. |
| Held quantity | `OrderService::position`: empty until `positions_complete`, which needs a complete list carrying the router's **current** connection generation (and a connected status where the router's status gates trading). A list from before a reconnect never counts. |
| Held less working sells | `OrderService::available_to_close`: also nets pending and Unknown closing orders, and fills newer than the position list |
| Sell pinned as a close | `confirm` pins `position_effect` (Close only against a complete opposite position that it fits in); `submit` refuses if it would be decided differently at send |
| Last look at the router | `transmit_check`: the op is refused if any order, position or account switch changed after `submit` handed it over |
| Follow bid / mid / ask, tick ladder, contract resolution, quote hold | Inside `OrderTicket` today, mixed in with its widgets. Q0 pulls it out. |
| Accounts, paper/live | `OrderService::accounts`, `paper_of` |

No change to `OrderService`, the order journal, any broker adapter or any SQLite schema is planned. If a phase turns out to
need one, it stops and comes back for review.

## Freezing the order

When BUY or SELL is pressed, the panel builds **one** draft: account, contract, side, quantity, order type and limit price,
the price being the one on the panel at that moment (D3). `confirm` binds it, the dialog shows it, and `submit` is given that
same `Confirmation`. The panel never rebuilds a draft after the dialog. Nothing reprices it: `submit` re-validates the frozen
draft as it stands.

While the dialog is open the panel keeps following the quote, so its price can move. That has no effect on the frozen order.
If the panel's account or contract changes while the dialog is open, the panel closes the dialog and nothing is transmitted.
Because the dialog is modal, the owner can't click the chain meanwhile, so the changes come from elsewhere: a linked chart
switching the underlying (D2), or the account lost at logout. The panel checks again
after the dialog returns, as a backstop. A reconnect in that window is refused by `submit` (connection generation).

The shared sequence in Q0 keeps this as one rule for both forms. The ticket already submits the `Confirmation` it confirmed.

## What a loaded contract follows

The panel holds its **own** quote for the loaded contract, as the ticket does: a `QuoteService` hold and its own snapshot
subscription. It doesn't depend on the chain still showing that row. After an expiry or strike-count change, the form keeps
following only its own contract's quote. Its expiry stays on screen and is highlighted when the chain is showing another.

While following, the followed price must be live: Bid needs a bid, Ask an ask, Mid both. Each must be positive, the quote
not crossed, and newer than the display freshness (`OrderService::freshness_ms`, 15 s). Otherwise the price field keeps the
last value, greyed out, and BUY and SELL are off with the reason on the status line ("No ask", "Quote 42 s old, not live").
A stale followed price is never sent. Typing a price turns following off and lifts this rule, but the quote's age is still
shown. The full ticket keeps its current behaviour.

## The sell rule

Sell is enabled only when all of these hold, for the panel's account and contract:

1. The broker's position list is complete **for the current connection** (`positions_complete`). After a reconnect, Sell
   stays off ("Positions loading") until the broker sends a complete list for the new connection. The list from before
   the reconnect, though still the hub's last value, never counts.
2. The position is **long**. (`available_to_close` works on the absolute position, so a short position would otherwise
   look like something to sell.)
3. `0 < quantity <= available_to_close`, rounded down to whole contracts. That already nets working, pending and
   unresolved Unknown sells, and sell fills received after the position list.
4. `validate` has no blocking issue for the sell draft.
5. `confirm` pins the sell as a **Close**. If it pins Open, the panel refuses before showing the dialog. Once confirmed,
   `submit` refuses the order if it would no longer be a close.

Conditions 1 to 3 are checked three times: to enable the button, when it is pressed, and again after the confirmation dialog
closes, immediately before `submit`. A sell can go in from the full ticket or from TWS while the dialog is open. If the last
check fails, nothing is transmitted and the status line says why. Condition 5 is the service's own backstop. It holds
even if the panel's checks were wrong.

What this cannot catch: an order placed elsewhere that the broker hasn't reported to the app yet. On IB, a sell placed
in TWS or by another API client after the app connected is reported only if TWS's Master API client ID is set;
otherwise it is seen at the next Refresh or reconnect (the open orders are read at reconcile). IB has no open or close
intent, so such a second sell can open a short wherever the account's permissions allow it.

## Phases

Each phase is one PR, leaves `main` working, and passes `ctest -LE perf`.

### Q0. Split the order form logic out of `OrderTicket`

A refactor with no visible change. Move what both forms need into a shared, widget-independent class: instrument and account,
contract resolution and tick ladder, quote hold, price following, and the validate → confirm → dialog → submit sequence.
`OrderTicket` becomes its first user.

The sequence takes the draft once, when the button is pressed, and submits the `Confirmation` it got for it ("Freezing the
order"). A new test pins that: the ticket's price moves while the dialog is open, and the router still gets the confirmed price.

Done when: the existing `trading_ui` tests pass **without being edited**, the new test passes, and a demo screenshot of the
ticket is unchanged.

This is first, and alone, because it moves live order code. It should be reviewable as "nothing changed".

### Q1. The panel, without trading

- Collapsible panel on the right of `OptionChainPanel`, per the mockup, in both themes. Open/closed is saved with the window.
  Hidden when trading isn't available.
- Click-to-load by cell, highlight of the loaded contract, price dropdown with follow, account header, quantity, Limit/Market,
  estimated cost, held.
- The panel's own quote hold for the loaded contract, its expiry on screen, and the live-price rule's display: greyed price
  and the reason ("What a loaded contract follows").
- D1 and D2.
- The chain stops auto-scrolling to the centre strike while the pointer is over the table. It re-centres on every
  `rows_changed` today, so a row can move between aiming and clicking.
- BUY and SELL are present and disabled.

As built: a new contract also resets the order type to Limit; a click on the loaded contract again changes only the price
mode (a double-click must not reset the quantity). The pointer over the table also holds the chain service's automatic
re-centre (`OptionChainService::hold_recentre`), not only the scroll: a re-centre replaces the rows under the pointer. The
Centre button, a new expiry and a new strike count are never held. The existing double-click test now checks that a
double-click opens nothing.

Tests: each cell type loads the right contract and mode; strike loads nothing; arrow clears on re-select and on manual edit;
a new contract resets; re-centre and expiry change don't alter the form; underlying change clears it. After an expiry change, the
panel still shows the loaded contract's expiry, highlighted, and its price follows that contract's quote, not a row the chain
now shows. A followed quote that goes stale, one-sided or crossed greys the price and gives the reason.

### Q2. Buy

- BUY wired through the shared sequence from Q0, with the order frozen at the press.
- The live-price rule blocks BUY while following a stale or missing price.
- Status line: refusals, warnings with their acknowledge box, sent, dispatch failures.
- Quantity drops to 0 after a send, as in the ticket.
- Account lost (logged out) clears the choice and disables both buttons. It never falls through to another account.
- Keyboard and accidental sends, settled **before BUY is enabled**: BUY and SELL are never default or auto-default buttons
  and have no shortcut. Enter or Return in any panel field or in the chain table places nothing. The confirmation dialog's
  default stays Cancel. The mouse wheel changes quantity or price only in a field that has focus. A double-click on a chain
  cell only loads (D1).

As built: a reconnect of the demo broker takes its account off the login for a moment, so the panel drops the account
choice (as the ticket does) and closes the dialog; `submit`'s own refusal of a new connection is tested with a router
whose generation moves while the account stays. An outcome that closed the dialog ("Nothing was transmitted") outranks
"Choose an account" on the status line until the next change. The wheel and keyboard rule: quantity, price, account and
price mode take focus by click or Tab only (`Qt::StrongFocus`), the wheel is ignored while they don't have it, and BUY
and SELL take focus by Tab only, so a click leaves none on them. After the code and safety reviews (decision 0017,
"Changes from the Q0 to Q2 code and safety reviews"): the press commits typed text and takes the followed price of the
quote now; a delayed or snapshot quote isn't live; the "while the dialog is open" tests make their change inside the
dialog's event loop.

Tests: against the demo broker and fakes:
- What reaches the router equals what the panel showed at the press.
- The quote moves while the dialog is open: the router gets the confirmed price, not the panel's new one.
- The underlying changes, or the account is lost, while the dialog is open: the dialog closes, nothing is transmitted.
- A reconnect while the dialog is open: nothing is transmitted.
- Following a stale, one-sided or missing quote: BUY off with the reason. The quote comes back: BUY on. A typed price: BUY on.
- Trading switched off; limit exceeded; warning not acknowledged; cancel and expiry of the dialog: nothing transmitted.
- Keyboard: Enter or Return in the quantity, price and account fields and in the chain table, with every button state:
  nothing reaches the router. Wheel over an unfocused quantity field: unchanged. Double-click on Bid and Ask cells: no
  dialog, no order.

Review: `code-reviewer` and `trading-safety-reviewer`.

### Q3. Sell

- SELL wired with the sell rule above, including the status line texts from the mockup.

Tests, one per row, each asserting on what reached the router:

| Case | Result |
|---|---|
| Held 5, sell 5 | sent |
| Held 5, sell 6 | disabled |
| Held 5, 2 in working sells, sell 4 | disabled, "3 available" |
| Held 0 | disabled |
| Short 3 | disabled |
| Positions not loaded | disabled |
| Held 5, a working sell for 5 arrives while the confirm dialog is open | nothing transmitted |
| Position closed elsewhere while the confirm dialog is open | nothing transmitted |
| Held 5, a sell for 2 sent and not yet acknowledged (pending), sell 4 | disabled, "3 available" |
| Held 5, an unresolved Unknown sell for 2, sell 4 | disabled, "3 available" |
| Held 5, a sell fill for 2 received after the position list's time, sell 4 | disabled, "3 available" |
| Reconnect: the old complete list is still the hub's last value | disabled, "Positions loading" |
| Reconnect, then a complete list for the new connection | enabled again |
| Reconnect while the confirm dialog is open | nothing transmitted |
| Confirmed as a close; a position or order changes after `submit` hands the op to the router | refused at the router's last look |

As built: the sell rule is `QuickTradePanel::sell_problem`, checked to enable SELL, at the press and in the last check
after the dialog; a sell is validated only once the rule allows it, so the uncovered-short warnings never appear. A
sell confirmed as anything but a Close is refused before the dialog. Two rows behave as the order service already
does: with an unresolved Unknown sell for 2, a sell of 3 is refused too ("an earlier sell order … is Unknown"), and a
pending sell counts with the others in "N in other sells". The "complete list for the new connection"
row checks SELL comes back on and sends nothing (the test's router moves its generation without the demo broker).

The rows from "pending" down run at the router level: `OrderService` over the demo broker (with its faults: held, delayed
and unacknowledged dispatches) and, for a reconnect, a wrapping router whose connection generation the test moves; position
publishes are driven by the test, so the result is the service's and not just the panel's. If any of them shows the service can't tell a fresh position list from an old one, the phase stops and comes back
for review.

Review: `code-reviewer` and `trading-safety-reviewer`. Their changes (2026-12-16; decision 0017):

- A warning is acknowledged for one side: "Buy again" and "Sell again" are separate boxes, so a tick for the buy never
  lets the same sell through.
- While both sides are in play (the sell rule allows a sell), an issue only one side has is named on the status line
  ("Buy: …"): a close skips the order limits, so a buy can be over one while SELL is on. "Sell is off" ranks below the
  notices (a wide spread, a limit through the market), which are the buy's; SELL's tooltip says it too.
- "N in other sells", not "in working sell orders": the count is everything `available_to_close` holds back (working,
  pending and Unknown sells, and sells filled after the position list).
- SELL and the held line follow the broker's position list at once (the panel subscribes to it), not on the next
  second; a press on a SELL that has just become out of date sends nothing and turns it off.
- A Market order's estimated value for a held contract is at the bid.
- Alpaca stamps a position list with the connection its read was sent on, not the one current when it lands: a read that
  straddles a reconnect reads as the old connection's list, which the service doesn't trust, and is read again.
- Tests: the dialog-open cases check the exact refusal (the panel's last check, or the service's "connection changed"
  when a reconnect and the new connection's complete list both arrive while the dialog is open); presses of a disabled
  button were dropped (Qt ignores them) for a press of a SELL that is still on but out of date; every row checks what
  reached the router.

### Q4. Polish and the owner's check

- Narrow window behaviour, tab order, font scaling. (Enter and accidental sends are Q2's, before BUY is enabled.)
  As built: in a narrow window the chain's columns keep a readable width and the table scrolls sideways around Strike,
  instead of squeezing every column; the panel is as wide as its widest row (the quantity and price boxes hold 999.99,
  wider only for a longer price), which grows with the font, and scrolls in a dock shorter than itself. Tab: account,
  quantity, price, price mode, Limit, Market, BUY, SELL.
- Docs: decision 0017, `RUNTIME_MODEL.md` (the panel's state and its owner), `requirements-traceability.md`,
  `USER_JOURNEYS.md`, `STATUS.md`.
- **Owner's check on a paper account**: buy 1 from the ask, sell it at the mid, leave a working sell and confirm it reduces
  what Quick Trade will sell (once placed from the app, once placed in TWS: without TWS's Master API client ID the
  second shows only after a Refresh), change symbol with a contract loaded, change expiry with a contract loaded (it keeps its own
  expiry and price), restart TWS or Gateway while holding the contract (Sell goes off, then comes back once positions load).

## Not in this plan

- One-click sending without the confirmation dialog, including for paper.
- Keeping the quantity between contracts.
- Covered calls, cash-secured puts or any sell to open from this panel.
- Multi-leg orders, time in force other than DAY, the broker's margin and commission preview. *A bracket bought from the
  panel (TP / SL) is planned in [`quick-trade-tpsl-plan.md`](quick-trade-tpsl-plan.md), decision 0020.*
- Modifying or cancelling orders from the panel. That stays in the Orders panel.
