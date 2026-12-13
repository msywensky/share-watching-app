# Plan: Alpaca stock and option trading

Status: **proposed; phases A0 to A3 built** (see `STATUS.md` and 0013; the code review's findings are applied, see 0013 "Review fixes"). Phases A4 and A5 are not started. Owner decisions answered 2026-12-12 (see "Owner decisions"). Written 2026-12-12 and checked against Alpaca's public API documentation the same day. Nothing in
this plan is started. Findings from the review in [`alpaca-trading-plan-review.md`](alpaca-trading-plan-review.md) are applied where they were accepted. When a phase starts, its row in [`STATUS.md`](STATUS.md) changes in the same change. The few
points the docs don't settle are listed under "Still open", and each is measured on paper before the phase that needs
it.

Phases are numbered A0 to A5 so they don't collide with the IB plan's Phases 1–9
([`ib-alpaca-trading-plan.md`](ib-alpaca-trading-plan.md)). This plan replaces that plan's "Alpaca parity" item under
"Future phases". Decisions go in `docs/decisions/0013-…` as each phase needs them.

## Context

Alpaca data is built and tested (Phases 2–3 of the IB plan): stock history, live stock and option streams, the
symbols and the calendar. What is missing is trading on Alpaca. The IB plan keeps the order path broker-neutral on
purpose: `IOrderRouter`, `IBrokerAccount`, the `OrderJournal`, the state machine in `OrderService` and the
`still_valid` check at the write (decision 0011) are already written for it. Phase 8 of the IB plan built them
against the demo broker and IB. This plan adds an Alpaca account and an Alpaca router to that path. It does not
change the path itself.

Why now: the owner runs the app on Linux without TWS or IB Gateway, so Alpaca is the only broker there today. IB stays
supported on Linux, so Alpaca trading is one of two options there. Trading on Linux needs an Alpaca router. The Alpaca quotes the tickets use are already streamed, so the data side is ready.

**What this plan decides, and what it leaves open.** It makes Alpaca orders and the Alpaca account a real phase, which
is the premise of the IB plan's open decision ("Linux data and the Alpaca question"). It does **not** decide whether
Alpaca can be cancelled. That still depends on the owner's comparison (IB plan, Phase 9).

## Scope

In scope:

- Alpaca **stock** orders: market and limit, DAY, whole shares, regular session.
- Alpaca **single-leg option** orders: market and limit, DAY, whole contracts, regular session.
- The Alpaca account: status, buying power, options approval level, positions, and order and fill updates from the
  `trade_updates` stream.
- Paper accounts first. Live stays unavailable until the owner signs off (A5), as for IB.

Out of scope for this plan (see "Later"): stop, stop-limit and trailing orders, brackets and OCO, multi-leg (`mleg`),
GTC and extended-hours orders, fractional and notional orders, option exercise and do-not-exercise requests, option
charts. Alpaca documents stop and stop-limit orders for options and GTC for options. They are left out because the IB
plan's Phase 8 scope is single-leg limit and market.

## What the Alpaca API does

Checked against Alpaca's documentation on 2026-12-12. The page each item comes from is named in brackets.

| Need | Alpaca | Notes |
|---|---|---|
| Place | `POST /v2/orders` with `symbol`, `qty`, `side`, `type` (`market`, `limit`), `limit_price`, `time_in_force` (`day`), `client_order_id` (max 128 characters), and for options `position_intent` [Working with /orders; Options Orders] | Options: market and limit, DAY, integer quantity, regular hours only for market orders, no extended hours [Options Trading Overview] |
| Position intent | Alpaca **infers** the intent from the holdings and rejects a mismatch: `position intent mismatch, inferred: X, specified: Y` (422, code `42210000`) [Options error table] | The app derives the intent from its own position list and sends it. Alpaca's check is the backstop |
| Amend | `PATCH /v2/orders/{id}` takes `qty` (whole shares), `limit_price`, `time_in_force` and a new optional `client_order_id`. The response is **a new order with a new id**. There is **no `type` field**, so a type change is not possible. Options example: a limit price change with DAY [Replace Order by ID; Options error table] | Replace model: `modify_keeps_id` false. **A success reply does not mean the old order was replaced.** If the old order fills before the replacement reaches the venue, the replacement is rejected, and the events say so on `trade_updates` |
| Amend restrictions | Not allowed while the order is `accepted`, `pending_new`, `pending_cancel` or `pending_replace`. Errors: `order parameters are not changed`, `qty must be > filled_qty`, `order already replaced` [Replace Order by ID] | The router waits for a replaceable status, or refuses with the reason |
| Cancel | `DELETE /v2/orders/{id}`. Errors: `leg order is already in {status} state` [Options error table] | The 204 accepts the cancel; the state comes from `trade_updates`. `order_cancel_rejected` is an event |
| Look up after an ambiguous send | `GET /v2/orders:by_client_order_id?client_order_id=…` [Get Order by Client Order ID] | Finds an order without resending. Alpaca's own timeout guidance says not to resend and to check first [Working with /orders, FAQ] |
| Status and fills | `wss://paper-api.alpaca.markets/stream` (paper) or `wss://api.alpaca.markets/stream` (live). Send `{"action":"auth","key","secret"}`, then `{"action":"listen","data":{"streams":["trade_updates"]}}`. JSON by default; MessagePack when the handshake sends `Content-Type: application/msgpack`. **The paper stream uses binary frames** [Websocket Streaming] | Every event has `event` and the `order` object. Fill and partial-fill events carry `execution_id`, `price`, `qty`, `position_qty` and `timestamp` [Websocket Streaming] |
| Trade events | `new`, `accepted`, `pending_new`, `partial_fill`, `fill`, `canceled`, `expired`, `done_for_day`, `replaced`, `rejected`, `pending_cancel`, `pending_replace`, `stopped`, `calculated`, `suspended`, `order_replace_rejected`, `order_cancel_rejected` [Websocket Streaming; changelogs 2026-07-30 and 2026-11-06] | The router maps each one (A3, item 5). Unknown names go to Unknown |
| Reconcile | `GET /v2/orders` (open or closed, `nested`), `GET /v2/positions`, `GET /v2/account`, and `GET /v2/account/activities/{activity_type}` [Working with /orders; search of the API specs] | The fill type is `FILL` in the Account Activities reference (with `cum_qty` and `leaves_qty`). Confirm on paper |
| Positions | `GET /v2/positions`: `qty`, `avg_entry_price`, `market_value`, `cost_basis`, `qty_available`, `asset_class` (`us_option` for options) [Options Trading Overview] | Option `avg_entry_price` is per share of premium: the docs' example (2 contracts, average 6.05, cost basis 1210) is 2 × 6.05 × 100 |
| Contracts | `GET /v2/options/contracts/{symbol_or_id}`: `tradable`, `status` (`active`/`inactive`), `expiration_date`, `type`, `style`, `strike_price`, `size` (100 for standard), `multiplier` (100 for standard), `ppind` (penny-program indicator), `deliverables` (in the list call only, with `show_deliverables=true`). Not found is 404, code `40410000` [Get an option contract] | Standard means `size` and `multiplier` both 100 and one equity deliverable. The stock asset lookup is `GET /v2/assets/{symbol}` (not read yet) |
| Account and options level | `options_approved_level`, `options_trading_level` (the level in use, which can be lower), `max_options_trading_level` (the user's own limit), `options_buying_power`, `buying_power` [Options Trading Overview] | Levels: 1 covers covered calls and cash-secured puts; 2 adds buying calls and puts; 3 adds call and put spreads |
| Errors | Numeric `code` and HTTP status are the stable contract. **Messages can change without notice.** Single-leg submit uses `40310000` (403) for account and funding refusals, and `42210000` (422) for contract and order-shape refusals [Options error table] | The router maps by code, and only uses the message to show the reason |
| Timeouts | Alpaca's guidance: the order may have reached the market, so don't resend and don't mark it cancelled until it is confirmed [Working with /orders, FAQ] | Same rule as decision 3 |
| Expiry and assignment | The Trading API activities reference lists `OPXRC` (exercise), `OPASN` (assignment) and `OPEXP` (expiry). The options overview pages name `OPEXC` and `OPTRD` instead. Verify on paper (Still open, 13). Long options at or above $0.01 in the money are exercised automatically if the account has the buying power or shares, otherwise liquidated. Short covered calls and cash-secured puts in the money are assigned after the close. No new positions open in a contract expiring that day after 3:30 p.m. ET [Options Trading Overview] | Orders from Alpaca's side carry `origin: broker` and `broker_reason` (`options_expiration`, `margin_call`, `manual`) |
| Rate limit | **Not found** for the Trading API. The page found is for the Broker API [Rate Limits] | **(measure)** |
| Duplicate `client_order_id` | **Not documented** | **(measure)** |

**Paper or live** is set by the host the key is used with (`paper-api` is paper, `api` is live), not by the account
number. The router fills `PaperFlag` from that. An unknown host means `PaperFlag::Unknown`, which refuses trading.

## Still open

These are not settled by the docs. Each is measured on paper before the phase that depends on it, and the result goes
into 0013.

1. **Duplicate `client_order_id`**: rejected, or accepted as a second order? (A3)
2. **Trading API rate limit** and what a 429 looks like. (A0)
3. **Fill activity fields** from `activities`. The type is `FILL` in the docs; confirm the record's fields on paper. (A3)
4. **`partial_fill` events** carry `execution_id` as `fill` events do, per the docs. Confirm on paper. (A3)
5. **Replace race**: the events for a replacement rejected because the original filled first. (A3)
6. **Second `trade_updates` connection**: the refusal code and text. (A3, A5)
7. **Tick tiers** for stock and for penny-program options (`ppind`), and the reject text for a bad increment. (A2)
8. **Statuses the router should map as Working**: `done_for_day`, `held`, `stopped`, `pending_review`, `suspended`,
   `calculated`. Until measured, they are Unknown (the rule in A3, item 5). (A3)
9. **Position stream**: the docs show `position_qty` on fill events, but no position stream. Positions are re-read
   after each fill and on a timer. (A1)
10. **PATCH on a partly filled option**: the `qty must be > filled_qty` rule in practice. (A4)
11. **DAY option at the close**: the exact `expired` event time. (A4)
12. **`position_qty` on option fills**: contracts or underlying shares? The app doesn't compute positions from it (A1,
    item 3), so this only matters if that changes. (A1, A4)
13. **Option activity type names**: `OPXRC` or `OPEXC` for exercise, `OPASN`, `OPEXP`, and whether `OPTRD` exists. (A4)

Measured before design, not in parallel with it: 2 (A0's default rate, which starts at 60 a minute), 4 (A3's partial-fill
path), 6 (A5's instance guard) and 12 (A1's bookkeeping). Item 8 is measured at the first market open in A3, not later.
The rest are measured in the phase that uses them.

## Decisions to record (0013, proposed)

1. **Replace on amend.** Alpaca's PATCH returns a new order, and it works for options (the docs show an options example).
   It does not change the type. `OrderService` already follows `replaced_by` (IB plan, Phase 8, item 4). The journal
   links the old and new ids through `order_op.replaces_ref`. A replacement that Alpaca rejects leaves the original order
   as Alpaca has it (it may have filled meanwhile). The router reports the reason and does not change the original's state
   on its own. The router never cancels then places on its own, because the position
   can change between the two steps.
2. **`client_order_id` is `swa-` plus the app's `order_ref`** (a UUID). The prefix is how the app tells its own orders
   from one entered in Alpaca's app, whose UUID client id would otherwise look like ours (code review M4). Each replacement
   is sent with a **new** `client_order_id`, which the PATCH accepts. The journal keeps the chain through the ids, so a
   lookup always finds the order the app sent last.
3. **Ambiguous means Unknown, never resend.** After a POST, PATCH or DELETE, a timeout, a dropped connection, a reset, a
   429, a 5xx, or any reply that is not a documented 4xx with a parseable Alpaca error body (code and message) leaves the
   order Unknown. The router looks it up by `client_order_id`. A "not found" leaves it Unknown until the
   owner resolves it, as the IB plan requires. Nothing is ever resent automatically. Alpaca's own FAQ says the same.
4. **Order updates come only from `trade_updates`, and from the reconcile reads.** The REST reply to a POST is the
   order's first record (Alpaca has accepted it, with its id): its status is the order's first state (`new` and
   `accepted` are Working, `pending_new` is Submitting). This is a deliberate change from the first wording, recorded in
   0013 (code review M1). A 200 on a PATCH is not a replacement: the old order stays PendingReplace until the `replaced`
   event or a reconcile read.
5. **One order lane.** Order traffic (POST, PATCH, DELETE) goes through its own send path with its own token bucket, and
   never through `RequestScheduler`'s retry or de-duplication (IB plan, "Streams first and performance"). Reads (account,
   positions, lookups) use the scheduler, so a quote refresh can't delay an order.
6. **Paper flag by host** (above).
7. **No crossing.** A single-leg order that would take a position through zero (buy 5 to close a short of 2, or the
   reverse) is refused. Each order is either open or close, so `position_intent` is never a guess.
8. **Errors by code.** The router maps Alpaca's numeric codes (`40310000`, `42210000`, `40410000`) to refusals. Only a 4xx
   with a parseable body and a documented code is a refusal; anything else is ambiguous (decision 3). A 429 is never a
   refusal. Messages are shown to the owner but not matched on, because the docs say they can change.
9. **Uncovered short options are refused in the app.** A sell to open a call without 100 shares per contract, or a put
   without the cash to cover it, is refused before it is sent. Alpaca checks these too, and its reject is shown. All other
   approval, funding and expiry checks are Alpaca's. The cover check uses the complete position list and the account's
   cash; if either is not loaded, the order is refused.
10. **Broker-originated orders show as outside orders.** An order with `origin: broker` (expiry exercise or liquidation,
    margin call) is shown in the Orders dock as outside the app, with `broker_reason`. It is never treated as the app's.
11. **Unmapped statuses are Unknown.** Any status not in the table in A3, item 5 becomes Unknown and stays visible until
    the owner resolves it. It is not guessed. The one exception is `done_for_day`, which is shown as ended for the day
    and not counted as unresolved (A3, item 5).

## Phase A0: Foundations (no orders sent)

Goal: the seams exist and the rules are written down. No behaviour changes.

Dependencies: the trading cleanup's Phase 3e (`market::op_problem()`, in `src/market/broker.hpp`) and Phases 4–5 are on
`main`. Phase 6 (the split of `order_service.cpp`) is preferred first, so the Alpaca router doesn't land in the big
file, but it is not required. The router uses only the market layer and `OrderService`'s public API.

1. **Registry entry** for Alpaca gains `account()` and `router()`, next to the data factories. `main.cpp` builds it, as
   for IB. `OrderService` already routes by broker id, so it doesn't change. The router is offered on every platform,
   Linux included, alongside IB.
2. **Capabilities** for Alpaca stock: LMT and MKT, DAY, `preview` false, whole shares, `outside_rth` false,
   `modify_keeps_id` false, `reports_commission` false, `options` false (true from A4), `multi_leg` false.
3. **Order lane**: a small `AlpacaOrderLane` over `market::HttpTransport` that carries POST, PATCH and DELETE only, with
   one token bucket for the trading host. Its rate is a registry setting. Until the limit is measured (Still open, 2), it defaults to 60 requests a minute.
   No retry, no de-duplication. Every send calls `op_problem()` at the write (decision 0011).
4. **Trade updates connection** is a `market::FeedThread` per trading account, with `ReconnectPolicy`. Its inbound events
   go to the GUI thread through ordered hub delivery, as for the other streams. A refused connection puts the account's
   trading into a "blocked: order updates unavailable" state, with the reason.
5. **Settings**: the Alpaca keys from Phase 2 are the trading keys too (same key pair). Settings → Trading lists the
   Alpaca accounts once they are read (A1), greyed out when not seen. Live accounts keep their separate checkbox.
6. **Docs in the same change**: `RUNTIME_MODEL.md` (new owners: `AlpacaAccount`, the trade updates thread, the order
   lane), `docs/decisions/0013-alpaca-trading.md` (the decisions above, as proposed), and `requirements-traceability.md`.
7. **`orm.json`**: no migration is expected. `order_op`, `order_event` and `broker_order_id` already hold Alpaca ids as
   TEXT (IB plan, schema). If A3 needs a column, it gets a migration and an `orm.json` update in the same change.

**Exit:** no behaviour change; the suite is green on Linux, macOS and Windows; decision 0013 is written; `code-reviewer`
and `trading-safety-reviewer` have read the seams.

## Phase A1: Account and positions (read-only)

Goal: the Alpaca account and its holdings are visible, and nothing is sent.

1. **`AlpacaAccount : IBrokerAccount`**. On start and on each reconnect it reads `GET /v2/account` and
   `GET /v2/positions`, and publishes the account and a `Position` list with its generation and a **complete** flag.
   The list is complete only after a full successful read. Until then, nothing counts as a close (IB plan, Phase 8).
2. **Account gates** become `validate()` refusals with a reason: status not active, `trading_blocked` and
   `account_blocked`. Options levels and funding are Alpaca's to check (A2, item 6).
3. **Refresh**: a read after each `trade_updates` event that changes holdings (A3), re-reading positions after each fill. The app
   doesn't compute positions from `position_qty`, whose units on option fills are unmeasured (Still open, 12). A read on a 30 s timer while trading is enabled on the account.
4. **Units**: `Position.avg_cost` for options is per premium point, not multiplied by 100 (the docs' example confirms it).
   The test uses that example.
5. **Portfolio panel** shows Alpaca stock and option positions, labelled with the broker. It is already broker-only, so
   the panel doesn't change beyond the label. `qty_available` is shown, because it limits covered calls.
6. **Status**: `BrokerStatusTopic{"alpaca"}` lists the accounts with their paper flags, and the status bar shows them
   with account numbers masked to the last 3 characters.
7. **Tests**: synthetic JSON for an account, a stock position, a short option, a fractional stock position (shown, not
   tradable in v1), the docs' option position example, and an empty list. A failed read leaves `complete` false.
8. **Restart and reconnect.** Positions kept from an earlier run may be shown, but never as `complete`: a close needs a
   read made since this start. Positions and contracts are re-read after every reconnect, not only on the 30 s timer, so
   that a split or a symbol change overnight is seen before an order is sized (Risks).

**Exit:** on the owner's paper account, the positions match Alpaca's dashboard on Windows, Linux and macOS.

## Phase A2: Contracts and ticket quotes

Goal: the ticket opens on Alpaca orders for stocks and options, and refuses what Alpaca won't trade. No order is sent.

1. **`AlpacaOrderRouter::resolve(Instrument)`** looks up the stock asset or the option contract by symbol (OCC for
   options) through `GET /v2/options/contracts/{symbol}`, caches the result in `broker_contract` by broker and symbol, and
   merges concurrent lookups with `base::InflightMerger`.
2. **Refusals**: not tradable, status not `active`, expired, and a non-standard contract (`size` or `multiplier` not 100,
   or a deliverable other than one equity, as IB plan Phase 8). Each refusal gives its reason, and the ticket shows it.
   The multiplier and size come from the contract record, not a constant.
3. **Tick ladder**: a stock ladder from the sub-dollar and above-dollar rules, and an option ladder from the penny-program
   rule. `ppind` says which contracts are in the penny program. The tier values are measured (Still open, 7). The limit
   spin box steps on the ladder (IB plan, Phase 8).
4. **Quotes**: a stock market order on a live account needs an SIP stream quote that is fresh and not delayed. An IEX or
   delayed feed refuses live market orders, which is already the rule. Options use the OPRA stream (A4).
5. **Mixed case**: an option seen on an IB chain with an Alpaca account resolves by OCC symbol at Alpaca. If Alpaca has
   no matching contract, the ticket refuses with that reason.
6. **Eligibility is Alpaca's, except uncovered shorts.** The app refuses uncovered short options (decision 9) and checks
   nothing else: approval levels, buying power and the expiry cut-off are Alpaca's.
   It sends the order, and Alpaca's reject (code and message) is shown on the ticket and in the Orders dock.
7. **Tests**: resolve on synthetic JSON (stock, standard option, non-standard option, inactive, not found `40410000`);
   the ladder tiers; the mixed-case miss.

**Exit:** on paper, the ticket opens for an AAPL stock and an AAPL option on an Alpaca account. Refusals show their
reasons. No order is sent.

## Phase A3: Stock orders, paper

Goal: stock limit and market orders work on a paper account, including amend, cancel, restart and an ambiguous send.

**When each check can run.** A3 is built after A0–A2. Its tests against the fakes need no market. Its paper checks split
in two:

- *Market closed (now, and any weekend or holiday):* a DAY limit order placed outside hours, which Alpaca is expected to
  hold as `accepted` (measure); cancelling that order; an amend refused while it is `accepted`; the trade stream's auth,
  listen and both frame types; the second-connection refusal (Still open, 6); the lookup after a timeout; restart with an
  order open.
- *Market open (Monday 14 December 2026, 9:30 a.m. ET; confirm against Alpaca's calendar):* fills and `partial_fill`
  (Still open, 4); `position_qty`; a market buy in regular hours; an amend of a live resting order; the replacement race
  (Still open, 5); the activity name for fills (Still open, 3).

Nothing that needs a fill is marked done from a market-closed run.

1. **Place**: `POST /v2/orders` with `symbol`, `qty`, `side`, `type`, `limit_price` (limit only), `time_in_force: day`,
   and `client_order_id = order_ref`. The POST runs only after the journal commit and `op_problem()`. The reply is a
   receipt: state stays Submitting until a `new` or `accepted` event, or a reconcile read, confirms the order.
2. **Ambiguous send**: a timeout, a dropped socket, a 5xx or an unparseable reply sets the op to Unknown. The router
   reads `orders:by_client_order_id`. Found: the order's state is set from it. Not found: Unknown stays, shown in the
   Orders dock with the sources checked. Nothing is resent.
3. **Amend** (PATCH): sends the changed fields with a new `client_order_id`, and the journal records the new id and the full payload before the PATCH
   is sent (the same rule as item 1). The payload is kept for crash recovery and for showing the owner what was sent,
   never for a retry. It is refused while the order is `accepted`, `pending_new`, `pending_cancel` or `pending_replace`, and the
   ticket says which. The response is the new order. The old order is PendingReplace from the PATCH, and `Replaced` (with
   `replaced_by`) only from the `replaced` event or a reconcile read, because Replaced is final in the journal. The
   journal links the two. While the replace is pending, Alpaca reserves buying power for the larger of the two orders,
   and the ticket shows that. If `order_replace_rejected` arrives, the original order stands, with the reason. If Alpaca
   has no order for the replacement (a 404 on the lookup after an unclear PATCH, or a 404 on the PATCH), the replacement
   is Rejected and the pending change on the old order is undone (code review B3).
4. **Cancel** (DELETE): the 204 becomes `PendingCancel`. The state becomes `Cancelled` only from a `canceled` event or a
   reconcile read. `order_cancel_rejected` returns the order to its previous state, with the reason. Cancels are never
   refused by `op_problem()` (decision 0011).
5. **Status stream**: one `trade_updates` connection per account, authenticated and then listening to `trade_updates`.
   The decoder takes both JSON and MessagePack, and both text and binary frames. The router maps each event:

   | Alpaca event | Neutral state |
   |---|---|
   | `new`, `accepted`, `pending_new` | Working (`accepted` and `pending_new` also count as Submitting until `new`) |
   | `partial_fill` | PartiallyFilled, with an `Execution` from `execution_id` |
   | `fill` | Filled, with an `Execution` from `execution_id` |
   | `canceled`, `expired` | Cancelled (`expired` keeps `expired` as the raw status) |
   | `rejected` | Rejected |
   | `replaced` | Replaced, following `replaced_by` |
   | `pending_replace` | PendingReplace |
   | `pending_cancel` | PendingCancel |
   | `order_replace_rejected`, `order_cancel_rejected` | the previous state, with the reason |
   | `done_for_day` | Unknown, shown as "ended for the day by Alpaca" and not counted as unresolved in the Orders dock. The raw status is kept. Revisit once measured (Still open, 8). Every unfilled DAY order reaches this, so it must not look like a fault |
   | anything else, including `held`, `stopped`, `pending_review`, `suspended` and `calculated` until measured (Still open, 8) | Unknown, visible, never guessed |

   Executions are merged by `execution_id` (the journal already does that). Events can arrive out of order, for example
   `replaced` before the new order's `new`, so the state machine accepts either order.
6. **Reconcile** after each connect and at start: open orders, closed orders since the last reconcile (bounded), the
   fills since then (`activities`, Still open, 3), and positions. Each source's retention is recorded in 0013.
7. **Outside orders**: `trade_updates` covers every order on the account, so orders entered in Alpaca's own app or
   website show in the Orders dock as "outside the app". They are read-only, as in TWS. Orders with `origin: broker` show
   their `broker_reason` (decision 10).
8. **Stock market orders** are regular session only, and use `price_for(side, Strict)` on live accounts.
9. **Tests**: `FakeHttp` for POST, PATCH, DELETE and the lookups. A `FakeAlpacaTradeStream` (a local `QWebSocketServer`,
   as the data fake is) for event sequences: partial then fill; a duplicated fill; `replaced` before `new`; a replacement
   rejected because the original filled first; a refused second connection; a drop mid-order that reconciles; a status
   outside the table (goes to Unknown). The broker conformance suite runs `AlpacaOrderRouter` over both fakes.

**Exit (owner, paper, Windows, Linux and macOS):** buy 1 share with a limit order; amend the price; cancel; buy at
market in regular hours; sell to close. Restart while an order is working: the state matches Alpaca. Kill the app
during the POST: the order shows Unknown and then resolves through the lookup, with no second order sent.

## Phase A4: Single-leg option orders, paper

Goal: option limit and market orders work on paper, with the same rules as IB's option orders and Alpaca's approval
levels.

1. **Contract**: the OCC symbol from the contract record. The multiplier and the size come from the contract (100 for
   standard), never from a constant.
2. **Position intent** is derived from the position list, and is always sent:
   - flat, or adding to the same side → `buy_to_open` or `sell_to_open`;
   - reducing or closing → `buy_to_close` or `sell_to_close`, and only up to the held quantity (decision 7, no crossing).
   If the list is not complete, a closing order is refused and no intent is guessed. Alpaca infers the intent too and
   rejects a mismatch (`42210000`), so a mismatch never reaches the market.
3. **Options rules**: whole contracts of at least 1; limit and market; DAY only; market orders in regular hours only
   (Alpaca rejects them outside market hours). The option quote is an OPRA stream quote that is fresh.
   `market::BlackScholes` is not used for orders. The spread is a notice, never a block (IB plan, Phase 8).
4. **Eligibility is Alpaca's, except uncovered shorts.** The app refuses an uncovered short option before sending (decision
   9: a call needs the shares, a put needs the cash). Approval levels, buying power and expiry are Alpaca's. The option
   rules on the app side are this item and item 2: a close is never sent beyond the held quantity. Level 3
   spreads are out of scope.
5. **Expiry day**: Alpaca's 3:30 p.m. ET cut-off on new openings is left to Alpaca's reject. The app doesn't duplicate it.
6. **Amend** is offered for options. The PATCH is documented for options, with a limit price example. The
   partly-filled rule is measured (Still open, 10).
7. **Expiry and assignment** change positions without an order. Exercise and assignment are shown after a reconcile as
   outside changes, with their activity type (`OPXRC` or `OPEXC` for exercise, `OPASN`, `OPEXP`; Still open, 13). The owner must read them. Handling them in the
   app is out of scope.
8. **Trading entry points** now appear whenever any order router is connected, so Linux shows them with Alpaca, and with IB where IB is connected.
   This is a deliberate change: the IB plan hides them "with Alpaca data only", and this plan replaces that rule.
9. **Tests**: position intent for every case, including a zero-crossing refusal and an incomplete list; the option ladder;
   the stale OPRA quote refusal; the error mapping by code, with Alpaca's reject shown; the conformance suite's option cases.

**Exit (owner, paper):** buy 1 call with a limit order; amend it; cancel; market buy to open in regular hours; sell to
close. The covered-close rule from IB Phase 8 holds on the Alpaca account unchanged. A covered call on held shares is
accepted, and an uncovered short call is refused by the app before it is sent, with the reason shown (decision 9).

## Phase A5: Gates, multiple brokers and live readiness

Goal: the order path is proven on Alpaca and runs beside IB, and live trading is ready for the owner's review.

1. **Dispatch gate** (IB plan, Phase 8): no new order or amend is sent after an account or session switch, a lost
   quote, a reconnect, an expired confirmation, or a limit exceeded in the queue. While the order-updates stream is down and its reconnects have run out, no order is
   sent. Trading resumes only after a successful reconnect and a reconcile that finds no missed fills.
2. **Crash gate** (kill and restart): after the journal commit, after the POST, and after a fill but before its local
   commit. Each case: no duplicate order, no lost known fill, and no unresolved order disappears. Repeated on the Mac
   mini, where process termination and SQLite locking differ.
3. **Both brokers at once**: an IB account and an Alpaca account trade in the same session, each through its own router
   (IB plan, "Orders go to the broker that owns the account").
4. **One trading instance per Alpaca account, enforced by the app.** Trading takes a lock file per account in the data
   folder. A second instance that finds the lock held blocks trading on that account, with the reason. A stale lock left by
   a crash is detected by its process id. Alpaca's refusal of a second `trade_updates` connection, if it happens (Still
   open, 6), is a second signal and not the mechanism. Without the guard, the second instance would show the first's
   orders as outside orders, and a close could be sized against a stale position. A local lock can't see a second
   machine, so the owner runs one trading instance at a time across machines, and Still open 6 is the only check there.
   Still open 6 is measured before this design is frozen. Documented on the Brokers page, and tested: lock held, and
   stale lock after a crash.
5. **Sleep and network**: on the Mac mini, sleep with a working paper order, wake, and check that the order's state
   matches Alpaca after the reconnect. The stream and reconcile resume without a duplicate.
6. **Reviews**: `trading-safety-reviewer` and `code-reviewer` on the whole order path, and `qa` for the gates.
7. **Live readiness** (owner, no order sent): a read-only check on the live login confirms the host classifies as Live,
   the account's status and options level, and that the SIP and OPRA feeds are real-time. Then the owner signs off by
   setting `live_signed_off=true` in `trading.ini` in the data folder. The app reads it and never writes it (IB plan,
   Phase 8, item 9). The live checkbox per account stays off by default.
8. **Docs**: STATUS rows for A0–A5, 0013 "as built", the Still open results in 0013, and the traceability file.

**Exit:** all gates pass on Windows, Linux (Alpaca, and IB where connected) and macOS. Paper results are recorded. Live stays unavailable
until the owner's sign-off.

## Owner decisions (answered 2026-12-12)

1. **Approval levels, buying power and expiry: Alpaca decides. Uncovered shorts: the app refuses them.** The owner doesn't
   want the app to check approval levels, buying power or the expiry cut-off. The app does refuse uncovered short options
   before sending (decision 9). It was amended on this point after the first answer, and the owner asked for the check
   to be kept. Everything else goes to Alpaca, and its reject is shown. Level 3 spreads stay out of scope.
2. **A3 while the market is closed: yes, in part.** A3 is built after A0–A2. Its fake-server tests run any time. Checks
   that need a fill wait for the open on Monday 14 December 2026 (see A3, "When each check can run").
3. **Linux: both brokers.** IB stays supported on Linux, and the Alpaca router is offered on Linux as well. The IB plan's
   open question on how Linux reaches TWS or Gateway (local or over a protected connection) is still open there and
   needs updating in that plan.
4. **Pattern day trader: accepted.** Alpaca's reject text is shown. The app doesn't predict or work around the rule. For margin accounts the operative rule is FINRA's intraday-margin rule, not fixed day-trade counts, and the app writes no PDT numbers into code.
5. **Fees.** The order API reports no commission. The fee schedule is written in 0013 for the record. The app doesn't
   compute fees (the IB plan's `reports_commission` = false).

## Risks

- **Still open items.** Each one is measured before its phase is done. If a result contradicts this plan, the plan changes
  before the code does.
- **Two instances, one account.** Trade updates are refused for the second one (A5, item 4).
- **Event order.** Replace and fill events can arrive out of order, and a replacement can be rejected after the original
  fills. The state machine handles both, and the tests cover them (A3, item 9).
- **Exercise, assignment and broker liquidation** change positions without an order. They show after a reconcile, with
  their reason, and the owner must read them (decision 10).
- **Buying power while a replace is pending** can refuse a later order. The ticket shows the reserved amount.
- **Rate limits.** The order lane has its own bucket, so reads can't starve orders. The limit itself is still unknown
  (Still open, 2).
- **Messages change.** Alpaca says error messages can change without notice, so the router matches on codes only.
- **Live trading** is a separate step. Nothing in A0–A4 enables it.

## Later (not in this plan)

- Stop, stop-limit and trailing orders; brackets and OCO; multi-leg (`mleg`) strategies. Options stop and stop-limit
  orders are documented, so they can be added to A4 later.
- GTC and extended-hours orders; fractional and notional orders. GTC is documented for options.
- Option exercise and do-not-exercise requests, and assignment handling.
- Option contract charts (IB plan, "Future phases").
- Execution-quality comparison between IB and Alpaca fills, as part of the IB plan's Phase 9 evidence.
