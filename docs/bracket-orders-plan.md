# Plan: Bracket orders on the chart

Status: **Accepted with its merge in #82 (2026-12-16; D1 to D8 stand as recommended); B1 to B10 built and merged by
2026-12-21** (decision 0018). Progress and the owner's open paper checks are in [`STATUS.md`](STATUS.md). Written 2026-12-16, checked against `main` at `14ee2a3`.
Revised the same day after a review ([`bracket-orders-plan-review.md`](bracket-orders-plan-review.md)): the exits are one
OCO pair on every broker, exits net conservatively, exits whose entry died unfilled are cancelled, a position reduced
under working exits is flagged, and the paper checklists grew. What was changed for each finding is at the end
("Review findings").
Mockup: [`mockups/bracket-orders.html`](mockups/bracket-orders.html) (six screens: place, adjust, review and working for a
stock; an option bracket held by IB; and an option bracket held by the app, marked **ruled out** on the screen itself and
kept only to show what was rejected). Phases are
numbered **B0 to B10**. Decisions go in `docs/decisions/0018-bracket-orders.md`. When a phase starts, `STATUS.md` changes
in the same change.

## What it is

A bracket is three orders sent together: an **entry**, a **take profit** and a **stop loss**. The two exits wait until the
entry fills, and when one of them fills the broker cancels the other. The owner places a bracket on a chart: right-click
at a price, or pick the Bracket tool and click. Three lines appear: the entry, the target and the stop. The owner drags
them into place and confirms once for all three. While the orders work, the chart shows them, and a dragged line
changes the order at the broker.

Stocks come first, on IB and Alpaca. Then option brackets on IB, whose exits trigger on the **underlying's** price and
are held by IB.

## Decided (owner, 2026-12-16)

| | |
|---|---|
| Scope | Stock brackets on IB and Alpaca, then option brackets on IB triggered by the underlying's price. IB holds the option exits (order conditions). **No exits held by the app**, so no option brackets on Alpaca. |
| Where | **On the chart only**: the right-click menu and a Bracket tool on the chart toolbar. The order ticket and Quick Trade stay single-order forms. |
| Starting target and stop | **ATR based**: the stop starts 1 × ATR(14) of the chart's interval from the entry, the target 2 × ATR. The two multiples are set in Settings → Trading. |
| Dragging a working line | A switch in Settings → Trading, **default: ask**. With "ask", the line moves as a draft and a "Send modify / Undo" prompt appears; with it off, releasing the line sends the modify. |
| Time in force | **Day for all three orders.** No GTC. The exits of a filled bracket expire at the close, so the app warns before the close (B7). |
| Stop leg | **Stop or stop-limit.** No trailing stop. |
| Entry | **Limit, stop or market.** |
| Live accounts | **The same gate as every other order**: trading on for the account, and `live_signed_off=true` in `trading.ini` for a live one. No separate sign-off. |

## What the code gives us (checked at `14ee2a3`)

| Fact | Where | Consequence |
|---|---|---|
| Order types are Limit and Market only; the only TIF is Day | `OrderType`, `Tif`, `src/market/broker.hpp:25-26` | Stop and stop-limit are new types end to end (B1). TIF stays Day, as decided. |
| `OrderRequest` has one price, `limit_price` | `broker.hpp:185` | A `stop_price` is added. The bracket fields go on the request too (B2). |
| One `OrderOp` is one order, committed to `order_op` **before** dispatch, one row per op | `OrderOp`, `broker.hpp:211`; `OrderJournal::record_op`, `src/trading/journal.cpp:170` | A bracket needs three ops committed in **one** transaction, all or none (B2). |
| `order_op.payload_json` holds the whole request as JSON | `request_to_json`, `journal.cpp:79`; schema, `src/store/stores.cpp:70` | The bracket fields ride in the payload. **No new table or column**; `user_version` doesn't change. `orm.json` still documents the new JSON fields. |
| A confirmation binds one draft by its payload hash, account, paper flag and connection generation | `Confirmation`, `src/trading/order_service.hpp:63`; `confirm`, `order_service.cpp:845`; `submit`, `:866` | A bracket gets one confirmation over all three legs: one hash over the three payloads. |
| `confirm` pins the position effect; `submit` refuses an option whose effect changed | `position_effect`, `order_service.cpp:438`; `:898` | The exits close a position that doesn't exist yet. They get their own effect rule ("Netting and effects", below). |
| `available_to_close` nets working, pending and Unknown closing orders | `order_service.cpp:390` | Exits waiting for their entry must not net against a position held before the bracket (below). |
| A router dispatches one op at a time. IB takes the order id on the feed thread at the write | `IOrderRouter::dispatch`, `broker.hpp:349`; `conn.next_request_id()`, `src/ib/ib_orders.cpp:408` | IB needs the entry's id to write the exits' `parentId`. The three are written in one feed-thread step (B3). |
| IB's place encoder already carries `aux_price`, `oca_group`, `parent_id` and `transmit`. It writes zero conditions | `OrderParams`, `src/ibproto/ib_messages.hpp:396`; `encode_place_order`, `ib_messages_orders.cpp:109`, `:145` | Stocks need no new wire fields (B3). Options need the conditions written (B9). |
| `params_for` always sends `transmit = true`, `DAY`, and LMT or MKT | `ib_orders.cpp:188` | B1 adds STP and STP LMT; B3 sets transmit per leg. |
| An IB order with conditions is shown as "Has conditions the app doesn't read: change it in TWS" | `ib_orders.cpp:566` | B9 reads the app's own price conditions back, or its option exits would show as foreign. |
| Alpaca places one order per POST, `type` limit or market, `time_in_force` day, our `client_order_id` | `place_body`, `src/alpaca/alpaca_trading.cpp:676` | B4 adds `order_class: bracket` with `take_profit` and `stop_loss`. |
| Alpaca orders are ours only when the client order id carries our prefix | `is_app_order_ref`, `alpaca_trading.cpp:666` | Alpaca names the legs itself, so the router maps the legs to our refs from the parent's `legs` (B4). |
| An Alpaca amend is a replace that makes a new order | `modify_keeps_id = false`, `alpaca_trading.cpp:768` | Whether Alpaca replaces a bracket's legs is not settled; see D8. |
| The demo broker is a full router | `DemoBroker`, `src/demo/demo_broker.hpp:27` | It gets brackets in B2, so `--demo` and the conformance suite cover them before any real broker. |
| `swa_chart` can't see trading; the Trades layer is built from a plain overlay struct in `swa_ui` | `TradeOverlay`, `src/chart/chart_types.hpp:270`; 0016 | Order lines follow the same pattern: an `OrderOverlay` struct in `swa_chart`, built in `swa_ui` (B5). |
| The chart's right-click goes to `ChartWindow::context_menu` | `ChartView::contextMenuEvent`, `src/chart/chart_view.cpp:3014`; `chart_window.cpp:1943` | The bracket items go into this menu (B6). |
| Black-Scholes with implied volatility is in `swa_market` | `implied_vol`, `price`, `src/market/black_scholes.hpp:32-36` | The option tags' estimated prices (B10). |
| NTF's TA library has `atr`, and every SWA module links `trading_core` through `swa_base` | `trading::ta::atr`, `framework/include/trading/ta/ta.hpp:59`; `src/CMakeLists.txt:54` | The default offsets call `ta::atr` on the chart's bars: the same code and golden vectors as the indicators, so nothing can drift. No plugin is loaded (B6). |
| Alpaca's `held` status isn't mapped; `new` and `accepted` map to Working | `alpaca_trading.cpp:650` | Alpaca reports bracket legs waiting for their entry as `held`. B4 maps it to Working, shown as Held. |

## Design

### The bracket in the order path

**Request fields** (on `market::OrderRequest`, in `payload_json`):

- `type`: `Limit`, `Market`, and new `Stop` and `StopLimit`. `stop_price` is new (`aux_price` on IB, `stop_price` on Alpaca).
- `bracket_id`: a UUID shared by the three legs; empty for a single order.
- `bracket_role`: `entry`, `take_profit` or `stop_loss`.
- `parent_ref`: on the exits, the entry's `order_ref`.

Each leg is its own order with its own `order_ref`, its own `TrackedOrder` and its own events, exactly like a single order.
The bracket is **not** a new kind of stored state. It is the set of orders that share a `bracket_id`, and anything the
UI shows about it (Held, Working, Done) is derived from the three orders' states. That keeps RUNTIME_MODEL 2.1's rule:
order state comes only from `order_op` and `order_event`.

**One confirmation, three ops.** `OrderService` gets `confirm_bracket(BracketDraft)` and `submit_bracket(BracketConfirmation)`.
`validate` runs on each leg and on the bracket as a whole (below). The confirmation binds all three payloads with one hash.
`submit_bracket` re-validates, then commits the three `order_op` rows in **one** journal transaction
(`OrderJournal::record_ops`): if that commit fails, nothing is sent. Then it hands the three ops to the router in one
call.

**Router interface.** `BrokerCapabilities` gains `stop_orders`, `brackets`, `bracket_leg_modify` and (B9)
`conditional_exits`. `IOrderRouter` gains `dispatch_bracket(entry, take_profit, stop_loss, done)`, with one
`DispatchResult` per leg. It runs the same `op_problem` checks as `dispatch` on every leg. A router without `brackets`
refuses it, and the chart doesn't offer the tool for that account.

**Rules `validate` adds for a bracket.**

- Prices: for a buy, stop < entry < target; for a sell, the reverse. With a market entry, "entry" is the quote the
  confirmation shows, and the rule is checked against the bid (sell) or ask (buy) again at submit.
- Stop-limit: the stop leg's limit is on the far side of its stop (below it for a sell stop) or equal to it. How far is
  the owner's choice; there is no maximum. The ticket starts it `bracket_stop_limit_ticks` ticks away (a `Setting`,
  default 10, range 0 to 100).
- Every price on the contract's tick ladder. The exits' quantity equals the entry's.
- The existing limits (shares, contracts, notional) apply to the entry. The exits add no notional.
- Alpaca: its own rules, as Alpaca documents them, checked here so the refusal comes before the confirmation (for example
  the target at least 0.01 from the entry).
- A live market entry on Alpaca follows the existing SIP rule (A3). A **stop** order becomes a market order when
  touched, so the same rule applies to a live stop entry and a live stop leg. A stop-limit becomes a limit order, so the
  rule doesn't apply to it.
- A stop-limit **exit** gets a warning to acknowledge: "A stop-limit may not fill if the price gaps through it. The
  position then has no stop." That is the trade-off for a price limit, and the owner makes it knowingly.

**The two exits are one OCO pair on every broker.** When one exit fills, the broker cancels the other. IB: the two
children share the entry as parent **and** one OCA group (`oca_group` = the bracket id, OCA type "cancel the others with
block"; the B9 spike saw IB rename an option bracket's group to its own number, so a modify carries the name TWS reports). IB treats a bracket's attached children as one-cancels-all by itself. The explicit group costs nothing, the
encoder writes it already, and it doesn't depend on that default. B3's paper check confirms that a fill cancels the
sibling. Alpaca: the `bracket` order class is documented as OCO; B4 confirms it on paper. The demo broker cancels the
sibling on fill, and the conformance suite requires it of every router with `brackets`.

**Netting and effects.** The rule is the conservative one until the paper checks show what each broker does with
exits after a partial fill.

- A bracket's exits count in `available_to_close` **once per bracket**, at the larger remaining quantity of its two exits.
  They count from the moment they're sent, whatever the entry has filled. They are one OCO pair, so counting both would
  double the hold. Counting fewer than the entry's fill, though, would under-count if a broker keeps an exit at full
  size after a partial fill and a cancel.
- What this costs: while a bracket works, up to its quantity of a position held before it can't be sold from the ticket
  or Quick Trade. The refusal says why ("Held for SPY's bracket exits: 100").
- If B3 and B4 show that both brokers shrink or cancel the exits to the entry's fill (D4), the rule may be relaxed to
  the entry's filled quantity in B8, with tests. Never earlier.
- `confirm` pins the entry's effect as today. The exits are pinned **Close**, by rule, not by the current position. For
  options (B10), `submit_bracket` refuses if the entry would no longer pin Open.

**Exits whose entry died unfilled.** An entry can end with nothing filled: the app cancels it, it expires at the close
(Day), the broker rejects it, or it's cancelled in TWS or the Alpaca dashboard. Both brokers are expected to cancel the
held exits with it; B3 and B4 check each case on paper. The app doesn't rely on that alone. When an entry is final with
**zero** filled and an exit of its bracket is still working or Unknown, `OrderService` sends a cancel for that exit.
Such an exit can only open a position nobody asked for. The cancel is an ordinary op with a reason ("entry ended
unfilled") in the journal, and the Orders dock shows a notice. Reconcile applies the same rule after a restart. An entry
that filled **partly** keeps its exits: they protect the filled shares (D4).

**A position reduced under working exits.** The owner can sell outside the bracket: from the ticket, in TWS, on the
Alpaca dashboard. Then the exits can sell more than is held and open a short. The app can't stop a sell made elsewhere,
but it says so in two places:

- **Before:** `validate` gives a closing sell from the ticket a warning to acknowledge when the symbol has working
  bracket exits: "SPY has bracket exits working for 100. This sell and an exit together could open a short." Flatten
  (D5) avoids this by cancelling the exits first.
- **After:** whenever the positions are complete for the current connection and a bracket's exits (counted once, as
  above) exceed the position, or would turn it through zero, the bracket is flagged "Position 40, exits for 100". The
  flag shows on its chart tags, in the Orders dock and on the portfolio row. The same flag covers both exits filling in a
  gap (Risks). The app doesn't resize or cancel the exits on its own; the owner decides.

**Cancel and modify.**

- Cancelling the entry before it fills cancels the bracket. Both brokers cancel the exits with it.
- After the entry fills, "Cancel exits" cancels both exits. Each is an ordinary cancel.
- Modifying a leg is an ordinary amend of that one order through the existing path, where `bracket_leg_modify` allows
  it. The bracket rules (stop < entry < target) are checked on the amended set.
- **Flatten** cancels both exits, waits until both are reported cancelled or filled, then opens the normal confirmation
  for a closing order of what's held. It never sends the close while an exit may still fill (D5).

**Held.** An exit waiting for its entry is **Held**. That's a label, not an `OrderState`. The order's state stays
Working, so the state machine, the journal and reconcile don't change. The label is derived: an exit whose entry
hasn't filled anything and isn't final is Held. Each router maps the broker's words to Working:

| Broker | A held exit reports | Mapped to |
|---|---|---|
| IB | `PreSubmitted` on a child whose parent hasn't filled | Working (`map_status` does this today, `ib_orders.cpp:163`) |
| Alpaca | `held` on a leg | Working (new in B4: `held` isn't mapped today) |
| Demo | its own held flag | Working |

The rule for exits whose entry died reads the entry's state, not this label, so a broker word nobody mapped can't hide
an orphan.

### The chart

**Order lines** are a new overlay on the main pane: `chart::OrderOverlay` (prices, roles, states and labels, plain data).
`swa_ui` builds it from `OrderService` for the chart's symbol and the chart's trading account. Draft lines are dashed;
lines at the broker are solid. Colours follow 0016's O6: the entry in the side colour (buy blue, sell magenta), the target
in the win colour, the stop in the loss colour, and an open position in amber. Each line at the broker has a tag at the
right with a drag grip, the price, and the P&L at that level (and R, the distance in units of the stop's risk). A draft's
line has no tag: the ticket beside it shows the same (changed 2026-12-21, see B6's As built). Each line also has a tag on
the price axis. Lines never change the price scale.

**Placing.** The right-click menu gets "Buy bracket at 583.50", "Sell bracket at 583.50", "Buy bracket at market" and
"Sell bracket at market". The entry type follows from where the price is: below the market a buy is a limit and a sell is
a stop, above it the reverse. The **Bracket** toolbar button arms a tool whose ghost line follows the pointer; a click
drops the entry. Esc leaves the tool or discards the draft.

**The draft ticket** floats over the top left of the chart: account (PAPER or LIVE badge), Buy/Sell, quantity, entry
type and price, target, stop type and price, TIF (Day, fixed), and risk, reward and ratio. Typing in it moves the lines;
dragging a line updates it. **Review 3 orders…** opens the confirmation dialog with one row per leg and one Place button.

**Working.** Sent lines go solid. Exits waiting for their entry are labelled **Held**. Once the entry fills, its line
becomes the open-position line (amber dashed, 0016's O8) and the exits work, with no state on their lines (they read
"WORKING · OCO" until the owner had it removed, 2026-12-23). Dragging a working line follows the Settings switch. Each tag has × to cancel that order. The chart's card for the bracket offers Cancel exits and Flatten.

**Before the close.** 15 minutes before the session's close (the calendar's, so early closes count), every filled bracket
with working Day exits gets a notice on its chart and in the Orders dock: "SPY exits expire at 16:00 ET. The position
stays open." Nothing is sent automatically.

### Option brackets on IB (B9, B10)

The exits are option orders with an IB **price condition** on the underlying: the target sells when SPY ≥ 585.50, the
stop when SPY ≤ 582.50. Both are attached to the entry and in one OCA group, so IB holds them and they work with the app
closed. On the underlying's chart, the target and stop are SPY prices. The ticket (while a draft) and the held exits'
tags add the **estimated** option price at that level (Black-Scholes at the implied volatility of the option's current mid, at today's time to expiry), marked "≈". The
entry is the option's own limit price, shown at the current underlying price. The ticket picks the contract: expiry and
strike from the option chain service, starting at the nearest strike and the side that matches the direction (a call for a
buy bracket, a put for a sell bracket).

What triggers the condition (last trade or quote midpoint), regular hours only, and the exit's order type (market, or a
limit the owner sets) are B9's paper checks and settings. If IB refuses conditions on attached orders, the exits are sent
as an OCA pair once the entry fills, and the plan comes back for review: in that window the position has no exits.

### Runtime state (goes into `RUNTIME_MODEL.md` in B2)

- No new owner. Brackets are `TrackedOrder`s in `OrderService` with the three new request fields, derived from the journal
  like any order.
- `OrderService` keeps an index `bracket_id → order_refs`, rebuilt from the orders at load. It is derived, never stored.
- The chart's draft bracket lives in the `ChartWindow`'s bracket controller (UI only, not saved). Closing the chart
  discards it. Drafts are never sent, journaled or restored.
- The Settings values (ATR multiples, the drag switch) are `Setting` rows in the user store.

### Store changes (`orm.json`, B1 and B2)

- `order_op.payload_json` documents `type` values `STP` and `STP LMT` and the `stop` key (B1, as built), and `bracket_id`,
  `bracket_role` and `parent_ref` (B2). No table, column or `user_version` change.
- New `Setting` keys: `bracket_stop_atr` (default 1.0), `bracket_target_atr` (default 2.0), `bracket_stop_limit_ticks`
  (default 10), `chart_order_drag_confirm` (default true).
- The automatic exit cancel ("Exits whose entry died unfilled") is an ordinary cancel op. Its reason goes in a local
  `order_event` (as `journal_local` writes today), so no new column is needed. `orm.json` notes that such a cancel has no
  confirmation (B2).
- Re-check the order observations; note the commit in `source`.

## Open questions for review

Each has a recommendation. Say nothing and the recommendation is what gets built.

**D1. Which orders does the chart draw?** *Recommendation:* every working order of the app on the chart's symbol in the
chart's trading account, single orders too. Any order of the app with a price can be dragged, by the same rules. The
account is a chip on the chart toolbar (as in the mockup), defaulting to the Trades layer's account (0016's O3) when
trading is on for it.

**D2. Orders from outside the app** (TWS, the Alpaca dashboard). *Recommendation:* drawn dimmed, read-only, with no drag
and no ×.

**D3. A partial fill of the entry.** *Recommendation:* follow the broker. The app doesn't resize the exits itself; it
shows what each broker reports. B3 and B4 record what IB and Alpaca do on paper, and the decision record says it.

**D4. Cancelling a partly filled entry.** *Recommendation:* the exits stay for the filled quantity (both brokers do this
by design, to be confirmed on paper). The chart says "Entry cancelled, 40 of 100 filled. Exits cover 40."

**D5. Flatten.** *Recommendation:* as above: cancel both exits, wait for both to be reported done, then open the normal
confirmation for a market or limit close. Sending the close first could leave an exit that fills after it and opens a
short.

**D6. The close warning.** *Recommendation:* 15 minutes before the close, as above, without a sound: a sound would
compete with the chart's alerts, which the owner sets on purpose. A setting is not needed.

**D7. Single orders from the chart menu** ("Buy limit 583.50", no bracket). The mockup shows them. *Recommendation:* not
in this plan. Ask again after B8.

D1 and D2 together mean the chart can drag **any** order of the app's with a price, not only bracket legs. B5 to B7 test
single orders as well as legs (see there).

**D8. Alpaca's bracket legs can't be modified.** Alpaca's docs say order replacement isn't supported for OTO orders "like
bracket orders", which may mean brackets too. *Recommendation:* B4 checks on paper. If Alpaca refuses, its bracket lines
are read-only after sending (`bracket_leg_modify` false), with × to cancel. The app never cancels and places again on its
own, because the position would have no stop in between.

## Phases

Each phase is one PR, leaves `main` working, and passes `ctest -LE perf`. Phases B1 to B4 and B9 change the order path:
each gets the `trading-safety-reviewer` as well as the `code-reviewer`.

### B0. Decisions and documents

This plan, decision 0018, the mockup in `docs/mockups/bracket-orders.html`, the `STATUS.md` rows, a pointer from the IB
plan's "Future phases". Done when the owner accepts the plan, D1 to D8 included.

### B1. Stop and stop-limit orders

- `OrderType::Stop` and `StopLimit`, `stop_price`; journal JSON, `payload_hash`, `OrderDetails`, `OrderUpdate` details.
- `validate`: stop on the right side of the market for its side, ticks, the live-SIP rule for stops on Alpaca.
- IB: `STP` and `STP LMT` with `aux_price`; reading them back from openOrder. Alpaca: `stop` and `stop_limit`. Demo: a stop
  triggers on the demo market's trades.
- `stop_orders` capability. The conformance suite places, amends and cancels a stop and a stop-limit.
- No UI. The ticket keeps Limit and Market.

As built: there is no `stop_orders` flag. `BrokerCapabilities::order_types` already lists the types a router takes, so
`Stop` and `StopLimit` are added there, and validation refuses a type that isn't listed (as it always has). The live SIP
rule for a stop on Alpaca is the router's write check, like the existing one for market orders. `validate` never
branches on a broker. A stop is not held to the regular session. The orders dock shows a stop's price with its type
(`STP 582.50`).

After the code review:
- **A live stop** is checked against a **strict** quote: fresh, real-time, not delayed, and within the live market order's
  age limit (`market_quote_max_age_s`). It is refused without one. A stop becomes a market order when touched, and a
  delayed or old quote could hide that the market is already past it. Like a live market order, a live stop is also
  refused at the write if its quote went stale while it waited. On paper the estimate is used, and a missing quote is
  a notice. A stop-limit becomes a limit order, so the write check doesn't apply to it.
- **An amend that keeps the stop** isn't checked against the market again, so a triggered stop-limit's limit can still
  change.
- **Modify** is off in the Orders dock for stop types: the ticket edits limit and market orders only. Cancel works.
  (Since 2026-12-24 the ticket places and modifies single stops; a bracket's stop still can't be modified there: 0014.)
- **Order events** (`order_event.raw_json`) record the type code and the stop.
- **The demo broker** triggers a stop on its quote: a buy stop when the ask reaches it, a sell stop when the bid does.
- **Alpaca** applies the live feed rule to an amend of a stop too: an amend there is a replace, which makes a new order.
- **The ticket** won't open Modify for a stop type, and its confirmation names every type with its prices.
- **A type changed outside the app** (found by the trading-safety review; the gap predates B1). An app order whose type
  the broker reports differently was changed outside the app, for example from LMT to STP in TWS. An amend from the app
  never changes the type. The app now takes the broker's type, prices and quantity, marks the order
  `TrackedOrder::changed_outside` and refuses amends with `order.changed_outside`; Cancel still works. Restore keeps the
  mark: the journal's status events record the broker's type (`order_event.raw_json.type`), and a last reported type
  that differs from the op's marks the order again. The demo broker's `change_outside` stands in for TWS in tests.

Left open by the trading-safety review, for later phases:
- **Trigger method (B3).** IB triggers a US stock stop on the last trade by default (`triggerMethod` 0), but the app
  checks the side against bid and ask. A print inside the spread can trigger a stop the check passed. Decide in B3,
  with the paper check: send a trigger method that matches the check, or also check against the last trade.
- **Demo only.** An amend in place keeps `triggered`, and a replaced stop-limit starts untriggered.

Tests: each type through the demo broker, the IB fake server and the Alpaca fake; a stop on the wrong side is refused; a
restart restores a working stop with its stop price.

### B2. The bracket in the order service and journal

- The request fields, `BracketDraft`, `confirm_bracket`, `submit_bracket`, the bracket rules, netting and effects.
- `OrderJournal::record_ops`: three rows in one transaction. The crash gate: dying after the intent leaves three
  "maybe sent" orders that reconcile resolves like single orders.
- `IOrderRouter::dispatch_bracket`, the capabilities. The demo broker implements brackets: exits held until the entry
  fills, OCO on fill, cancel of the entry cancels the exits. It also has a test switch that **leaves** the exits working
  when the entry ends unfilled, to exercise the app's own cancel.
- The conformance suite gets a bracket section every router with `brackets` passes: an exit fill cancels the sibling;
  the entry's cancel cancels the exits; the three are sent as a unit or not at all.
- The rules from the Design: conservative netting, the automatic cancel of exits whose entry died unfilled (live and at
  reconcile), the reduced-position flag, and the ticket's warning for a sell under working exits.
- `RUNTIME_MODEL.md` and `orm.json`.

Tests: the three ops commit together or not at all; a changed leg after confirmation is refused; a bracket's exits net
once, at the larger remaining quantity, from the moment they're sent; the demo's OCO (a target fill cancels the stop); an
entry that expires, is rejected or is cancelled outside the app with nothing filled gets its exits cancelled by the app,
while a partly filled one keeps them; a sell from the ticket under working exits asks for the acknowledgement; exits
larger than the position raise the flag; a restart restores the three orders with their roles and the bracket index, and
runs the orphan rule.

As built (2026-12-17):
- **The draft** is `BracketDraft`: the entry as a complete request, plus the target, the stop type and price, and a
  stop-limit's limit. The exits are built from the entry (`BracketDraft::legs`): the other side, the same quantity,
  contract and account, Day. So the quantities can't differ.
- **The confirmation's hash** covers the three legs as confirmed, before ids and refs exist. `submit_bracket` gives the
  three ids and refs, and each op stores the bracket's hash as its `payload_hash`.
- **An exit's checks** are those that apply to an order held until its entry fills:
  - the account, the broker's types, the contract, the quantity, the price ladder and a stop-limit's side;
  - not the market, the position, the limits, the cover warnings or the duplicate guard, which are the entry's;
  - a held exit's stop isn't checked against the market, and a working one's is.

  An exit's refusals and warnings carry its role (`take_profit.price.tick`), and what the entry already said isn't
  repeated.
- **The price rule** compares the target and the stop with the entry's price range: a limit's or a stop's price, a
  stop-limit's stop and limit, or a market entry's executable side now (re-checked at submit). Once the entry has
  filled anything, an amend checks only that the exits don't cross, so a stop can be moved past the entry to lock in a
  gain.
- **A leg amend** is refused when the broker lacks `bracket_leg_modify` (`bracket.modify`), and when it changes the
  quantity (`bracket.quantity`).
- **The automatic cancel** of exits whose entry ended unfilled is queued from `changed()` and runs on the next
  event-loop turn. After a restart it runs once the broker reports the exits (reconcile). The demo's
  `keep_orphan_exits` switch tests it.
- **The flag** counts what the working entry may still add, and the bracket's own fills that the positions list
  doesn't show yet, so a fresh or just-filled bracket isn't flagged.
- **Alpaca's own bracket rules** (for example, the target at least 0.01 from the entry) are left to B4, as a
  capability or the router's write check. `validate` doesn't branch on a broker. The strict price order already
  refuses equal prices.

After the code review and the trading-safety review:
- **A bracket opens a position.** An entry that would close one is refused (`bracket.entry.closes`), and so is any
  entry while the positions aren't loaded (`bracket.positions`). Its exits are pinned Close and skip the limits and the
  cover checks, so they would otherwise open a position the other way, unchecked. `submit_bracket` requires Open again,
  for stocks too.
- **An entry that trades at once** is a market order, or a limit through the market. Its stop loss is checked against
  the market now (`stop_loss.stop.side`, strict on a live account), or it would trigger as the entry fills. An exit
  whose entry is Unknown isn't Held, so its stop is checked. `transmit_check` exempts only held exits.
- **The exit rule is durable.** It runs on every change of a leg and for every bracket after each reconcile, which
  happens on every connect and so after a restart. A cancel it couldn't send stays on the exit's message and is tried
  again at the next reconcile. Its own changes don't queue another check, so a refused cancel doesn't retry on every
  turn of the event loop. It acts only on the broker's word: an entry Rejected only by an error report is left alone.
- **A broker that takes only part of a bracket.** The rule also cancels the rest of a bracket when an exit is
  Rejected while the entry has filled nothing. The submit result says the app is cancelling what the broker took. A
  leg with no answer is Unknown and maybe sent, never Rejected. The demo's `bracket_refuse_leg` and
  `bracket_short_results` faults test both.
- **A leg can't be placed alone** (`bracket.single`). Only `submit_bracket` places orders that carry bracket fields.
- **Leg amends.** An amend is refused while a sibling's amend is unconfirmed (`bracket.amend.pending`). The partly
  filled entry's own amend keeps the full price rule.
- **The flag is computed over the symbol.** It compares every bracket's exits and the other working closing orders
  with the position, plus the unseen fills and what the working entries may still add.
- **`bracket_leg` follows a replace chain** to its live leg, and `role_filled` sums the chain's fills.
- **The demo broker** re-points the exits to a replaced entry, and a shrink that fills one exit cancels its sibling.
- **An exit's refusals** are hidden only when they repeat the entry's account or broker refusals.

### B3. IB stock brackets

- `dispatch_bracket`: one feed-thread step takes three ids and writes the entry (`transmit` false), the target
  (`parentId`, the OCA group, `transmit` false) and the stop (`parentId`, the OCA group, `transmit` true).
- **The three move as one unit.** The rate limit takes the group as a block of three writes: it waits until it can
  write all three, and never writes a subset. The `op_problem` checks and the deadline apply to the group: if any leg
  fails them before the first write, none is written, and all three are refused with the same reason. Every op's
  `still_valid` runs at the group's write, so a draft discarded meanwhile stops all three.
- **A write that stops part way is inert.** Only the stop's `transmit = true` makes TWS send the group to IB. If the
  connection drops after the entry or the target was written, TWS holds untransmitted orders that can't fill. The router
  cancels them when the connection returns. Reconcile also cancels any untransmitted order of ours it finds, and the
  orphan rule (Design) covers an exit whose entry is gone. The crash gate needs no other path: an app that dies between
  the writes leaves the same untransmitted orders, and reconcile finds them as three "maybe sent" orders.
- Reading the children back: `parentId` → `parent_ref`; the OCA group → the bracket id. A `PreSubmitted` child of an
  unfilled entry is Working, shown as Held.
- `bracket_leg_modify` true: an amend re-sends the child with its id, `parentId` and OCA group.
- Fake server tests: the block of three under a full rate limit; a disconnect after each of the first two writes; the
  untransmitted cleanup.
- A new `[.ib-live]` paper case (owner, regular hours) and checklist:
  - Place a bracket far from the market; check the three and their OCA group in TWS; modify the stop; cancel.
  - A target fill cancels the stop (place one with a marketable target).
  - The held exits after the entry (a) expires unfilled at the close, (b) is rejected at placement, (c) is cancelled
    from TWS.
  - A partial entry fill then a cancel of the entry: do the exits shrink to the filled quantity, stay at full size, or
    get cancelled? (D3, D4; decides whether B8 may relax the netting.)
  - A stop loss's trigger: note whether TWS shows the default trigger method for the attached stop.
  - The results go in decision 0018.

**As built (2026-12-17).**
- **The write.** `dispatch_bracket` checks every leg (`op_problem`, which runs each `still_valid`) before the contract
  lookup, again on the feed thread, and again when the rate limit takes the block. One leg that fails refuses all
  three with its reason. The group's deadline is its earliest leg's. The three ids are taken in one feed-thread step,
  and the entry's id is the children's `parentId`.
- **The OCA group** is the bracket id, with OCA type 2: reduce the other exit by each fill, with overfill protection.
  The paper check is to confirm that TWS keeps it on attached children.
- **The rate limit.** `MessageBucket::push_block` queues the three as one item in the orders lane. It waits until the
  rate allows all of them at once, never writes a subset, and orders behind it don't pass it. `still_valid` runs once,
  before the first write.
- **A bracket that reaches TWS only in part.** The three frames are written in one step, so the app's own writes don't
  stop part way: `write_frame` only buffers. The real case is the connection dying while the socket's buffer still holds
  the stop, after TWS got the entry (and maybe the target).
  - The router keeps each bracket written on a connection whose stop TWS hasn't reported yet (`unconfirmed_`). When
    that connection is lost, the entry and target of each one go to `inert_`. They are cancelled on the next connection,
    but only if it reaches the same accounts. If the stop had in fact arrived, the bracket was transmitted. The entry's
    cancel then cancels it whole while unfilled, or fails on a filled entry, and its exits stay.
  - The order service's absent rule covers the same case after a restart.
  - Any amend of a leg is refused until the broker has confirmed all three (`bracket.incomplete`). On IB a modify
    transmits, so modifying an entry TWS holds untransmitted would send it without its stop. The router also refuses a
    modify of an order in `inert_`, `cleaning_` or an unconfirmed bracket.
- **A write that stops part way** (only with the test's write fault; defence in depth). The legs written are answered
  sent (with their ids and a message, which the order shows) and the others refused. The order service then cancels what was taken (B2's rule);
  the cancels fail while the connection is down and are retried at the reconcile. The router also keeps the written
  ids (`inert_`) and cancels them first thing on the next connection. An error about one of those is only a notice,
  unless it says cancelled.
- **After the app stopped between the writes.** A restart restores the three as maybe sent. The order service's orphan
  rule gains a third case. An exit that is Unknown and never reported by the broker, after a complete reconcile
  requested after it was sent (a counter, not a clock; for a leg read from the journal, any reconcile of this run), is
  absent, whatever its id.
  - The IB router no longer merges a reconcile asked for while one runs into that one. The later caller gets the next
    one, so a reconcile never answers for orders sent after its requests went out. The rest of its bracket is cancelled
  while the entry has filled nothing. This acts only if TWS reports the untransmitted entry to the reconcile, which
  the paper case checks. If TWS doesn't, the entry has no id the app could cancel by, and TWS erases it at logout.
  The three stay Unknown for the owner to resolve.
- **Reading children back.** `OrderDetails` gains `parent_broker_id` and `oca_group`. The router keeps each child's
  parent and OCA group as TWS reports them (`legs_`, across connections). A child's modify re-sends them. A modify of a
  child the router doesn't know (after a restart, before TWS reports it) is refused, never sent unattached. The service
  doesn't use the two fields yet. An outside order's bracket isn't indexed, so the app never cancels one.
- **Held.** A `PreSubmitted` child maps to Working, so Held is derived as in B2.
- **Options.** `validate_bracket` refuses any instrument that isn't a stock (`bracket.options`) until B9 and B10, and
  the IB router sends only STK contracts as a bracket. Its own check also wants the three roles, one bracket id, one
  account, one quantity, and exits opposite the entry.
- **The stop's trigger.** IB's default trigger (0) is the last trade for listed stocks, while the stop-side check uses
  the bid and ask. A sell stop below the bid triggers only on a trade below the bid, a real move, so B3 keeps the
  default. The paper checklist asks for one example; changing the trigger method is for B8 if needed.
- **Cleanup errors.** An id leaves `cleaning_` on its first error or orderStatus. `legs_` drops a child when TWS
  reports it Filled or Cancelled.
- **Tests.**
  - The scripted TWS of the conformance suite holds untransmitted orders until a transmitting one, keeps children
    PreSubmitted until the parent fills, cancels the children with the parent, and cancels the siblings on a
    child's full fill. So the conformance bracket section now runs on IB too.
  - `IbClient::set_write_fault` (tests) fails a write, for the part-way cases.
- **Paper case.** `[.ib-live]` "a real paper TWS takes a bracket…" places one AAPL share far from the market. It
  prints what TWS reports for an untransmitted entry and whether `reqAllOpenOrders` lists it, checks the children's
  parent and PreSubmitted, modifies the stop, and cancels the entry, which must cancel all three. The other checklist
  items are by hand in TWS.

### B4. Alpaca stock brackets

- `order_class: bracket` with `take_profit.limit_price` and `stop_loss.stop_price` (and `limit_price` for stop-limit).
- Mapping the legs: the reply and `trade_updates` carry the parent's `legs`; the router maps each leg's Alpaca id to our
  exit refs, and reconcile does the same with `nested=true`.
- The `held` status maps to Working (shown as Held).
- D8's paper check decides `bracket_leg_modify`.
- Fake tests; a paper check by the owner with B3's checklist: OCO on a fill, the held legs after the entry expires, is
  rejected or is cancelled from the dashboard, and a partial fill then a cancel. Alpaca sends the bracket as one request,
  so a partial send can't happen.

**As built (2026-12-18).**
- **What Alpaca documents** (public docs, December 2026):
  - Every order of a bracket carries `group_id` and `group_role` (`entry`, `take_profit`, `stop_loss`). A leg has no
    parent id; the group is the only link to its entry.
  - A leg's `client_order_id` is Alpaca's: the request has none for the legs.
  - The POST reply nests the legs. `GET /v2/orders` lists them on their own unless `nested=true`. The legs are `held`
    until the entry is completely filled.
  - Cancelling any order of the group cancels the rest. One exit's fill cancels the other. A partial take-profit fill
    shrinks the stop loss.
  - The time in force is `day` or `gtc`, and the stop must be at least $0.01 from the base price.
- **The write.** `dispatch_bracket` sends one POST (`bracket_body`: the entry's body, `order_class` bracket,
  `take_profit.limit_price`, `stop_loss.stop_price`, and `limit_price` for a stop-limit). It runs every leg's checks at
  the write: the live feed rule (a live stop loss needs SIP), the generation, the gates, and `still_valid`. The router
  sends only a stock bracket with a market or limit entry. Alpaca answers the three as one: a refusal rejects all
  three, and an unclear answer leaves all three Unknown and looks up the entry.
- **Mapping the legs.** `annotate` puts the group and role on every bracket order's details. A leg of the app's bracket
  takes the exit ref the app sent for that role (`bracket_refs_`, by the entry's ref) and is the app's. The legs can
  come from the reply, the stream, the reads or a lookup.
  - A leg seen before its entry waits for it, for up to 3 s or until a reconcile's two order reads are in. The entries
    of each read go first. A leg still unmatched then goes out as it is, an outside order.
  - After a restart, the order service gives the router the exits' Alpaca ids (`WatchedOrder::broker_order_id`).
  - If the app stopped before Alpaca named the legs, a leg is published as the app's with no ref, its entry's id and
    its role. `OrderService::match_exit` gives it to the bracket's unnamed leg of that role.
  - An exit the reads miss is looked up by its Alpaca id, never by a client id.
- **`held`** maps to Working, with the message "Held by Alpaca until the entry fills"; Held is derived as in B2.
- **D8.** Alpaca documents replacing a bracket's `limit_price` and `stop_price`, but not whether a `held` leg can be
  replaced. `bracket_leg_modify` stays false until the owner's paper check.
- **Cancelling one cancels all.** On Alpaca, cancelling any order of a bracket cancels the rest of its group
  (capability `cancel_cancels_bracket`).
  - The cancel check adds a notice, `bracket.cancel_all`. Its text says what else goes, and whether filled shares are
    left with no exit.
  - It is a notice, not a warning: a cancel takes no acknowledgement and is never blocked.
  - The Orders panel asks with that text before it sends the cancel. The chart's × (B6, B7) must do the same.
- **Review fixes** (code review and trading-safety review):
  - **No outside rows from held legs.** A held leg is never published as an outside order while a bracket's answer,
    an entry lookup or a reconcile pass is out (`busy_`). Each group waits its own 3 s. A reconcile releases only the
    legs held since before it started.
  - **The app's exit wins.** The order service's `match` prefers the app's own order to an outside row with the same
    reference. An app-owned update with an exit role goes to the app's exit (`match_exit`) even when an outside row
    holds the leg's id.
  - **Update before fill.** A leg's update goes out before its fill. The fill is published on a later event-loop turn,
    because the hub orders deliveries within a topic, not across topics. A held leg keeps its fill with it.
  - **Restart.** `WatchedOrder::parent_ref` gives each exit's entry, so after a restart the router rebuilds
    `bracket_refs_` and names the legs by role, even those whose ids the app never learnt.
  - **Legs missing from a reply.** A reply without legs, or a lookup of the entry after an unclear answer, reads the
    entry by id with `nested=true`.
  - **Missing group fields.** A record that nests legs but lacks `group_id`/`group_role` still names its legs: the
    nesting gives the group, and the leg's type gives the role.
  - **Exits stay exits.** A router-made update keeps an exit's `exit` flag and id. A lookup of an exit, a cancel's 404
    included, goes by its Alpaca id.
  - **Not done:**
    - The router's bracket maps grow for the run (small).
    - Outside brackets are still netted at both exits, as before B4. This is a follow-up: the details now carry the
      group and role.
- **Tests.**
  - The fake order book does brackets: a group with held legs, the release on the entry's fill, OCO, a cancel that
    takes the group, `GET /v2/orders/{id}`, legs before the entry, and a reply without legs.
  - The conformance bracket section runs on Alpaca.

### B5. Order lines on the chart (display only)

- `chart::OrderOverlay`, drawn in the cached pass; tags and axis tags; hit tests for the tags (no drag yet).
- The builder in `swa_ui` (D1, D2). The account chip on the toolbar. × on a tag cancels through the normal cancel.
- The chip's default is the Trades layer's account (0016's O3). This is a deliberate link, so the chart shows the trades
  and the orders of one account. Changing the chip doesn't change the Trades layer's setting, and the reverse holds too.
- The flags from the Design show on the tags: Held, and "Position 40, exits for 100".

Tests: render log and hit geometry, as for the Trades layer; both themes; a demo screenshot. A single order's line is drawn
with a grip; an outside order's tag has no grip and no ×.

**As built (2026-12-18).**
- **`chart::OrderOverlay`** (`chart_types.hpp`) is plain data: per line its ref, role, price, side, colour role, and the
  outside, draft, grip and cancellable flags, its text, P&L, state and flag.
- **`ChartView` draws it** in the cached pass, on the main pane, above every layer:
  - a line across the plot to a tag at the right: grip, text, P&L and R, state, ×;
  - the bracket's flag under the tag, in amber;
  - an axis tag in the line's colour.
  - An outside order's tag is outlined and dimmed, with no grip and no ×. A line off the visible range isn't drawn.
  - The lines never change the price scale.
  - `order_at` finds a line's ×, grip, tag or line. × emits `order_cancel_requested`. A click on any other part of a
    tag is taken, so it doesn't pan.
- **`ui::chart_orders`** builds the overlay:
  - **Which orders:** every open order (Submitting to PendingReplace, or Unknown and not resolved) on the chart's
    stock symbol in the chip's account that has a price. A market order has no line.
  - **Prices:** a stop's line is at its stop. A stop-limit's text gives both prices.
  - **State:** HELD comes from the service's `held`; a working exit whose entry has fills shows none ("WORKING · OCO" until 2026-12-23).
  - **P&L and R:** an exit's P&L is from its entry (the average fill once filled, else the entry's price) for what is
    left to fill. R is that distance over the stop's risk.
  - **Flag:** `bracket_flag` on the exits.
  - **Order:** outside orders first, so they're drawn under the app's.
  - Once the entry fills, its line goes; the Trades layer's open-position line takes its place.
- **The chip** is on the chart toolbar ("PAPER · DEMO DE•••001"). Its menu lists the order service's accounts.
  - Its default is the Trades layer's account when trading is on for it. Otherwise it is the first account with trading
    on, on a current login, and then the first on a login.
  - It's per window and not saved. The chip and the Trades layer's account never change each other.
- **× goes through the normal cancel** (`OrderService::cancel`). Where the broker cancels the whole bracket (Alpaca,
  `bracket.cancel_all`), the window asks first with the notice's text, as the Orders panel does.
- **`OrderService::bracket_leg`** is now public (read-only). The service emits `positions_changed`, so the flag follows
  the positions.
- **Review fixes** (code review and trading-safety review):
  - **No stale hits.** A hit names its order by ref, never by its index in the list. A new overlay clears the hit
    geometry until it is painted. Before the fix, a click between an overlay change and the repaint could cancel the
    order now at that index, such as the stop loss instead of the target.
  - **Release, not press.** × acts on a release over the same ×. A press within 600 ms of a cancel is ignored (a
    triple click).
  - **Under the card.** Nothing is hit under the trade card or past the plot's edge. A double click on a tag does
    nothing more.
  - **Window checks.** The window cancels only an order its overlay shows as cancellable.
    - With no way to ask, it refuses a cancel that takes the whole bracket.
    - It asks again when the notice's text changed while the first question was open (the entry filled).
    - A later refusal from the router is shown on the chart, in place of "Cancel sent.".
  - **The chip follows.** Its default follows the Trades layer's account when that loads or changes, and needs a
    current login.
  - **Builder.**
    - Symbols match without case. P&L is in the instrument's currency.
    - The entry's fills are summed over its whole chain.
    - The flag is under the stop loss's tag only.
    - A grip only on a Working or PartiallyFilled app order.
    - New bars rebuild the lines only when the decimals change.
    - The axis tag prints the converted price.
- **Tests:** `tests/app/test_chart_orders.cpp` (`[chart][orders]`). The hidden `[.screenshot]` test writes a held bracket
  and an outside order in both themes (`SWA_ORDERS_SHOT=<png>`). The theme test found the outside tag filled with the
  layers' last brush; it is now outlined only.

### B6. Placing a bracket on the chart

- The right-click items, the Bracket tool, the ghost line, the draft lines and their drag, the draft ticket.
- `trading::ta::atr(14)` on the chart's bars for the starting offsets, the same function the indicators use. The
  Settings → Trading fields hold the multiples and the stop-limit ticks.
- The confirmation dialog shows three legs and one Place button. Sending goes through `submit_bracket`.
- Hidden when trading is off for the account or the router lacks `brackets`. Not on Renko or Kagi charts, as for the
  Trades layer.

Tests: the menu offers the right entry type above and below the market; the ATR defaults; typing and dragging agree; the
frozen order (the dialog sends what was confirmed, as in Quick Trade); a demo bracket end to end.

**As built (2026-12-18).**
- **Where a draft starts.**
  - The right-click menu has "Buy/Sell bracket at P · limit|stop entry" and "Buy/Sell bracket at market".
  - The Bracket tool (toolbar) draws a ghost entry line at the pointer. A click drops a Buy draft there and turns the
    tool off. A drawing tool turns it off too. Esc leaves the tool.
  - Offered only when the order service has a router, the symbol is a stock, the chart is time-aligned (not Renko or
    Kagi), the chip's account has trading on and is on a login, and the router has `brackets`. A change of the account,
    the symbol or trading ends the draft, and closes an open confirmation with nothing sent.
- **The entry's type** follows from where its price is against the side it would trade: a buy against the ask, a sell
  against the bid (`ui::bracket_market`, the order service's quote), then the last, then the chart's last real close.
  - The menu's type is the one the draft opens with.
  - A type picked by hand in the ticket stays when the price moves.
  - A limit at or through the market gets a caution in the ticket and the dialog: it fills at once.
  - A market entry's line and risk follow the quote.
- **Starting exits**: the stop at 1 × ATR(14) and the target at 2 × ATR(14) from the entry, on the tick, at least one tick
  away and never at or below zero. Without an ATR (fewer than 15 real bars), 1 % of the price stands in for it.
  - The ATR is the framework's `ta::atr` (`ui::chart_atr`): a one-plot study, `swa.bracket.atr`, run in process over the
    newest 400 of the chart's **real** bars (placeholders skipped; never Heikin Ashi's averages).
  - Settings → Trading has the multiples and a stop-limit's ticks: keys `bracket_stop_atr`, `bracket_target_atr` and
    `bracket_stop_limit_ticks` (defaults 1, 2 and 10; ticks 0 to 100, 0 puts the limit at the stop).
  - The quantity starts on the order ticket's first share button.
- **Draft lines** are dashed lines alone, with their price on the axis. They are dragged by the line (by ref, as B5's
  hits). Until 2026-12-21 each had a tag with its order, P&L and R; the owner had them taken off, since the tags (long
  ones for an option bracket) covered the bars and the ticket beside them shows the same. The ticket and the lines agree
  both ways:
  - moving the entry moves the exits with it, so the risk stays;
  - Buy/Sell puts the exits on the other side at the same distances;
  - prices snap to the contract's ladder, or to 0.01 (0.0001 under 1) until it is found.
- **The ticket** floats at the top left of the chart. It shows the account (PAPER or LIVE badge), Buy/Sell, quantity,
  the entry's type and price, the target, the stop or stop-limit (and the stop-limit's limit), Day, and the risk, reward
  and ratio. Warnings get an "I understand" box each, kept by code while the warning stays. Notices are listed under
  the status.
- **The confirmation** (`ui::BracketConfirmDialog`) has the header strip and one row per leg (# · Leg · Side · Qty · Type
  and price · TIF · When), then the cost, the loss at the stop and the gain at the target, and the cautions:
  - a stop's fast-market fill;
  - a stop-limit's gap risk;
  - a marketable entry;
  - the service's through-the-market, no-quote-for-the-stop and wide-spread notices;
  - Alpaca's cancel-all.

  Back is the default, so Enter never places. It expires after 30 s on the wall clock; the service checks its own expiry
  again.
- **Sending is frozen**: the `BracketConfirmation` taken before the dialog is what `submit_bracket` sends. While the
  dialog is open the ticket takes no edits, drags or contract re-snaps. A partial hand-over says so ("Bracket partly
  sent") and points to the Orders panel.
- **A broker's bracket entry types** (`BrokerCapabilities::bracket_entry_types`): Alpaca takes a limit or market entry
  only. `validate_bracket` refuses another type (`bracket.entry.type`) before the confirmation; the gap dates from B4.
  The menu greys a stop entry there, and so does the ticket's type box.
- **Not in B6** (in the mockup, not the plan): Shift to snap a dragged line to a bar's high or low; the menu's
  "Buy limit at P (no bracket)" items; a commission row in the dialog.
- **Review fixes** (code review and trading-safety review):
  - the quantity default;
  - the entry type judged against the side's price;
  - real bars on Heikin Ashi;
  - Alpaca's stop entry refused before the confirmation;
  - acknowledgement boxes kept across rechecks;
  - Esc doing one thing;
  - the two tools never on together;
  - notices and cautions shown;
  - contract re-snaps held while sending;
  - the partial-send message;
  - a type chosen by hand kept;
  - stops kept above zero;
  - the plan's key names and ticks default.

  Four fixes were mutation-checked: each test fails without its fix.
- **Tests:** `tests/app/test_chart_bracket.cpp` (`[chart][bracket]`). The hidden `[.screenshot]` test writes a draft
  over the chart (`SWA_BRACKET_SHOT=<png>`).

### B7. Working brackets

- Drag to modify with the Settings switch (default ask), the prompt, Undo.
- Held / Working · OCO labels (the second removed 2026-12-23); the entry becoming the open-position line; Cancel exits; Flatten (D5).
- The close warning (D6).

Tests: drag with ask on and off, on a bracket leg and on a single limit order; a modify refused by the broker puts the line
back, for a leg and for a single order; a leg on a router with `bracket_leg_modify` false has no grip; Flatten never sends
the close while an exit is working; the warning at 15:45 and on an early-close day.

**As built (2026-12-18).**
- **Which lines move.** A grip, and so a drag, only where a modify can be sent now: trading on for the chip's account
  on a login (and a live account signed off); the app's order, Working or PartiallyFilled, not changed outside the app,
  no amend or cancel of its own pending, not being replaced; a bracket's leg only where the router has
  `bracket_leg_modify` (so none on Alpaca until D8). Single orders of the app's move by the same rules (D1). Outside
  orders never move.
- **How it moves.** By its tag or its grip, never the line itself (a pan crosses it), and only once the pointer has moved
  4 px (`ChartView::kOrderDragStart`); a press and release in place is a click. Prices snap to the order's contract ladder.
  A stop-limit's limit moves with its stop, keeping the gap. While it moves, the line is at the new price, state NOT
  SENT, with the old price as a faint ghost ("old stop 582.50"), and its P&L and R (and its siblings' R) follow it.
- **The switch** (`chart_order_drag_confirm`, Settings → Trading, default on). On: letting go shows the prompt under the
  line's tag, "Move the stop to 583.00?  Undo · Send modify" (the mockup's step 4). Off: letting go sends. Either way:
  - the service's checks run at the release: a refusal puts the line back at once, with its reason;
  - a warning always gets the prompt, with an "I understand" box (Send modify is off until each is ticked); so does a
    limit dragged through the market ("The market is at 10.00: this order would fill at once.", a working exit or a
    single order; a stop through the market is refused by the service);
  - the prompt names the account with its PAPER or LIVE badge, and is a confirmation like any other: it expires after
    30 s (`kMovePromptMs`), a new broker connection ends it, and Send modify checks again first: if the checks changed
    (a warning, a notice), the prompt shows them and waits for another press. A box ticked for one price is gone once
    the line is dragged again;
  - Send modify makes the amend from the move as shown (`amend_draft`, then `confirm` and `submit`): the one amend path,
    with the quantity unchanged;
  - Enter never sends; Esc and Undo put the line back. One move at a time.
  - The move ends, with nothing sent, if its order fills, ends, is changed (here, in TWS or on the dashboard; its price
    or its quantity) or leaves the chart, while the pointer is down or the prompt is open. A move that ends while the
    button is still down (Esc, a change of the order, another mouse button) doesn't come back in the same drag: the
    release does nothing, and the other button opens no menu.
- **After the send.** An amend not yet confirmed is drawn at its new price with the old one as a ghost; a replace
  (Alpaca's single orders) is drawn as its new order only. A refusal by the broker, now or later, puts the line back,
  and the chart's status line says "Not modified: …"; a confirmation says "Modified.".
- **Undo** is for a move not sent. A modify already sent is changed by moving the line again.
- **Held and Working · OCO** come from B5 unchanged (the second was removed 2026-12-23).
- **The open-position line.** Once a bracket's entry has filled, an amber dashed line at its average fill ("BOUGHT 100 @
  583.48  OPEN") is drawn while an exit is open. It is a label (ref `position:<bracket id>`): no grip, no ×. The Trades
  layer's own open-trade line (0016 O8) is unchanged, so with the Trades layer on the same account both are drawn.
- **The bracket's card** (`ui::BracketCard`, top left of the chart): opened by a click on the tag of any line of a
  bracket, its open-position line included, or from the right-click menu (Show bracket, Cancel exits, Flatten N). It
  shows the entry's fills ("Bought 100 @ 583.48 · 15:41 ET", the exchange's clock), the entry still working, the target
  and the stop (with "→ 583.00 · not sent" while one moves), the bracket's flag and the close warning. It closes with
  its × or Esc, when the chart changes to another symbol or account (unless Flatten is on it), or once nothing of the
  bracket is open and nothing is held.
- **Cancel exits**: once the entry is done (filled, or ended after filling some), not while it still works: what it
  bought later would have no exit (the button says so; Flatten cancels the entry too). Asked first (the broker's
  `bracket.cancel_all` text where one cancel takes the group, else "The 100 shares it bought stay open with no exit"),
  then an ordinary cancel of each exit.
- **Flatten (D5)**: asked first. It cancels every open order of the bracket (an entry still working too), waits until
  each is final (filled, cancelled, rejected: an Unknown or pending order counts as open), and until the broker's
  positions include the bracket's last fill (`OrderService::positions_as_of`, as the positions lag executions). Then it
  opens the order ticket (`AppContext::open_ticket`) for the other side and what the bracket holds (entry fills less
  exit fills), never more than the position on its side nor than `available_to_close`. It never sends the close itself.
  It stops after 30 s with nothing sold, naming what is still open (an Unknown order: check it again; B8 dropped "or
  mark it resolved") or that the positions haven't caught up, or at once when a cancel is refused (except where one cancel takes
  the group: it waits for the broker's word). Its stop message says which exits it already cancelled ("the position has
  no stop"). One Flatten at a time.
- **The close warning (D6)**: from 15 minutes before the regular session's close (the calendar's, early closes included,
  `ui::calendar_close`), every bracket of the app's whose entry has filled and that has a Day exit open gets "SPY exits
  expire at 16:00 ET. The position stays open." under its stop loss's tag (after the bracket's flag), on its card, and
  in the Orders dock's amber banner (naming the account when there is more than one). Checked every 30 s and on order
  changes. No sound, nothing sent.
- **Reviews.** The code review and the trading-safety review found: a drag going on after its move ended (then sent on
  release), Cancel exits with the entry still working, Flatten sized from a lagging position list, the card's id read
  after a question that can delete the card, a prompt that never expired, a release of any button ending a drag, no
  check at Send that the order and the checks were unchanged, grips with trading off. All fixed, with tests; the key
  fixes were mutation-checked. Left for the owner: whether a LIVE account should always ask, whatever the switch says
  (today the switch applies to paper and live alike, and the prompt shows the LIVE badge).
- **Tests:** `tests/app/test_chart_working.cpp` (`[chart][working]`). The hidden `[.screenshot]` test writes a filled
  bracket with its stop dragged, the prompt open and the card (`SWA_WORKING_SHOT=<png>`, dark and `-light`).

### B8. Hardening and the owner's paper check (stocks)

Documents, `requirements-traceability.md`, the user journey, screenshots in both themes. The owner's paper session on IB
and Alpaca: place, modify, let one exit fill, cancel, flatten, sell part of the position from the ticket under working
exits (the warning, then the flag). If B3 and B4 showed both brokers shrink the exits to a partial fill, the netting may
be relaxed here, with tests. Stock brackets are done here.

**As built (2026-12-19).**
- **The netting stays as B2 made it.** The paper checks of a partial entry fill (B3, B4) aren't recorded yet, so a
  bracket's exits still hold back the larger remaining quantity of the two from the moment they are sent. Revisit once
  the owner's session shows what each broker does.
- **An end-to-end safety review of the bracket path** (on `main` after #92) looked at the seams between phases. Fixed,
  with tests:
  - **× on one exit.** Where one cancel takes one order (IB, the demo), × on a take profit or stop loss while the entry
    may still fill is refused on the chart ("Not cancelled: the entry is still working, and what it buys would have no
    stop. Cancel the entry (its ×) to cancel the bracket, or drag the stop to move it."), as Cancel exits is. "May
    still fill" is `ui::may_fill`: open, or Unknown even when marked resolved. An Unknown entry and an entry whose cancel
    is out get their own wording. The entry's × cancels the bracket: its exits go by the orphan rule. Once the entry is
    done, × on an exit asks with the service's new `bracket.exit_alone` notice ("The position (100 shares held) would
    keep the take profit but have no stop. Cancel the stop loss?"; with a partly filled entry, "The position (50 shares
    held) and what the entry may still buy would have no stop…"). The Orders dock asks with the same notice, while the
    entry works too, and asks again if the text changed while it asked. It stays the deliberate way to cancel one
    exit. Where one cancel takes the group (Alpaca), `bracket.cancel_all` is asked, as before.
    **Corrected 2026-12-22:** IB isn't "one cancel takes one order": TWS cancels the other exit with one (the exits are
    one OCA group; the entry isn't in it), seen on paper. The IB router says `exit_cancel_cancels_other`, and
    `bracket.exit_alone` then says both exits go and the entry stays (decision 0018, "Seen on IB paper").
  - **An exit gone while the entry works.** `bracket_flag` also says "Stop loss cancelled: the entry would fill with no
    stop" (or "refused", or the take profit's "no target", or "Both exits cancelled…"; with a partly filled entry, "the
    50 held and the rest of the entry have no stop") when an exit ended with nothing filled while the entry may still
    fill: cancelled in TWS or on the dashboard, or refused. Not once the entry's own cancel is out, nor after an exit
    has filled. The size flag ("Position N, exits for M") follows it when both apply. The flag is drawn once per
    bracket, under the stop loss's tag, else the take profit's, else the entry's. The app cancels nothing for it.
  - **Flatten checks before it cancels** (`ChartWindow::flatten_blocker`, before the question and again after it). It
    is refused, with nothing cancelled, when:
    - an order of the bracket may still fill but can't be cancelled: Unknown, resolved or not, or not yet named by
      the broker. Flatten would cancel the others and then never finish. The message says to check it at the broker
      and, if it isn't working there, to close from the order ticket;
    - the broker's positions aren't complete for this connection, or don't include the bracket's last fill yet (as of
      before its newest execution, or a status reported a fill whose execution hasn't arrived);
    - other closing orders (another bracket's exits, a working sale) hold part of what the close would need:
      `OrderService::available_without_exits` (the netting with this bracket's exits left out) must cover what the
      bracket holds, up to the position on its side.

    Before, Flatten cancelled the exits first and then found it could open no close. Its message when the position
    doesn't hold what the bracket bought now keeps the note of the exits it cancelled.
  - **A resolved Unknown isn't done.** Flatten's wait counts any Unknown order of the bracket, marked resolved or not
    (marking says the owner looked, not that the broker ended it). Its stop message no longer advises marking it
    resolved: "Check it again in the Orders panel, then try again."
  - **An entry amended into the market.** The amend path runs a new bracket's check
    (`OrderService::entry_fill_stop_issues`): an entry that has filled nothing, changed so that it trades at once,
    needs its stop loss on the right side of the market now (`stop_loss.stop.side`).
  - **Live: whether the entry fills at once.** On a live account the check decides on a strict quote, fresh and
    real-time, whether a limit entry crosses, as it already did for the stop's side. A stale ask could hide a cross.
    Without a strict quote, or with no quote at all, a live bracket is refused (`stop_loss.stop.quote`). On paper the
    estimate decides, and no quote means no check.
  - **Placement messages.** "Bracket partly sent" only when a leg wasn't refused, else "Bracket not sent" (a bracket id
    alone said only that the three were recorded). A refusal that comes after the ticket closed is said on the chart's
    status line: "Bracket refused by the broker: … See the Orders panel." That is `dispatch_failed` for a leg of the
    bracket last placed from this chart (`ChartWindow::placed_refs_`) that the router never took and that the refusal
    ended. A later refused cancel or modify of such a leg is said as its own.
  - **Cancel all** in the Orders dock names the positions whose bracket exits it would cancel ("Bracket exits are
    among them: the SPY position they protect stays open with no exit."), and a bracket whose Unknown entry may still
    fill once its exits are gone.
  - **Cancel exits** (B7) also waits for an Unknown entry, resolved or not.
  - Left for the paper session: a leg replaced on Alpaca's dashboard. A replace there makes a new order, which the app
    doesn't link to the bracket (with D8).
- **The flag on the chart** is drawn on an amber plate with the tags' ink. Bare amber text was unreadable over the bars
  in the light theme; the close warning uses the same plate.
- **A flag that flickers.** After a partial sale under working exits, the broker's positions may arrive before the sale's
  execution. Until the fill is in, the flag reads "Position 10, exits for 14", because the sale is still working. This
  is display only: the netting counts the sale as working meanwhile, which only holds back more.
- **Test fixes** on the same branch: the order ticket opens at its final width (the notional row's texts were set after
  the first show; 22c1cc6); the Alpaca option fixture expires in 2099; the Alpaca restart tests wait for the hub's queued
  updates (`AlpacaTradingRouter::reconciling()`); the demo greeks test uses the last expiry; the chain's sideways-scroll
  test sizes its wide window from the columns.
- **Reviews.** The code review and the trading-safety review of B8 found:
  - a placement refusal matched any later refusal of a placed leg;
  - Flatten's check passing on a position list from before the bracket's fill;
  - Flatten cancelling and then stalling on an Unknown leg;
  - a resolved Unknown entry treated as done outside Flatten;
  - texts that left out the shares already held;
  - the dock not asking again;
  - a live entry's crossing judged on an estimate;
  - Cancel all missing an Unknown entry.

  All are fixed, with tests, and the key fixes of both rounds were mutation-checked. Left as is: the flag plate's
  white ink on amber in the light theme matches the tags (the owner's call in the gallery); a market entry with both
  exits gone has no line to carry the flag (it is on the card).
- **Tests.** `[chart][working]` covers the session on the demo broker:
  - placed from the chart, the stop moved, the entry filled, the target filled;
  - × on the entry;
  - Flatten;
  - a sale under working exits: older shares, the refusal, the warning, then a TWS sale for the flag;
  - × on an exit;
  - the Orders dock's question and its Cancel all;
  - an exit cancelled outside the app;
  - Flatten refused by other closing orders, by incomplete or lagging positions, and by an Unknown leg (resolved or
    not), and checked again after its question;
  - a later refused cancel of a just-placed leg;
  - the placement messages.

  `[trading][bracket]` covers the amend into the market, a live entry's strict quote and the `bracket.exit_alone`
  texts. The hidden
  `[.screenshot][chart][working][gallery]` test writes the gallery: the draft, held, filled, a move, the card, the close
  warning and the flag, dark and light (`SWA_BRACKET_GALLERY=<dir>`).

### B9. IB order conditions (options, groundwork)

- A paper spike first: does IB accept a price condition on an attached child order, and do the children stay one OCA
  group? The result goes in the decision record before any code. If the answer is no, the plan comes back for review.
- **Market data.** IB evaluates a price condition on its servers, from its own market data. The spike uses an underlying
  the account has real-time data for, and checks what happens without it: does IB refuse the condition, or accept an exit
  that may never trigger? The decision record states the caveat. If IB accepts it silently, B10 refuses an option bracket
  whose underlying the app can't see live from IB, so a bracket that can't fire never looks healthy.
- Encoding price conditions in `encode_place_order` (from IB's public documentation), `conditional_exits` capability.
- Reading our own conditions back from openOrder, so the app's exits aren't "conditions the app doesn't read".
- The trigger method and regular-hours setting.

**As built (2026-12-19).** The spike ran on paper: IB takes the conditions on attached children, holds them in one OCA group
(named by IB) and reads them back as sent. The results, and the open question about market data, are in 0018 "B9 paper
spike". The code is described in 0018 "B9 as built". In short:
- The layout comes from `ib_async` 2.1.0, as decision 0009 allows, not from IB's public documentation, which doesn't give
  the wire format. The spike confirms it.
- `market::PriceTrigger` is on the request, journaled only when present and bound by the confirmation's hash. Every
  router without `conditional_exits` refuses a trigger (`op_problem`), and IB re-sends it with every modify.
- The order service takes a trigger only on an option bracket's exit (none before B10), lets an amend move only its
  level, and stops amending an app order whose conditions were changed in TWS.
- **Moved to B10:** the trigger method and the regular-hours choice are fields of the trigger, and their Settings →
  Trading fields come with B10's ticket.
- **For B10:** it refuses an option bracket whose underlying the app can't see live from IB, since the spike couldn't
  show what IB does without the data.

`[ibproto]` covers the conditions' encoding and read-back; `[ib][orders][trigger]` the router; `[trading][trigger]` the
order service and the journal; `[conformance]` the refusal by a router without them. The spike is the hidden `[.ib-live]`
test "a real paper TWS takes an option bracket whose exits wait for the underlying's price".

### B10. Option brackets on the chart (IB)

- The ticket's contract picker, the underlying-price lines with "≈" option prices, the "Held by IB" note.
- Option rules: whole contracts, the option's tick ladder for the entry, exits pinned Close, the contract limits.
- The paper check: an option bracket where SPY crosses a level and IB sends the exit.

**As built (2026-12-21).** The code is described in 0018 "B10 as built". In short:
- **The ticket.** The chart's bracket ticket has a Shares/Options toggle, and the menu has "Buy option bracket · call" and
  "Buy option bracket · put". Both are offered where the account's broker holds conditions (`conditional_exits`, IB
  only) and an option chain is there. The contract comes from the ticket's own `OptionChainService`: the first expiry
  after today, and the strike nearest the underlying. (Since 2026-12-28 the strike box lists five strikes below the
  underlying and five at or above it, following the price each second; the chosen strike stays listed and chosen wherever
  the price goes. Without a price it lists every strike and chooses none.) In Options mode the side buttons read Call and Put: the call for
  a rise, the put for a fall, and either is bought. (Until 2026-12-21 they, and the put's menu item, said Buy and Sell,
  which the owner found read as selling the put.) The option is bought to open at a limit that starts at its mid, on its
  own tick ladder, or (since 2026-12-21) at the market: the entry's Limit/Market box. A market entry's box shows the ask,
  greyed, and the cost is "≈" at it.
- **The lines.** They are the underlying's prices. The entry sits at the underlying now with no grip, since its price is
  the option's. The target and the stop are levels on the stock tick grid. The ticket shows each one's "≈" option price,
  and its P&L in the summary: Black-Scholes at the option's implied volatility now, at today's time to expiry. (The draft
  lines' tags showed them too until 2026-12-21; a held exit's tag still does.)
- **The exits.** Each is a market order, or a limit that starts at its estimate, once the underlying reaches its level.
  The watched price (last trade or midpoint) and regular hours only come from two new Settings → Trading fields, and
  each bracket can change them. The "Held by IB" note says the exits work with the app closed. The confirmation names
  each exit's level, and how they work.
- **The rules** (the order service, `bracket.option.*`):
  - bought to open at a limit, or at the market (since 2026-12-21: the ticket's entry has a Limit/Market box, and a
    market entry is reckoned at the ask and has a market order's checks), so the exits are pinned Close;
  - whole contracts, and the contract limits, as for any option order;
  - the exits wait for the option's own underlying, at levels on the grid, in order and not already reached;
  - the app sees that underlying live from the broker that watches it: its bid and ask (and last trade, for the last-trade
    method) from that broker, its feed streaming, the quote within the live-order age limit. The spike couldn't show what
    IB does without data, so the bracket is refused rather than look healthy and never fire;
  - for the last-trade method, a level inside the bid and ask counts as reached: the next print can be at either.
- **Working option brackets.** Their exits are drawn on the underlying's chart, at their levels. A dragged exit moves its
  level only, checked as a new one. An entry changed before it fills is checked against the exits' levels. The card,
  Cancel exits and Flatten speak of contracts.
- **IB's router** sends an option bracket: the option's contract, a condition on each exit and none on the entry. It
  refuses exits that watch another stock than the one IB says the option is on.
- **From the reviews:** Flatten refuses before cancelling anything when the close couldn't be placed; a modify from the
  Orders panel confirms the exit's condition; a tick no longer overwrites a box being typed in; the ticket's chain follows
  a change of the app's chain provider (0018, "B10 as built", "From the reviews").
- **Fixed on the way:** a bracket on an ETF (SPY) was refused, by the service ("Brackets are for stocks for now") and by
  IB's router. ETFs now take stock brackets.
- **The store's version** goes to 4 (no schema change). A build refuses placing and changing orders on a store newer than
  it knows (`store.newer`); cancelling still works. That makes the "Don't run an older build" rule hold from B10 on.

`test_option_bracket.cpp` covers the pieces, the rules, the demo broker's held conditions end to end, a moved level, the
store guard, the restart's remap of the watched stock, the ticket (typing, a provider switch), the settings and the
working lines (`[option]`). `[chart][working][flatten]` covers Flatten refusing before it cancels. `[ib][orders][bracket]` covers IB's option and
ETF brackets. The hidden `[.screenshot]` "an option bracket draft on the underlying's chart, as a picture" draws the ticket
(`SWA_OPTION_BRACKET_SHOT=<png>`). The paper check, in regular hours, is the owner's (0018, "B10 paper check").

## Risks

- **Three orders, one decision.** A partial send on IB leaves untransmitted orders in TWS. They have no exposure, because
  only the last write transmits. B3 cancels them and reconcile looks for them. On Alpaca the bracket is one request, so
  it is all or nothing.
- **Both exits fill.** The exits are one OCO pair (Design), but in a fast gap both can execute before the broker cancels
  one, leaving a short. The reduced-position flag shows it at once; the app doesn't trade it away by itself.
- **Exits that outlive their entry.** Covered by the app's cancel of exits whose entry ended unfilled, live and at
  reconcile, on top of the brokers' own behaviour.
- **A position reduced elsewhere.** A sell in TWS or on the dashboard under working exits can make them oversell. The app
  can only warn before a sell from its own ticket, and flag the mismatch after.
- **Stop-limit exits.** A stop-limit can be skipped in a gap and leave the position without a stop. The confirmation
  warns. The stop is the default.
- **Conservative netting.** Until the paper checks, a working bracket holds back up to its quantity of an older position
  from other sells. That's safe, and the refusal explains it, but it may surprise the owner.
- **Day exits.** The owner chose Day. A filled bracket's position is unprotected after the close; B7's warning is the
  only mitigation.
- **IB conditions and market data** (B9). An option exit's condition may never trigger without IB data for the
  underlying; B9 checks this, and B10 refuses such a bracket if IB doesn't.
- **Estimated option prices** (B10) can be far off near expiry or when volatility moves. They are labelled "≈", and the
  only order price one sets is a limit exit's starting limit, which the owner sees and confirms.

## Later (not in this plan)

- GTC exits; trailing stops; brackets from the order ticket or Quick Trade; single orders from the chart menu (D7).
- Exits on a position already held: planned in [`add-exits-plan.md`](add-exits-plan.md) (decision 0024). GTC was declined again there.
- Option brackets on Alpaca (they would need exits held by the app; ruled out). Reopened by the owner on 2026-12-21:
  [`alpaca-bracket-orders-plan.md`](alpaca-bracket-orders-plan.md) (decision 0019).
- Brackets on more than one entry, scaling out (two targets).

## Review findings (2026-12-16)

The review is [`bracket-orders-plan-review.md`](bracket-orders-plan-review.md). Every finding was accepted. Where the
change differs from the review's suggestion, the last column says how.

| # | Finding | Change |
|---|---|---|
| 1 | The stock exits were never linked | Design, "one OCO pair on every broker": explicit OCA group on IB, Alpaca's documented OCO, required of the demo and the conformance suite; B3 and B4 check it on paper. |
| 2 | Netting by the entry's fill under-counts | Design, "Netting and effects": the exits count once per bracket at their larger remaining quantity from the moment they're sent. That goes further than the review: counting both exits would double the hold on one OCO pair. B8 may relax the rule only after the paper checks. |
| 3 | Orphaned exits | Design, "Exits whose entry died unfilled": the app cancels them (live and at reconcile) when the entry ended with nothing filled; B3 and B4 checklists. |
| 4 | Reduced positions not detected | Design, "A position reduced under working exits": the flag on tags, Orders dock and portfolio row. |
| 5 | No warning for a manual close | The same section: the ticket's acknowledgement for a sell under working exits. |
| 6 | Undefined stop-limit offset | The maximum is dropped. `bracket_stop_limit_ticks` (default 10) only sets the starting value. |
| 7 | Stop-limit exits in a gap | The SIP rule now applies to stops only; a stop-limit exit gets a warning; Risks. |
| 8 | The rate limit under load | B3: the group is written as a block or not at all; the checks and deadline apply to the group. |
| 9 | Drag tests only for brackets | B5 and B7 test single orders and outside orders; B5 states the account chip's link to 0016's O3. |
| 10 | IB conditions need market data | B9: the spike checks it; B10 refuses an option bracket that can't fire. |
| 11 | Partial dispatch and the crash gate | B3: a partial write is inert (only the last write transmits); reconcile and the orphan rule cover it, with no other path. |
| 12 | Held against broker vocabulary | Design, "Held": a derived label over Working, with the mapping per broker (Alpaca's `held` is new in B4). |
| Nits | ATR, D6, the mockup | ATR: the plan now uses NTF's `ta::atr`, which every module links already, so there is no second copy at all. D6 gives its reason. The ruled-out screen is marked on the screen itself. |
