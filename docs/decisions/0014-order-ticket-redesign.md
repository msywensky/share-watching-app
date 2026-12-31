# 0014: The order ticket redesign

Status: accepted (owner's approved mockup; amends plan Phase 8 item 5 where stated below).

## Context

The Phase 8 ticket listed every check on screen (refusals, warnings with an acknowledge box, notices, and the checks that
passed), with a per-field age on the quote and a plain form layout. The owner reviewed a mockup of a calmer ticket and
approved it with the decisions below. Behaviour does not change: `OrderService::validate()` is still the only validator,
the ticket revalidates on every field change and shows what comes back, and the confirmation still binds the exact order
for 30 s.

## Decisions (owner)

- **The checks are not listed on screen.** The ticket has one status line. Highest priority first: an outcome of an
  action that failed (a contract that can't be traded here, the router's refusal) or is under way (finding the
  contract); then a warning from validate (today only the duplicate guard) with its acknowledge box, which outranks the
  Ok and Info outcomes (sent, not sent, confirmation expired); then those outcomes; then the trading
  state read from the issues validate returned ("Trading enabled for paper account", "... for LIVE account", "Trading not
  enabled for this account" as a link to Settings → Trading, "Choose an account" when the account was lost). Outcomes
  clear on the next field change or reopen; the contract message stays while it applies.
- **A tooltip on the action button says why.** Disabled: the refusal texts and any warning not yet acknowledged.
  Enabled: the notices (through the market, spread, delayed quote, positions loading). The ticket shows no refusal,
  notice or pass anywhere else. `OrderTicket::issues()` stays as the test accessor.
- **The confirmation repeats two notices as amber caution lines** (owner decision, after the review): a limit more
  than 5% through the market (`price.through`) and a wide option spread (`spread` with `Issue::highlight`, over 10% of
  the mid). They come from the checks `OrderService::confirm()` runs when Submit is pressed, so they match the order
  being confirmed, and they never block (`ConfirmDetails::cautions`).
- **The duplicate acknowledgement lives in the status line** as a "Send again" box. It is the same acknowledgement as
  before: `ack_box(code)` returns it and the reconciliation by code keeps the box (and a click on it) alive across
  revalidations.
- **Quote age only.** The header shows the last price large with "Last · age". The BID | MID | ASK card is display only.
  A quote older than the order service's display freshness (`OrderService::freshness_ms()`, the setting behind "Live
  marks no older than") gets a tooltip ("Quote is 50 h old (snapshot), not live") and an amber age. No new threshold.
- **Bid / Mid / Ask sit beside the limit field**, in one framed field with its own up/down arrows (they call
  `LadderSpinBox::stepBy`, so the tick ladder still applies). The whole field is disabled for Market orders.
- **Configurable quantity buttons** under Quantity: four positive whole numbers for shares and four for options,
  in Settings → Trading ("Quantity buttons, shares" / "options"; stored as `trading_qty_buttons_shares` and
  `trading_qty_buttons_options`; defaults 1, 5, 10, 100 and 1, 2, 5, 10). Invalid input is refused on save and the field
  goes back to the stored value. A button above the limits only sets the quantity; validation still refuses it. The
  ticket reads the values on open and again when its window is activated (so after Settings is saved).
- **Buy… / Sell… / Modify…** replace "Submit…" and "Amend…". "Modify" is the owner's word everywhere: the window title
  "Modify order", the confirmation "Confirm the modification" with a "Modify order" button, and the status text
  "Modification sent". The action button is filled in the side's colour; the Buy/Sell control is a segmented control.
- **The confirmation takes the same look**: a header strip (PAPER blue, LIVE red) with the masked account and broker,
  a large "BUY 2 AAPL" line coloured by side, key-value rows (Order, Est. notional, Quote now), the countdown, and Cancel
  (the default, so Enter never places an order) beside the side-coloured action button. Every safety behaviour is kept.
- The ticket has a 2 px window border (PAPER blue, LIVE red, neutral without an account) and builds its stylesheet from
  the palette plus a few semantic colours per theme (buy, sell, warning, ok); the PAPER and LIVE colours are the same in
  both themes. Fonts follow the user's UI font; prices use tabular figures.

## Deviations from plan Phase 8 item 5

1. **No per-field ages** on bid, ask and last: only the last price's age is shown.
2. **The checks are not listed**, and passed checks are not shown in green. What the plan called "lists the refusals,
   warnings (with an acknowledge box) and notices" is now the status line plus the tooltip above.
3. **The limit refusal no longer links to Settings → Trading.** It only appears in the tooltip, which can't hold a link.
   The one remaining link is the status line's "Trading not enabled for this account".
4. Preview's "estimated cost" moved out of the Preview line into the notional card above it (Est. Notional); the Preview
   line carries the commission, the margin change, the equity with loan and the broker's warning.

5. **Superseded in the plan's Phase 8 text** (each place carries a note pointing here): the highlighted option-spread
   notice (on the ticket it is a plain line in the Submit tooltip; the highlight now shows as a caution line in the
   confirmation instead), "the ticket links to the setting" for the limits, and the on-screen issue list with the
   green passed checks.

## Review fixes (same change)

- **The account a ticket acts for.** When modifying, the order's own broker and account are used everywhere (status line,
  badge, border, position, router, capabilities, contract lookup), never what the combo shows. If that account isn't on a
  login, the combo holds it as its own disabled entry "(not connected)". A new ticket opened for an account that isn't
  listed (Portfolio's "Close position…" on a reconnecting account) opens on no account ("Choose an account"), not on the
  first enabled one, which could have been LIVE. Only a request that names no account starts on the first enabled one.
- **The header never cuts a name with "…".** It shrinks the font (not below the widget's base size), then wraps.
- A warning outranks an Ok or Info outcome in the status line, so "Send again" is visible right after "Order sent".
  Errors still come first. Only `account.off` reads "Trading not enabled for this account" (with the link); any other
  refusal shows its own text.
- A quote is stale (amber, "not live") by its newest bid, ask or trade time; if only the last trade is old, the tooltip
  says "Last trade was N h ago".
- The limit box keeps 4 decimals for a sub-cent tier but shows the precision of the tier at that price, adding digits
  when the value needs them, so the display never hides the value.
- Orders panel: "Amend…" is "Modify…".

## Small implementation notes

- `OrderService::freshness_ms()` is a const getter added for the ticket (nothing else in `swa_trading` changed).
- When validate stops before the `account.on` pass without an account refusal (a modification of an order that can't be
  changed any more), the status line shows validate's first refusal text instead of "Trading not enabled", which would
  be untrue there.
- The account combo's drop-down entries keep the masked account, PAPER/LIVE and "(trading off)"; the broker's name is in
  each entry's tooltip.

## Amendment (2026-12-14): following Bid/Mid/Ask, and filling Quantity from the position

Owner's request.

- **Bid, Mid and Ask are toggles**, at most one on. While one is on, the limit price follows that side of the quote (the
  mid still rounds to the passive side). Typing in the price, its arrows, keys or wheel, or any other change of the
  value turns it off; so does opening the ticket. A followed change clears the preview (it was for another price) but
  keeps what the last send said. The confirmation still shows, and sends, the exact price it was opened with.
- **The position pill is a button** when the position isn't zero: it sets Quantity to the size of the position, rounded
  down to what the box takes. It changes neither side nor price. It is off in a Modify ticket, whose quantity is the
  order's new total. The pill now also updates when a fill arrives.

## Amendment (2026-12-24): Stop and Stop limit

Owner's request. The order path has taken both types since B1 (0018); the ticket now places and modifies them, for stocks
and options. Quick Trade's single orders stay Limit and Market. Orders stay Day only.

- **A stop has its own field.** Stop Price shows above Limit Price for the two stop types only and starts empty: the owner
  chooses the trigger. One shared box would let a price change its meaning with the type.
- **A type change never carries a price over.** A stop-limit's limit and a limit order's limit are kept apart, and each
  comes back with its type: a sell stop-limit's limit is below the market, where a limit order would sell at once. A new
  ticket starts as a limit order without a stop, whatever the last one was.
- **A stop-limit's limit starts past its stop** by the saved ticks (`bracket_stop_limit_ticks`, now labelled "Stop-limit's
  limit starts at") and follows the stop and the side until the owner changes it. When the ticks reach zero or less, the
  limit stays empty. Bid, Mid and Ask are for limit orders only.
- **The confirmation** values a stop at its stop, as the size limit does, and says what a stop can do: fill past its price,
  or not at all for a stop-limit. It repeats the notice that there was no quote to check the stop against.
- **Modify** takes a single stop or stop-limit, from the Orders window too. Neither price moves the other. A bracket's stop
  is still moved on the chart only (B7).
- **A stop-limit the market has reached** is a working limit order, and a new stop wouldn't make it wait. The order service
  refuses a changed stop once the market is at or past the old one (`amend.triggered`, for the chart's drag too); the limit
  and the quantity can still change. A market that touched the stop and came back isn't visible to the app, so the
  confirmation says it.
- **A Modify ticket follows its order.** A price or quantity changed elsewhere is taken into the ticket unless the owner
  has changed that field, so a later send can't undo it.
- **When the account leaves the login** the type stays as chosen, so a stop never turns into a limit order meanwhile.

## Amendment (2026-12-28): picking the option in the ticket

Owner's request: buy calls and puts from the chart's menu, on the full ticket, with a list of the strikes around the price.

- **The chart's menu** has "Buy SYMBOL call…" and "Buy SYMBOL put…" for a stock or an ETF with an option chain. The ticket
  starts on Buy, in the account whose orders the chart shows, on the first expiry after today (as the bracket ticket does)
  and the nearest strike out of the money: above the price for a call, below it for a put, never the price's own strike.
- **Expiry and Strike lists** show on every new option order, wherever it was opened. Strike lists five below the stock's
  price and five at or above it (as the bracket ticket does), and the chosen one. The lists follow the price; the contract
  doesn't: only the owner's pick changes it. A new expiry keeps the strike, or takes the nearest listed. Modify has no lists.
- **No contract, no order.** Until a contract is chosen (the chain is loading or failed, or there is no price to choose by)
  the ticket has no instrument at all. It never holds the stock, or the last contract, meanwhile.
- **Another contract is another order.** The limit, the stop, the acknowledgements and the preview are cleared; the side,
  the quantity, the type and a followed Bid, Mid or Ask stay. The limit starts at the ask (a sell's at the bid). A quote kept
  from an earlier look at the contract is replaced by the next to come, once, unless the owner set a price.

## Amendment (2026-12-30): call or put in the ticket

Owner's request: a **Call / Put** list between Expiry and Strike, wherever those show.

- Picking the other one keeps the expiry and the strike, or takes the nearest strike listed. While no contract was chosen yet,
  it takes the nearest strike out of the money, as the chart's menu does.
- It is another contract, so the rules above hold: the prices, the acknowledgements and the preview start again, the side, the
  quantity and the type stay, and nothing can be sent until the new contract is there.
