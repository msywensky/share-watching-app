# 0017: Quick Trade on the option chain

Status: accepted (owner, 2026-12-15). The plan and its phases Q0 to Q4 are in
[`docs/quick-trade-plan.md`](../quick-trade-plan.md). The mockup is
[`docs/mockups/quicktrade-v2.png`](../mockups/quicktrade-v2.png) (source `quicktrade-v2.html`; the owner's sketch, a capture
with real market data, is kept outside the repo). TP / SL on the panel (a bracket) is proposed in
[0020](0020-quick-trade-tp-sl.md).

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

## Changes from the Q0 to Q2 code and safety reviews (2026-12-16)

- **A typed value is committed at the press.** The quantity and price boxes take typed text only on Enter or when they
  lose focus, and BUY and SELL take no focus on a click, so a press now commits the typed text first. Text a box
  can't take as it stands (it would revert) sends nothing, and the status line says so.
- **The followed price is the quote's at the press.** The panel's box can trail the quote by its 250 ms throttle, so
  the press first moves the box to the followed price of the quote now; that is the price confirmed and shown in the
  dialog. Refusing instead ("the price moved, press again") would refuse again and again in a fast market.
- **A delayed or snapshot quote is not live** for a followed price, like a stale one: IB stamps delayed data with the
  local clock, so its age can't show the delay. The same rule as for a live market order (`Strictness::Strict`).
- **A form deleted while its confirmation is open sends nothing.** The dialog is on the heap and watched; this was
  out of reach in the app (the chain window lives as long as the main window) but now cannot happen at all.
- **The chain tints the loaded contract only while the panel is on show.**
- **Q0 fixed a race the ticket had on `main`**: a Modify ticket set its contract without retiring a contract lookup
  still on its way, so a slow broker's answer for the instrument the ticket was opened on before could replace the
  Modify ticket's contract and tick ladder. `OrderFormCore::set_contract` and `reset_contract` retire it. Pinned by
  "a late contract answer for an earlier instrument never lands in a Modify ticket". This is the one behaviour
  change in Q0.

## Changes from the Q3 code and safety reviews (2026-12-16)

- **A warning is acknowledged for one side.** Both drafts can carry the same warning (the same order again within 5 s:
  a sell and a buy at the one price box's price), and one shared tick would have let a repeat sell through that the owner
  had acknowledged as a buy. The panel keeps acknowledgements per side, with "Buy again" and "Sell again" boxes.
- **The status line names the side** of an issue only one side has, while both sides are in play: a close skips the
  order limits, so the line could show a buy's limit refusal beside an enabled SELL. "Sell is off" ranks below the
  buy's notices.
- **"N in other sells"**: the count the sell rule holds back includes pending and Unknown sells and late fills, not only
  working orders; "working" sent the owner looking for orders that might not exist.
- **SELL follows the positions at once.** The panel subscribes to the broker's position list; a press on a SELL that has
  just gone out of date refreshes the panel and sends nothing.
- **Alpaca's position list carries the connection it was read on.** It was stamped when published, so a read sent before
  a reconnect and answered after it was taken as complete for the new connection, and could show fills from while the
  stream was down as still held, for one REST round trip. Writes wait for the reconcile and Alpaca refuses a
  `sell_to_close` above the position, but the "complete for this connection" rule now holds on Alpaca as on IB.
- **IB, outside orders:** without TWS's Master API client ID, a sell placed in TWS after connecting is netted only from
  the next Refresh or reconnect. The plan says so; the owner's paper check also places a sell in TWS.

## As built (Q1 to Q4, 2026-12-16)

- **Q1**: a new contract resets the type to Limit with the quantity; loading the same contract again changes only the
  price mode. The pointer over the chain holds the automatic re-centre as well as the scroll.
- **Q2**: an outcome that closed the dialog ("Nothing was transmitted") stays on the status line until the next change.
  A demo-broker reconnect takes its account off the login for a moment, so the panel drops the account choice, as the
  ticket does.
- **Q3**: the sell rule is `QuickTradePanel::sell_problem`; a sell is validated only once it allows it. With an
  unresolved Unknown sell, the order service also refuses any other sell of the contract until it is resolved.
- **Q4**: the chain's columns keep a readable width and the table scrolls sideways around Strike in a narrow window,
  with or without the panel. The panel is as wide as its widest row, usually the price row, so it follows the font
  and never cuts text off: the quantity and price boxes hold a price of 999.99 (an option's price; a quantity up to
  9999 fits too), and a longer price widens both while it is shown, since the price sent is the price shown. BUY and
  SELL share the row. In a short dock (the dock manager lets a dock shrink below its content) the panel scrolls
  instead of squeezing its rows. Tab goes through the fields in reading order, then BUY and SELL; the step buttons take
  no focus. The account box shows the masked account alone, beside the PAPER or LIVE badge; its list and tooltip keep
  the whole "DE•••001 · PAPER", so a choice among accounts still shows which are live. "Trading off" is on the status
  line and the item's tooltip (the header has no room for it). A warning's acknowledge box goes under the status line.
- **For the owner's paper check**: IB stamps an option's bid and ask times only when the price changes, so a quiet
  option that is still streaming reads "Quote N s old, not live" after 15 s and BUY and SELL are off while following
  (a typed price still sends). Whether a streaming line with no change counts as live is the owner's to decide.

## Consequences

- `OrderFormCore` (Q0) holds the instrument, its contract and lookup, the quote hold, the account-pick rule, the
  followed price (`followed_price`, `follow_problem`) and the send sequence. The ticket's tests pass unedited on it,
  and its screenshots are byte-identical to before.
- The chain's double-click test changes in Q1 (D1).
