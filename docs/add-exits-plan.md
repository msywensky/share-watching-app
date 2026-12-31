# Plan: Add exits to a position already held

Status: **accepted (owner, 2026-12-30).** Questions answered 2026-12-29; revised the same day after a review
([`add-exits-plan-review.md`](add-exits-plan-review.md)). Checked against `main` at `1732ef3`. Nothing is built. Phases are
**X0 to X7** and **X9** (X8, GTC, was dropped; X9 keeps its number so the review's references still work). Decisions are in
[`decisions/0024-add-exits.md`](decisions/0024-add-exits.md); the mockup is [`mockups/add-exits.html`](mockups/add-exits.html). It
builds on:
- [`bracket-orders-plan.md`](bracket-orders-plan.md) (B0 to B10, built) and 0018;
- [`quick-trade-tpsl-plan.md`](quick-trade-tpsl-plan.md) (QB0 to QB4, built) and 0020;
- [`alpaca-bracket-orders-plan.md`](alpaca-bracket-orders-plan.md) (AB0 to AB7, a draft, not started) and 0019.

It takes up what 0019, the Alpaca bracket plan and the Quick Trade TP / SL plan each left under "Later" or "Not in this
plan": OCO "Add exits" for a held position.

## What it is

**Add exits…** on a position you hold places a stop loss, a take profit, or both, for all or part of it. With both, the
two are linked at the broker: when one fills, the other is cancelled. The broker holds them, so they work with the app
closed. They last for the day.

Today a stop and a target can be linked only when the position is opened through a bracket. The order ticket can place a
single stop or a single limit, but not the pair: the first one holds the shares, so the second is refused
(`close.over`).

## The owner's decisions (2026-12-29)

1. **Day only.** No GTC phase. Exits end at the close and are added again the next day, so the next morning matters (part 6).
2. **Stock-price exits on a held IB option are in the first version.**
3. **No short options.** Selling puts or calls (cash-secured puts, covered calls) isn't supported. Short *stock* is.
4. **Alpaca options take one exit at a time,** stop or target, until X9, once X1 has shown that Alpaca takes an option stop.
5. **No link in Quick Trade.**

## What each case sends

| Position | IB | Alpaca |
|---|---|---|
| **Stock or ETF, long or short** | Two orders in one OCA group, no parent | One request, `order_class: "oco"` (short stock only once X1 has shown it) |
| **Long option, exits on the option's price** | The same OCA pair on the option. **Paper accounts only** for now, as 0020's option-price brackets are | **Not possible as a pair:** Alpaca takes only `simple` and `mleg` for options (0019). A stop **or** a target until X9 |
| **Long option, exits on the stock's price** | The OCA pair, each order with B9's price condition on the underlying | Not possible (no price conditions) |
| **One exit only** | One closing order, with the price condition when it is on the stock's price | One closing order |

## What the brokers document (checked 2026-12-29)

- **Alpaca, OCO.**
  - It is for exits only: "you can add take-profit and stop-loss after you open the position".
  - `type` is always `limit`. The top-level order **is the take profit**, and the stop loss is its child (`group_role`
    says `take_profit` and `stop_loss`; there is no `entry`).
  - A stop with a `limit_price` is a stop-limit.
  - Replacing `limit_price` and `stop_price` is supported.
  - The stop must be at least $0.01 beyond both the take profit's limit and the current market price.
- **IB, OCA.**
  - Orders share a group name and an OCA type; a parent isn't needed.
  - Type 2 reduces the other orders as one fills, "with block": only one is routed at a time, so the pair can't overfill.
    B3 uses type 2 already.

Neither says what happens to the pair if the position is closed elsewhere. X1 checks it.

## Design

### 1. A pair is a bracket without an entry, and says so

The pair reuses the bracket's `bracket_id` and its `TakeProfit` and `StopLoss` roles, so netting, matching and the journal
mostly carry over. There is no `Entry` leg.

A missing entry must never be guessed: today it means "an order of this bracket is missing", which blocks every change. So
the pair carries an explicit marker, as 0020 did for the exit basis:
- `OrderRequest::exits_only`, on both orders, bound by the confirmation's hash. The journal writes it only when true, so
  every other payload and hash is unchanged. **Both** orders must carry it, or the group is a broken bracket. An amend
  can't change it (`amend.exits_only`, beside `amend.basis`).
- `market::exits_shape_problem(take_profit, stop_loss)` beside `bracket_shape_problem`: the roles, the same side, contract,
  quantity and basis, the types the basis allows, and both marked `exits_only`.

**New in `OrderService`:**
- `ExitsDraft`: the account, contract, position side, quantity, and the target and stop prices or `OptionExits`' levels.
- `validate_exits`, `confirm_exits`, `submit_exits`, on the same steps as a bracket: one hash over both orders, a 30 s
  confirmation, everything re-checked at submit, both ops in one `record_ops` transaction before anything is sent.

**New on `IOrderRouter`:** `dispatch_exits(take_profit, stop_loss, done)`, refused by default. The argument order is
`dispatch_bracket`'s everywhere; what is *written* first is the router's business (part 4). Its contract, stated in
`broker.hpp` and asserted by the conformance suite: **the target is never sent when the stop isn't.**

**New in `BrokerCapabilities`:** `exit_pairs` (stocks), `option_exit_modes` (a set of `OptionBracketMode`), and
`min_oco_stop_distance`. The last is a field because shared code never tests for a broker by name; Alpaca's $0.01 only adds
to the tick check on stocks under $1. Whether option-price exits are paper-only is the existing
`premium_option_brackets_paper_only`, so one switch opens both.

**One exit alone** is an ordinary `confirm` / `submit` of a closing order, but the window sets `OrderRequest::closes_only`. With it
the order service:
- refuses the order unless it is still a close that fits, at the confirmation and at submit (`close.only`). Without it, a
  **stock** order whose position went away after the confirmation counts as opening one and is sent. (An option's is
  refused at submit already.)
- takes a price condition on a closing option order. Today `trigger.where` allows one only on a bracket's exit, so a single
  stock-price exit would be refused. The level gets the pair's checks (`trigger_now_issues`). Its amend is allowed when the
  order already has the condition and is pinned `Close`.
- refuses a target already reached, as for a pair.

### 2. Where today's code assumes an entry

Each of these reads the entry leg, or skips a check for any order whose role is an exit. For an `exits_only` pair each needs
its own answer, and each is a test.

| Code | Today | For a pair |
|---|---|---|
| `bracket_problem` | "An order of it is missing": both rows say "cancel only" and Modify is off | `exits_shape_problem` when both orders are marked; still missing an order when only one is |
| `validate_order`, placing | An exit skips the position, `close.over`, `unknown.duplicate`, `cover.stock`, `option.one_side` and 5 s duplicate checks: the entry's own cover them | All of them run, once for the pair (part 3) |
| `validate_order`, amend | Refused (`bracket.incomplete`): no entry | Allowed when the broker has confirmed both orders. Only the price changes, so the position must still be there and on the right side, but the quantity isn't checked again (below) |
| `transmit_check`, `send`'s option-price check | A new exit counts as held, so a **live stop's quote isn't checked at the write**. An amend's check needs an entry | The pair's own write check (part 3) |
| Cancel notice, IB (`bracket.exit_alone`) | Empty without an entry, so **no question is asked** | Says the position stays open with no exit, and that the other exit is cancelled too |
| Cancel notice, Alpaca (`bracket.cancel_all`) | Runs first, and without an entry says **"the entry and the other exit are cancelled too"** | The same text as IB's |
| `bracket_flag` | Empty | While one exit is live: "Stop loss refused: 100 have no stop", or "cancelled" when that was done outside the app. Nothing once both have ended |
| `bracket_size_flag` | Empty | "Position 40, exits for 100" |
| `available_without_exits` | 0 | Works from the exits |
| `cancel_orphans` | Returns | Still returns: the app never cancels a pair on its own |
| `held` | False | Correct as it is |
| `watch_open_orders` | Names an exit by its entry (`parent_ref`), so an Alpaca pair **can't be matched after a restart** | `WatchedOrder` says it is a pair, and names the stop by its take profit |
| `expiring_brackets`, Cancel all's warning | Need the entry's fill, so **no warning** | A pair with an open exit counts as protecting its position, unless complete positions show there is none |
| Chart lines, card, Cancel exits, Flatten | P&L, the open line and the card come from the entry | Come from the position (part 5) |

**Two counting traps:**
- **Amending one exit.** `close_check` leaves out only the order being changed, so the other exit still holds the whole
  quantity and every amend would be refused (`close.over`). After a partial fill the order's full quantity is also more than
  the position left. An amend can't raise the quantity, so it skips that check.
- **Covered calls.** `cover_issues` adds up every working sale, so a pair, or any bracket's two exits, counts twice and
  warns when it shouldn't. Each bracket counts once, as in `bracket_exit_hold`.

### 3. Checks

The pair closes a position; it must never be able to open one.

- **The position** is complete for this connection and on the right side. The exits are pinned `Close`.
- **The quantity** is whole, and no more than `available_to_close`: the position less every other closing order, other
  brackets' exits and fills the list doesn't show yet. Checked at confirmation, at submit, and by the epoch at the write.
- **The size limits** don't apply, as for any close.
- **Prices**, on the contract's ticks, against the side the exits trade at. Long: stop < bid < target. Short: target < ask <
  stop.
  - A stop already reached is refused (`exits.stop.side`), as it would sell at once.
  - A target already reached is refused too (`exits.target.side`): that is a close now, and the text points to Close
    position.
- **Quotes.**
  - **Live:** a strict, fresh quote on the exits' side (the bid for a long), or it is refused, for Stop and Stop limit
    alike. An option on its own price also needs this broker's quote with both sides fresh: 0020's
    `premium_quote_problem`, unchanged.
  - **Paper:** the estimate decides, and with no quote it is a notice, as for a single stop (`stop.quote`).
- **At the write, on a live account:** the quote copied at submit must still be fresh on the exits' side when the frame is
  written, or nothing is sent. This covers placing the pair and changing its stop, for Stop and Stop limit. For stock-price
  exits it is the underlying's quote. A changed target is a plain limit and needs none. A lone stop-limit keeps B1's rule
  (no write check).
- **Live feed on Alpaca:** `live_feed_problem` as it is, applied to the pair's stop: a live Stop needs SIP, a Stop limit
  doesn't.
- **Stock-price exits on an option:** B10's data rule and its "not already reached" rule, unchanged.
- **Warnings to acknowledge:** the stop-limit gap; another working order on this position; an open buy of the same option
  on IB (`option.one_side`); shares that cover short calls (`cover.stock`); the same pair sent in the last 5 s. The last
  needs its own key in `recent_`: a bracket records only its entry.
- **An Unknown closing order** on the same contract refuses a new pair (`unknown.duplicate`).

### 4. Sending

The stop is the one that matters, so a failure part way must leave the stop, not the target.

**IB: one block, stop first, then target,** both transmitting, in one OCA group (type 2). B3's "transmit only the last" isn't
used: it would leave an unsent stop and a position with nothing.
- **If the connection drops between them,** the stop works alone. Only the target is marked not sent, and the flag says so.
- **The pair never goes in `unconfirmed_` or `inert_`.** Those cancel what TWS may hold untransmitted on the next
  connection, which would cancel a working stop. Nor does it use `send_bracket`'s message that the app cancels the rest.
- **TWS may refuse the stop and take the target.** The flag says so; the app cancels nothing.
- **`legs_` and the modify guard** need a parent today. A pair is recorded by its OCA group, and a modify of an `exits_only`
  order needs that group and no parent. An attached child still needs its parent. The group's name is always the one TWS
  reports: TWS renamed B9's group, and refused a modify that used the app's name (error 10326).

**Alpaca: one POST,** so both or neither. The app's client order id names the take profit; the stop has none, and is found by
`group_id` and role. Without changes **the stop would show as an outside order.** In `alpaca_trading.cpp`:
- `parse_trade_order`: a nested order with no `group_role` is taken for an entry. For `oco` it is the take profit.
- `annotate`: a group's app-owned root can be its take profit, and "Held by Alpaca until the entry fills" isn't said of a
  pair.
- `publish_update`: a stop that arrives before its take profit is held back until the root is published. Only an entry
  releases it today, so it would wait for the timer and go out as an outside order.
- `take_list`: a pair's take profit goes before its stop.
- `watch_orders` and `lookup_missing`: every exit is taken to have no client order id. After a crash during the POST, a take
  profit with no Alpaca id yet would **never be looked up**. It is looked up by its client order id, then its stop is read
  with it.
- A replaced take profit is a new order with a new id: the group, the stop's match and a restart must follow it. If X1 shows
  the group doesn't survive a replace, the pair can't be changed on Alpaca, only cancelled.

**The app never re-sends, resizes or cancels an exit on its own.**

### 5. The window and the chart

**Add exits…** opens a small window, like the order ticket:
- the account strip (PAPER / LIVE), the contract, and the position: "Long 100 · avg 98.20 · now 103.10";
- **Quantity**, starting at what is free: "60 of 100 free · 40 held by other closing orders";
- **Take profit**: a switch, the price;
- **Stop loss**: a switch, Stop or Stop limit, the price;
- for an option on IB, **Option price / Stock price**, as on Quick Trade: stock-price exits sell at market, and
  what they watch comes from Settings → Trading. What the broker can't do is greyed with the reason;
- one line: "If stopped ≈ +$180 · At target ≈ +$980", measured from the average cost;
- **Review**, then the confirmation: one row per order, "One cancels the other", and when they expire.

No draft lines are drawn on the chart: they appear once the orders are placed. The tags show the gain or loss from the average
cost and no R, as a stop above the cost has no risk to measure it by.

**The average cost** comes from a read-only `OrderService::position_info(broker, account, symbol)` over the hub's
`PositionsTopic`, which stays the only copy. With incomplete positions or no average cost, the P&L and the open line are left
out, never worked out from 0.

**Live quotes.** From the Portfolio no other window may be streaming the contract, which gave stale-quote refusals in B10 and
QB3. The window holds its own demand through `OrderFormCore`. For stock-price exits it also finds the underlying's contract
at the broker and holds its trades and quotes. Both are released when it closes, and an answer for an earlier account or
contract is dropped.

**Starting prices** are measured from the market now, not from the average cost. A position that has already doubled
would otherwise start with a target below the market.
- From a chart: 1 × and 2 × ATR(14), the bracket ticket's settings.
- An option: Quick Trade's −25% and +50% of the bid.
- A stock from the Portfolio: blank, as there is no chart to measure from.
- After yesterday's exits ended unfilled: their prices (part 6).

**Ways in:**
- Portfolio: right-click a position, beside "Close position…". Stocks and options. A short option's item is greyed with the
  reason.
- Chart: right-click, when the chart's account holds the symbol.
- The bracket's card in its "exits done" state, while the account still holds the position. The card stays only if it was
  open, so the chart's menu is the main way in.

**After it is placed** the exits show as a bracket's do: lines on the chart with drag to change (where the broker allows
it), × and the card with Cancel exits and Flatten. In the Orders dock they are two rows with the same flags.
- **Flatten closes what the pair protects,** not the whole position: the least of the pair's remaining quantity, the position
  on that side and what is free without the pair. With 100 held and exits for 60, it closes 60. `flatten_blocker` checks
  the same number before it cancels anything.
- **One open line per account and symbol** at the average cost, however many pairs there are. Each pair's card opens from its
  own exits' tags.
- **Exits on an option's own price aren't drawn on the chart** (0020 T7), and today the order ticket refuses to modify any
  bracket's stop because B7 moves it on the chart. So such a stop **can't be changed anywhere**, and that already includes
  Quick Trade's option-price brackets. X5 lets the ticket modify the price of a stop the chart doesn't draw, where the broker
  allows it. The stops the chart draws stay there.

### 6. The next day

Day exits end at the close. The 15-minute warning (B7) covers them.

**Adding them again.** The window opens with the prices of the last exits on this position, "From the previous exits", and
nothing is sent without a new confirmation.
- They are read from `OrderService::orders()`: the latest pair, bracket or single exit for the account and contract whose
  exits ended unfilled. Nothing new is stored. In the first days of January last year's orders aren't loaded, so the
  fields start as they do for a new position.
- The quantity is always what is free now, never yesterday's.
- A price the market has crossed overnight stays in its field with the refusal beside it. It isn't replaced.

**Yesterday's exits may still look open.** An order read back after a restart is Unknown until the broker says how it ended,
and TWS returns completed orders only as far back as it keeps them. If it doesn't list them, yesterday's exits still hold the
position and Add exits… has nothing free. The window must say that, not only "0 of 100 free": it names the orders and offers
Check again, or Mark resolved in the Orders dock. The app doesn't end them on its own. X1 finds out how often this happens.

## Store and runtime model

- No new table or column. `order_op.payload_json` gains `exits_only`.
- **`user_version` 7** with no schema change, so an older build refuses trading on a store that may hold pairs. AB3 also
  takes "the next number": whichever merges second takes 8. The downgrade test is extended: a v6 build refuses a v7 store,
  and a v7 build reads v6's brackets unchanged, one with a lost entry still as missing an order.
- `orm.json` and `RUNTIME_MODEL.md` change in the same PR as the code (X2; the routers' maps in X3 and X4; the window's
  quote demands in X5).
- Trade history needs no change: it reads fills, not brackets.

## Phases

One PR per phase to the fork, passing `ctest -LE perf`. Each updates STATUS, the traceability table and the documents it
affects. X2, X3, X4 and X6 also get the `trading-safety-reviewer`. The spike in X1 decides X3 and X4, but X2 can start
without it.

### X0. Documents
Decision 0024 with the owner's answers; pointers from 0018, 0019, 0020 and their plans' "Later" lists; STATUS rows; the
CLAUDE.md line; mockup screens for the window, the confirmation and the chart.
**Done when** the owner has approved the mockup.

### X1. Paper spikes
Needs the owner's go-ahead: it places paper orders, in regular hours, and buys one share and one cheap option to hold. On
Alpaca it also sells one share short. Hidden tests, like B3's and B9's; a new `[.alpaca-live]` file that AB1 can then use.
Every test cancels its orders and closes its test positions even when a check fails, and reports what it couldn't clean up.
- **IB, a pair without a parent:** a stock (Stop and Stop limit); an option on its own price; an option with conditions.
  - Does it keep the app's group name? Does a modify need the group TWS reports?
  - What does a partial target fill do to the stop, and what quantity does a later modify have to send?
  - Does cancelling one cancel both?
  - When the stop is refused, is the target taken?
- **IB, one closing option order with a condition,** and no group.
- **Alpaca:**
  - the group fields on the reply, the stream and the order lists; the stop's status while the target works;
  - an OCO on a short stock;
  - replacing the target, a stop and a stop-limit: do `group_id` and `group_role` survive?
  - cancelling one; a single option stop; the $0.01 rule on the target's side and on a stock under $1.
- **Both:** what happens to the pair when the position is closed elsewhere. What the app shows the next morning for exits
  that ended with it closed (IB: also after TWS's nightly restart).

**Done when** the answers are in 0024, with no prices or ids.

### X2. The order path
No UI. Demo broker only. `broker.hpp`, `broker.cpp`, `order_service.*`, `journal.cpp`, `stores.cpp`, `demo_broker.*`.
- Parts 1 to 3, every row of part 2's table that is in `swa_trading`, both counting traps, and `closes_only`.
- A demo pair fills up to the position, and one order's fill reduces or cancels the other.
- A new section in `broker_conformance.hpp`, with the partial-send contract.
- A new `tests/app/test_add_exits.cpp` (`[trading][exits]`, with `[option]` where it applies):
  - each check; a second pair beyond what is free; the same pair twice within 5 s; an Unknown closing order;
  - each exit amended, also after the other has partly filled;
  - a live pair and a live stop change, Stop and Stop limit, whose quote goes stale before the write: nothing is written;
  - the position closed between confirming and sending, for a pair and for a single stock exit;
  - one order refused; each cancel text; a restart in every state (`restart_equivalence.hpp`);
  - a bracket with a lost entry is still "missing an order", never a pair.

**Done when** a pair works end to end on the demo broker in tests.

### X3. IB
Needs X1's IB answers. `ib_orders.*`: `dispatch_exits`, `legs_` and the modify guard as in part 4; conditions on both orders
for stock-price exits. The option-price pair stays paper only. The scripted TWS learns parentless groups.
**Done when** the conformance section passes on IB, including a connection lost between the two writes (the stop is still
working after the reconnect) and a stop refused while the target is taken.

### X4. Alpaca stocks
Needs X1's Alpaca answers. `alpaca_trading.*`: the OCO body and every item of part 4's Alpaca list. Drag to change, and short
stock, are on only if X1 shows they work. The fake order book learns `oco`.
**Done when** the conformance section passes, and the stop is never shown as an outside order: with the stream out of order,
after a replace, after a restart, and after a crash during the POST.

### X5. The window
The Add exits window and confirmation, from the Portfolio, with its quote demands and the last exits' prices. The Orders
dock's flags, cancel questions and close warning for pairs. Modify in the ticket for a stop the chart doesn't draw. The case of
yesterday's exits still looking open.
**Done when** a stock and an option pair, and each single exit, can be placed on the demo broker, and what a broker can't do
says why.

### X6. The chart
The menu item, lines, drag, ×, the card, Cancel exits and Flatten for a pair; one open line per position; a single
stock-price exit's line; "Add exits…" on a card whose exits ended.
**Done when** everything a filled bracket does on the chart, a pair does.

### X7. Hardening and the owner's paper session
An end-to-end safety review; a user journey; the glossary. The owner's checklist on IB and Alpaca paper: add a pair to a
stock and to an option; let each side fill and see the other end; move the stop; cancel; Flatten part of a position; sell
part elsewhere and see the flag; restart with a pair open; the close warning; add the exits again the next morning.
**Done when** the owner signs off. Live use stays behind `live_signed_off`.

### X9. Alpaca option pairs
Waits on AB3 and AB4. Uses their app-watched target with a stop held by Alpaca, starting from a held position in place of an
entry. The target works only while the app runs, and the window says so.

## Risks

- **The position is closed elsewhere** (TWS, the dashboard, an exercise) with the pair still working: an exit could then
  open the other way. The app flags it and cancels nothing, as for brackets. Pinning `Close` is the app's own check: on IB
  the wire always says "open" (`openClose` "O"), so IB doesn't refuse it. X1 records what each broker does.
- **Both exits fill in a fast gap.** IB's type 2 blocks it. For Alpaca the plan relies on the documented OCO.
- **The position has no exits overnight,** and none in the morning until they are added again. The owner chose Day.
- **An option stop on a wide quote** can trigger early or fill badly. 0020's warning is reused.

## Not in this plan

- GTC exits (declined by the owner, 2026-12-29). If it is ever reopened, three things have to be fixed first: neither router
  reads an order's time in force back; the start-up read would leave out an exit that ended in an earlier year than the other;
  and Alpaca's first reconcile reads fills only three days back.
- Short options, and a link in Quick Trade (both declined, 2026-12-29).
- Trailing stops; more than one target; exits spread over several pairs automatically; resizing exits when the position
  changes; exits on multi-leg positions.

## Verification

- `scripts\build-msvc.bat test`, then `swa_tests.exe "[trading][exits]"`, `"[trading][bracket]"`, `"[conformance]"`,
  `"[chart][working]"`.
- Dark and light pictures for X5 and X6 from a hidden `[.screenshot][gallery]` test, as `SWA_BRACKET_GALLERY` does. A plain
  `--demo --screenshot` opens a chart with no position and no window.
- The key safety checks are mutation-checked, as B8's were.

## The review, point by point

Checked in the code before anything was taken over. Most of it was right and is in the parts above. Not taken, or changed:

| Review | Answer |
|---|---|
| 1: `intent.positions` and `intent.fill` for a pair | Not needed. They are for options on Alpaca, which takes no option pair. A pair already needs complete positions, and `available_to_close` holds back fills the list doesn't show |
| 1: `exits_only` and `exit_basis` in `key_request` | Not needed. The key finds *changes* to an order, and neither can change during its life. `bracket_role` isn't in it for the same reason |
| 1: a bracket isn't in `recent_` | It is, by its entry. The pair still needs its own key |
| 2: both sides of the quote, and its source, checked again at the write | One side only: both exits trade on the same side. The source can't change, because the quote is copied in the same call that validated it |
| 4: a lasting flag when a stop was refused and both exits have ended | No. The placement message and the Rejected row say it. A lasting flag would stay after new exits were added |
| 5: label every pair's open line, or draw one | One per account and symbol |
| 7: require both exits for Stock price, or allow one | One is allowed, through `closes_only`, which also answers the other two single-exit cases |
| 7: a single option exit could be sent as an opening order | `submit` refuses that already for options. The gap is real for stocks |
| 11: GTC notes | Dropped with X8, and kept above under "Not in this plan" |

Found while checking, in neither document before: the two counting traps in part 2, and yesterday's exits still holding the
position in part 6.

## Sources

- Alpaca, Placing Orders (OCO Orders; Threshold on stop price): <https://docs.alpaca.markets/us/docs/orders-at-alpaca>
- Alpaca, `group_id` and `group_role`: <https://docs.alpaca.markets/us/changelog/2026-10-08-order-group-db02af7>
- IB, One Cancels All: <https://www.interactivebrokers.com/docs/tws-api/order-types/one-cancels-all>
- IB, OCA types: <https://www.interactivebrokers.com/docs/tws-api/order-types/oca-types>
