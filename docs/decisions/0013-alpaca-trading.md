# 0013: Alpaca trading (stock and single-leg options)

Status: accepted for phases A0 and A1; A2, A3 (#49) and A4 (#63) are built against the fakes, and their owner checks are open. A5 is
not started. Decisions 1–11 below are the plan's, as proposed in
`docs/alpaca-trading-plan.md`; the status notes say when each one takes effect. Recorded as built at the end of each phase.

## Context

Alpaca's data is already in the app (Phases 2–3 of the IB plan). The Linux owner has no TWS or IB Gateway, so Alpaca is
the only broker for orders there. The IB plan's order path (`IOrderRouter`, `IBrokerAccount`, `OrderJournal`, the state
machine in `OrderService`, the write-time check in decision 0011) is broker-neutral. This decision adds an Alpaca account
and an Alpaca router to that path and does not change the path.

The Alpaca facts these decisions rest on were checked against Alpaca's public API documentation on 2026-12-12. Points the
docs do not settle are listed in the plan under "Still open" and are measured on a paper account before the phase that
needs them.

## Decisions

1. **Replace on amend.** Alpaca's PATCH returns a new order with a new id. Its type can't change. The router never cancels
   and then places on its own. A replacement Alpaca rejects leaves the original as Alpaca has it, which may be filled by
   then; the router reports the reason. *(A3)*

2. **`client_order_id` is the app's `order_ref`** on the first order. Each replacement is sent with a new
   `client_order_id` (the op's UUID). The journal records the new id and the payload before the request is sent. *(A3)*

3. **Ambiguous means Unknown, never resent.** After a POST, PATCH or DELETE, a timeout, a dropped connection, a reset, a
   429, a 5xx, or any reply that is not a documented 4xx with a parseable Alpaca error body leaves the order Unknown. The
   router looks it up by `client_order_id`. A "not found" leaves it Unknown until the owner resolves it. Nothing is resent
   automatically. Alpaca's own timeout guidance says the same. *(A3; the lane (A0) never retries)*

4. **Order updates come only from `trade_updates`.** The REST reply to a POST, PATCH or DELETE is a receipt, not a state
   change. Reconcile reads are the other source. *(A3; the trade-updates connection exists from A0)*

5. **One order lane.** POST, PATCH and DELETE go through `AlpacaOrderLane`: its own transport and token bucket, no retry,
   no de-duplication, and `op_problem()` at the write. Reads (account, positions, lookups) go through the REST scheduler.
   *(Lane: A0. Reads: A1. Lookups: A3.)*

6. **Paper flag by host.** `paper-api.alpaca.markets` is paper, `api.alpaca.markets` is live, and any other host is
   unknown, which refuses trading. The flag reaches `BrokerStatusTopic{alpaca}` through the live provider, the topic's
   only publisher. *(A0 for the mapping; A1 for publication)*

7. **No crossing.** A single-leg order that would take a position through zero, or close more than is held, is refused.
   *(A4)*

8. **Errors by code.** Only a 4xx with a parseable body and a documented code is a refusal. A 429 is never a refusal.
   Messages are shown to the owner and never matched on. *(A0 for the mapping; used from A3)*

9. **Uncovered short options are a warning in the app** (amended by the owner on 2026-12-14; it was a refusal). A sell
   to open a call without 100 shares per contract, or a put without the cash to secure it, shows a warning that must be
   acknowledged before the order is sent. So does a stock sell that would leave a short call uncovered. The cover is
   netted: shares less those already covering short calls and in working stock sells; cash less what already secures
   short puts and working sell-to-open puts (not `options_buying_power`). If the positions or the cash aren't loaded, the
   warning says that cover could not be checked. It is a generic order-service check, shown for every broker (IB
   and the demo too). All other approval, funding and
   expiry checks are Alpaca's. *(A4)*

   **Short stock is a setting** (owner, 2026-12-31): Settings → Trading, "Allow short stock orders"
   (`trading_allow_short_stock`), for every broker, off until the owner switches it on. While it is off, a stock sale that
   closes nothing is refused (`short.stock`): with nothing held, with a short already held, or while the positions aren't
   loaded, when it can't be told from a short sale. That includes a bracket's sell entry and a change to a working short
   sale, which can still be cancelled. Buying back a short, a held short's exits, and options aren't affected.

10. **Broker-originated orders show as outside orders.** An order with `origin: broker` (expiry, margin call) is shown as
    outside the app, with its `broker_reason`. *(A3)*

11. **Unmapped statuses are Unknown.** A status or event the table in the plan doesn't map becomes Unknown and stays
    visible until the owner resolves it. The one exception is `done_for_day`, which is shown as ended for the day and is
    not counted as unresolved. *(A3)*

## Phase A0 and A1 as built

- In A0 the router refused every order. It was built out in A2 (contract lookups) and A3 (stock orders); those sections
  say what it does now. The points below describe A0 and A1 as built.
- `AlpacaOrderLane` and `AlpacaTradeStream` exist and are tested. In A0 nothing started the stream. From A3 the first
  reconcile, or a place or amend that finds it down, starts it.
- `AlpacaAccount` reads `GET /v2/account` and `GET /v2/positions` through the REST scheduler. `PositionsTopic{alpaca}` is
  complete only after both reads succeed. A failed read leaves the list incomplete, and `held()` returns nothing for it.
- The account is read again when the broker account starts. Positions are never treated as complete from an earlier run.
- `HttpTransport::send()` carries method and body for order traffic. `FakeHttp` in the tests records it.
- `alpaca::trading::paper_of_host()` maps the host to the paper flag.
- The account reads once when started. While trading is on for the account (Settings → Trading), it re-reads every 30
  seconds; with trading off it does not poll. `main.cpp` pushes the switch into each account (`IBrokerAccount::set_trading_enabled`)
  when Settings changes and on each positions publish, since the account number is known only after the first read. The
  number is kept across failed reads, so a failed read cannot switch the refresh off for good.
- Positions carry `qty_available` as `market::Position::available` (empty for IB). The portfolio panel shows it in an
  "Available" column after Qty.
- The router's blocked reason applies the account gates (plan A1, item 2): an account not read yet, a status other than
  ACTIVE, or trading or account blocked. Each gives its reason.
- Not yet built, in A1's own list: re-reading positions after each trade-updates reconnect. The stream is not started
  until A3, and the router will call `reload()` from its connection handler then.

The lane's default rate is 60 requests a minute until the trading limit is measured (plan, Still open 2).

## Phase A2 as built (contracts and ticket quotes; no orders)

- **Lookups.** `AlpacaOrderRouter::resolve` reads `GET /v2/assets/{symbol}` for a stock or ETF and
  `GET /v2/options/contracts/{symbol}` for an option, by OCC symbol. A mixed-case option seen on another broker's chain
  resolves the same way (plan item 5). A 404 refuses with "Alpaca has no contract or asset with the symbol …".
- **Cache.** The record goes to `broker_contract`, keyed by (alpaca, symbol), and is used for a day. Lookups for one
  symbol share one request (`base::InflightMerger`). Only a record or a 404 is answered; a failed request refuses the
  order with the request's reason and is never stored (so a transient error can't leave a wrong cached answer).
- **Refusals, worked out at each lookup.** Not tradable; status not `active`; an option that expired before today
  (an option expiring today is tradable until the close); a non-standard option (size or multiplier not 100, or an
  adjusted root). The stored record holds the raw facts only, so a cached row can't outlive its own expiry.
- **Deviation: the deliverables check.** The plan (item 2) reads `deliverables` from the list call. The single-contract
  endpoint doesn't return them, and the app uses the list call only for the chain. A non-standard contract is therefore
  caught by `size`, `multiplier` and the adjusted root, which is the same rule the chain uses. A contract whose
  deliverables differ while `size` and `multiplier` stay 100 would pass: check on paper before a live order.
- **Tick rules (plan item 3, still open 7).** Defaults set from the exchange rules: stock $0.0001 below $1 and $0.01 from
  $1; option $0.05 below $3 and $0.10 from $3; penny program ($ppind) $0.01 below $3 and $0.05 from $3. These are not
  measured. The ticket uses them through `BrokerContract::ladder`.
- **Quotes (item 4).** `market_order_feed_ok(feed, paper)`: a live account needs the `sip` feed; paper accepts any feed.
  Phase A3 calls it at the write (see "Phase A3 as built"). Freshness stays with the order service's existing
  quote-age rule.
- **Eligibility (item 6).** The uncovered-short check is an order-time check, so it lands with options (A4). Phase A2
  sends no order, so there is nothing to refuse yet beyond the contract refusals above. Everything else is Alpaca's.
- **Feature.** The Alpaca entry now provides `Orders`, so the ticket can use its router. `preview` is still refused
  (`capabilities().preview` is false; the plan doesn't require it).
- **Not done in A2.** The on-paper check (the ticket opens for an AAPL stock and an AAPL option, and refusals show their
  reasons) needs the owner's paper keys. The demo app's ticket hasn't been checked against this router.

## Phase A3 as built (stock orders on paper; no owner check yet)

Built against the fake order book (`FakeOrderBook` in `tests/app/test_alpaca_trading.cpp`: its own WebSocket server for the
trade updates, an in-memory book for the REST writes and reads). The suites run against it; nothing here has touched a real
Alpaca account.

- **Place (items 1, 2).** `POST /v2/orders` with `client_order_id` = the app's order ref, `day` time in force, `limit` or
  `market`. A definite refusal (4xx with an Alpaca code) rejects the order at once, with Alpaca's reason, source `error`.
  An unclear answer (5xx, timeout, lost connection) is never resent: the router looks the order up by client id
  (`GET /v2/orders:by_client_order_id`) and publishes what it finds, or an Unknown order when Alpaca has none.
- **Amend (item 3).** `PATCH /v2/orders/{id}` with the new qty and limit and the same client id. Alpaca replaces the order
  under a new id, so the new order is published from the reply, and the old order stays PendingReplace until the `replaced` event or a reconcile read says Replaced (review M1, B3). A
  refused PATCH leaves the order as it was: a warning-only change refusal with the reason, and the replacement order is
  Rejected. A 200 marks the old order PendingReplace only; Replaced comes from Alpaca's `replaced` event (the stream) or a
  reconcile read, because Replaced is final in the journal. An unclear PATCH is looked up by the new ref. A cancel or
  amend with no broker order id yet is refused before any request: `DELETE /v2/orders/` would be Alpaca's cancel-all.
- **Cancel (item 3).** `DELETE /v2/orders/{id}`: 200/204 gives PendingCancel ("Cancel sent to Alpaca."); the final Cancelled
  comes from Alpaca's `canceled` event or a reconcile read. A refusal is a warning-only cancel refusal.
- **Status events (item 4), and one deviation.** `accepted` maps to **Working**, not Submitting as the plan's table says.
  `OrderService` times out any order still Submitting, PendingReplace or PendingCancel after 10 s, and an accepted order
  would then turn Unknown although Alpaca has it. `new` is Working too; `pending_new` is Submitting. Other statuses map as
  the plan says, and any status outside the table is Unknown with its name in the message (never guessed).
- **done_for_day (item 5).** Published as Unknown with the message "Ended for the day by Alpaca. Not filled; not counted as
  unresolved.", and `OrderService::track_unknown` leaves such orders out of the unresolved count. The state stays Unknown:
  there is no neutral "ended" state, and adding one is not needed for A3.
- **Reconcile (item 6).** Three reads on each reconnect: open orders (`source` `open_order`), closed orders since the last
  reconcile less a minute (or three days back on the first run; `completed_order`), and the FILL activities. Fills already
  published from the stream are skipped by execution id. The stream starts on the first reconcile, or when a place or amend finds it down (`write_gate`). `last_reconcile_` is
  set only when all three reads succeed.
- **Outside orders (item 7).** Orders the app didn't place (no `swa-` prefix on the client id) are published with `app_owned` false,
  their details filled in, and the order service keeps them read-only.
- **Live market orders (item 8, the feed rule from A2 item 4).** A live market order is refused at the write when the
  account's feed isn't `sip`. The check runs in the order lane, so nothing is sent. Paper takes any feed. The session rule
  (regular hours only) and the fresh-quote rule are `OrderService`'s generic checks and apply to every router.
- **Generation.** An op prepared on an earlier connection generation is refused and nothing is sent. The generation rises
  each time the trade-updates stream comes up or drops.
- **A fix found by the suite.** A reply still pending in the lane or the scheduler when its router was destroyed ran on
  freed memory (a crash in the full suite, not in the Alpaca-only run). Every reply callback that touches the router now
  holds a weak reference to a liveness token (`alive_`) and returns at once once the router is gone.
- **Tests.** `[alpaca][trading]`: 50 test cases, including the broker conformance suite run against the Alpaca router over
  the fake book, and the router cases (place, unclear place, refused place, cancel, amend, refused amend, fill once, outside
  order, stale generation, reconcile, IEX live market order, status table, event mapping, body fields). The `[trading][counts]`
  case for done_for_day is in `test_trading_fixes.cpp`. Full `ctest -LE perf` is green.
- **Found in the A3 safety review and still open.** (1) Closed-orders reconcile filters by submit time, so an order
  placed before the last reconcile and ended while the stream was down stays Working until a restart. Fix: look up each
  working or Unknown order by id. (2) Cancel is refused when the router is blocked or the account isn't read
  (`OrderService::account_refusal`, `broker.blocked`). Cancels should still go through; the existing test
  `test_trading.cpp` "a blocked router refuses it" asserts the opposite, so changing it needs the owner's decision.
  (3) A dashboard order with a UUID client id is still app-owned for `OrderService`; a prefix on the app's refs would
  settle it. (4) A position reload on stream listen and after a fill (A1 items 3 and 8) isn't wired yet. (5) A
  replaced event's `replaced_by` has no order ref, which can wipe the old-to-new link. (6) `done_for_day` blocks a
  same-side order and holds quantity in the netting, not only the count. (7) Writes use the 60 s default timeout; an
  unclear send is looked up only after that. (8) The fills read takes one page of 100.
- **Not measured (owner's paper checks).** Plan Still open 1 (duplicate client_order_id), 2 (trading rate limit), 4
  (partial_fill execution id), 5 (replace race), 6 (second connection refusal), 8 (held and stopped statuses) and 3
  (activity fields).
- **Fills are counted by cumulative quantity (Still open 3).** A fill is published only when its order's cumulative
  quantity passes what was already published, whichever source (stream or FILL activity) reports it first. Both carry
  the cumulative quantity (the stream as `filled_qty`, the activity as `cum_qty`). Since the review, `OrderService::on_execution` also drops an execution whose cumulative quantity the order already holds, so this holds across a restart too (see "Review fixes"). It holds whether or not Alpaca's
  activity id matches the stream's execution id. Where a record has no cumulative quantity, the id is the fallback, and
  `seen_execs_` only covers this session. The owner's paper check must confirm the `cum_qty` field on FILL activities.
- **Stream gate.** A place or an amend waits for the trade-updates stream: when it is down, the write is refused with
  "not connected yet" and the stream is started. Cancels are not gated by it.
- **Outside orders carry their details always,** because a dashboard order can have a UUID client id that reads as
  app-owned. Whether `app_owned` is right for those orders is still open (see below).
- **Not done in A3.** No stream gate until A5. The ticket's market-order path has not been checked on a real screen against
  this router. The on-paper exit check (owner): buy 1 share limit, amend it, cancel it; buy a market order in regular
  hours; sell to close; restart with an order open; kill the app during a POST. Nothing is committed.

## Review fixes (code review of A0 to A3, `docs/alpaca-trading-code-review.md`)

The review was checked against the code before anything changed. Some of its claims were confirmed as written; a few were
corrected, and those corrections are recorded here because they change what the fix has to do.

**Fixed, with tests:**

- **B1, fills counted twice after a restart.** `OrderService::on_execution` now drops an execution whose cumulative
  quantity the order's held executions already cover (no `corrects`, a new exec id). Correction to the review: the journal
  writes `cum_qty` but does not read it back, so the check compares with the sum of the held quantities instead. The
  router's per-session watermark stays as a first filter. Applies to IB too (IB sets `cum_qty`; its suite passes).
  Test: `a fill the order already holds under another id is not counted again`.
- **B2, trading coupled to the market-data stream.** Alpaca's `BrokerStatusTopic` is published by the live provider, so
  its `connected` state is the data stream's. New `IOrderRouter::status_gates_trading()` (default true; Alpaca returns
  false). `OrderService` skips the `state == connected` requirement in `account_refusal` and `positions_complete` when it
  is false. The account gates and the trade-updates stream gate still apply. IB is unchanged. Test:
  `a router whose trading is gated by its own checks is not refused by its status topic`.
- **B3, an ambiguous PATCH can leave the old order PendingReplace.** Correction to the review: in replace mode (Alpaca)
  the old order has no `pending_amend`, so the wedge the review describes (the `pending_amend` branch) happens for
  in-place amends only. For Alpaca, the reconcile's open-orders read already moves the old order back to Working. What was
  missing is the unwind when the replacement is Rejected: `on_update` now undoes the pending change on the order it
  replaces (`undo_pending`). Lookup after an unclear PATCH: a 404 means the replacement never took effect, so it is
  Rejected. No ack timer is armed on the old order: a timer would turn an order that may still be pending at Alpaca into
  Unknown. Test: `a replacement the broker never took undoes the pending change on the order it replaced` (demo in
  replace mode), and the router's `an unclear amend whose replacement Alpaca never made is Rejected`.
- **M1, the reply as state.** Kept, and documented: a 200 with an order is Alpaca's acceptance, so its status is the
  order's first state (Working for `new`/`accepted`). The old order's state never comes from the reply. The plan's item 4
  says the same now.
- **M2, a refused cancel or amend became Working.** A 404 (Alpaca has no such order) on a cancel is Unknown, not a warning,
  and the lookup by client id runs. A 404 on an amend makes the old order Unknown and the replacement Rejected. Tests:
  `a cancel of an order Alpaca doesn't have is Unknown`, `an amend of an order Alpaca doesn't have is not made`.
- **M3, `replaced_by` wiped.** `OrderService` keeps the link it set at send time; a `replaced` event without a ref no
  longer overwrites it (`order_service.cpp`, the replaced branch).
- **M4, a dashboard order with a UUID client id was app-owned.** Every client id the app sends is now `swa-` plus the ref
  (`wire_client_id`). `is_app_order_ref` requires the prefix and a UUID after it. An order without the prefix is outside
  the app and keeps its client id as its ref. The router's lookups and body fields use the prefixed id. Plan item 2 says
  the same now. Test: `an app order ref is a UUID; the order bodies carry the fields Alpaca takes` (updated), and the
  fill-mapping test uses the prefixed id.
- **M5, writes before the reconcile.** `reconciling_` is set when the stream comes up and cleared only by a reconcile
  read that succeeds. A failed read keeps writes blocked, with the reason. The write gate says so.
- **M8, positions not re-read.** The account reloads when the stream comes up and after each new fill (A1 items 3 and 8).
  Test: `a fill reloads the positions, as the account does on reconnect`.
- **Minor 2 and 14.** A refused trade-updates connection says it is refused (not "connecting"), since the stream is never
  retried. Place, amend and cancel writes time out after 10 s, not the lane's 60 s default. The ack timer still fires
  first, and a late reply after it can only move the order along an allowed path.
- **Minor 7.** A contract whose size the API omits is not standard (it was). Refused as "size unknown".
- **Minor 10.** The registry test's comment corrected.
- **Cancel or amend with no broker id** was already refused (the first A3 review). Still refused, with a message.

**Not changed, and why:**

- **M6, a `done_for_day` order can't be cancelled from the ticket.** This is the owner's call: `validate_order` refuses
  every op on an Unknown order, which is the Unknown contract. Recommendation: leave it. Alpaca has ended the order, so a
  cancel would be refused anyway; the dock's resolve button is the exit, and the ticket should say why. Needs the owner's
  decision.
- **Cancel refused by a blocked router** (the first A3 review, item 8; the review's item 8 is the same point). The rule is
  in `OrderService::account_refusal`, and `test_trading.cpp` "a blocked router refuses it" asserts it. Changing it
  changes a rule the suite states on purpose, so it waits for the owner's decision.
- **Closed-orders reconcile by submit time (review B3's second half, minor 9).** An order placed before the last
  reconcile and ended while the stream was down is still invisible to `after=`. The fix is a lookup by id for each
  working or Unknown order. Not done: it needs the set of such orders, which after a restart only the journal knows.
  Open, and it is the next item on A3.
- **Minor 1 (the lane rate as a registry setting), 3 (a fill without an execution id: log it), 4 (an unparseable qty),
  5 (non-market types map to Limit), 6 (a non-standard option's multiplier is 100 in positions), 8 (the fills read is one
  page of 100), 12 (binary frames in the fake), 16 (quantities go stale with trading off).** Each is small. They are left
  open rather than rushed: 8 has to be fixed before any live use, and 6 needs the contract's multiplier carried into the
  position. 12 and 13 are test gaps; the reconcile test already covers a fill the stream missed.

**The test count** after these changes: `[alpaca][trading]` has 54 cases, and the trading suite (`[trading]`) passes
with the new OrderService cases. The owner's paper checks are unchanged: none has been run.

## Phase A4 as built (single-leg options on paper; no owner check yet)

Built against the fakes (the fake order book, the scripted TWS and the demo broker). Nothing here has touched a real
Alpaca account. The plan's A4 section was brought up to date first (2026-12-14), with the owner's decisions 6 to 9.

- **Open or close (item 2).** `market::OrderRequest` carries a `PositionEffect` (Unset, Open, Close). `OrderService` decides
  it in `confirm` with the covered-close rule (`position_effect`, through `close_check`): an order against a complete
  position on the other side that fits in `available_to_close` closes, anything else opens. The hash pins it, and
  `submit` refuses the op if it would be decided otherwise then ("Whether the order opens or closes a position changed
  since you confirmed"). An amend keeps its order's, because Alpaca's PATCH takes no intent. The journal writes it in the
  request JSON when decided; older payloads read back as unset. It is decided for every broker; only Alpaca sends it.
- **The router (items 1 to 3).** `capabilities().options` is true. `place_body` adds `position_intent` for an option
  (`buy_to_open`, `sell_to_open`, `buy_to_close`, `sell_to_close`). An option op with no intent is refused at the write,
  so Alpaca never infers one for the app. A live option market order needs the `opra` feed (`market_order_feed_ok` with
  `option`); Basic's `indicative` feed refuses it at the write. Paper takes either.
- **Decision 7 (no crossing)** needed no new code: `validate_order`'s covered-close refusal (`close.over`) already refuses an
  order that would take a position through zero, for every router.
- **Decision 9 (item 4), as the owner amended it.** `OrderService::cover_issues`, for every broker, gives warnings to
  acknowledge (the ticket's existing "Acknowledge" box):
  - `cover.call`: a call sold to open needs 100 shares a contract from the shares held, less those covering short calls
    held, calls being sold to open, and working stock sales.
  - `cover.stock`: a stock sale that would leave fewer shares than the short calls (held and being sold) need.
  - `cover.put`: a put sold to open needs strike × 100 a contract from the account's cash (`AccountSummary::cash`), less
    what secures the short puts held and the puts being sold to open. Not `options_buying_power`.
  - `cover.unknown`: the positions aren't complete (a short option), or the cash isn't read (a short put). A stock sale
    with incomplete positions gets only the existing positions notice.

  An option's root is its underlying. Open orders count as in the covered-close netting (working, pending, or Unknown and
  unresolved), at the larger of their quantity and an unconfirmed amend's, less what has filled, plus what any order filled
  after the position list's time. Outside orders count: an outside order carries only its code, so an OCC code makes it
  an option, and an outside option sale (no intent) counts as an opening, which can only add a warning. Whether an order
  closes is decided afresh for the check, not from an amended order's pinned intent.
- **Carried from A3, fixed.** (1) The closed-orders read goes by submit time. The router now keeps `open_refs_`, the app's
  orders not yet ended, from what it publishes and from `IOrderRouter::watch_orders`, which the order service calls
  with its open app orders before each reconcile. Any of them that neither order read returns is looked up by client
  order id in the same pass (source `order lookups`); a failed lookup fails the pass, so writes keep waiting. (2) The
  fills read takes every page (`read_fills`: `direction=asc`, 100 a page, the next after the last id). Past 100 pages the
  reconcile fails rather than read on.
- **Item 8 (entry points)** was already built (review M7). **Item 1's exception stays open:** option positions still
  show a multiplier of 100 (minor 6); the account has no access to the contract cache, and non-standard contracts are
  refused, so it is display only.
- **Conformance (item 9).** `broker_conformance.hpp` gains an option case: resolve (tradable, standard, multiplier 100),
  place to open, amend the price (kept or replaced, as the capabilities say), cancel. It runs on the demo broker in both
  amend models, IB over the scripted TWS, and Alpaca over the fake book.
- **Review fixes** (code review and trading-safety review of the first build, 2026-12-14; nothing was blocking):
  - **The intent is never guessed** (decision 7). A broker whose capabilities say `position_intent` (Alpaca) gets no new
    option order while its positions aren't loaded (`intent.positions`), or while a fill on the contract is newer than
    the position list (`intent.fill`). The first build guessed an open there, so selling calls just bought, before the
    positions reloaded, could have gone as `sell_to_open`. The plan's "positions not complete" rule is changed back.
  - **Outside option orders** now count in the cover sums (above); they were left out because their kind stays Stock.
  - **An amended close** whose position has gone is checked for cover (it skipped the check on its pinned intent). Since
    2026-12-31 it is refused instead (`close.only`), stock or option, on every broker: an order placed to close can't be
    changed while its position is gone, turned round or not loaded. A stock's was counted as opening and sent. An outside
    order has no recorded intent and is still decided afresh.
  - **The open-or-close check at the send** applies to option orders only; it refused IB and demo stock orders for no
    reason. Since 2026-12-31 one stock case is refused too: an order confirmed to close whose position has gone or turned
    round by the time it is sent, which would open one. It needs the loaded positions to show that. With them not loaded,
    or for an order confirmed as opening that would now close, the order is still sent.
  - **Lookups:** the order service gives the router its open orders when the router is added, so the router's own first
    reconcile after a restart covers the journal's orders. Orders still being sent are left out, and a "not found" is
    dropped for an order published since the pass began (it could mark a just-sent order Unknown). An order already
    Unknown isn't published again, and only the current account's orders are looked up. A failed lookup no longer fails
    the pass, so one order can't hold every write back; the order keeps its state and the next reconcile looks again.
    A fill of an order found only by its lookup takes the order's ref (the fills now wait for the lookups).
  - **Fills paging:** a full page that ends without an id fails the read instead of ending it early; the cap's message
    says "at least".
  - **Not changed** (minor, noted): a cash change after the send doesn't re-check `cover.put` (a warning only; Alpaca
    checks); an acknowledgement is kept per code when the quantity grows; a pending Alpaca replace counts twice
    (conservative); pre-A4 and outside sales count as openings; a class share whose OCC root differs from its ticker
    (BRK.B, BRKB) shows no shares held.
- **Owner's first paper trial (2026-12-14), two fixes.** 10 puts bought, then sold to close 30 s later: the ticket
  showed "short put not secured by cash" first. The sale itself went as a close (journal: `effect` close, filled).
  - **A position read that predates a fill.** The account stamped each list with the time it arrived, and the order
    service takes a list stamped after a fill to include it. A read already under way when the fill came, or Alpaca's
    positions lagging its fill event, gave a list without the puts stamped after the fill: the sale looked like an
    opening, and the `intent.fill` refusal didn't hold. Now the list is stamped with the time its read was sent, and a
    list that doesn't show every fill received keeps its earlier time (`AlpacaAccount::expect_fill`); the account reads
    again every second until one does (at most 10, then it takes the list and logs a warning). Until then the order
    service counts the fill as not in the positions: an option order is refused (`intent.fill`) and the covered-close
    netting holds the fill back.
  - **The ticket's quantity after a send.** The ticket kept Sell 10 after the close was sent, which would then open a
    short, so the warning read as if about the order just sent. After a new order is sent the quantity is cleared to 0;
    a modification keeps its fields. The duplicate guard still catches the same order entered again.
- **Tests.** `[trading][options]` (open/close and the cover warnings, on the demo broker, plus the review cases),
  `[trading][reconcile]` (the watch list), `[alpaca][trading][options]` and `[alpaca][trading][reconcile]` (the router,
  plus failed, repeated, other-account and fill-bearing lookups and a page without an id), and the conformance cases.
  `swa_tests`: 489 of 490 pass; the failure is the order ticket's width test, which fails on `main` too.
- **Not done in A4.** The owner's paper exit (plan A4), after A3's paper exit. Still open 10 to 13 are measured then. The
  A3 safety review's item 2 (a cancel refused while the router is blocked) and M6 (a `done_for_day` order can't be
  cancelled from the ticket) still wait for the owner.

## Account P&L in the portfolio summary (owner, 2026-12-14)

The portfolio's summary showed no Day P&L, Unrealised or Realised for Alpaca: the account published only net
liquidation, cash and buying power. Now `AlpacaAccount::publish` adds:

- **Day P&L:** `equity` less `last_equity` (the previous close's), as Alpaca's own dashboard shows the day's change. Money
  moved in or out today is in it too. No figure when either is missing.
- **Unrealised:** the sum of the positions' `unrealized_pl`, only from a complete list where every position reports it
  (a partial sum would look complete); 0 with no positions.
- **Realised:** left empty. Alpaca reports none; working it out from the fills is the trade history plan's work.

Between the account's reads (every 30 s), the unrealised total follows the live marks as the position rows do
(`BrokerPortfolioService::summary`, for every broker): the broker's total, plus each marked position's change from the
broker's own unrealised for it. A position the broker gave no unrealised for leaves the total as reported. Only where
the account's total is no newer than that position's values (Alpaca reads both together): IB's account P&L (reqPnL,
about every second) is newer than its position values (every 3 minutes) and already has the move in it, so it is shown
as IB reports it; adding the marks to it would count the move twice. IB needs no other change: it reports Day P&L,
Unrealised and Realised for the account itself. The
portfolio signals `summary_changed` when a mark moves, so the panel's summary refreshes with the rows.

Tests: `[alpaca][trading][account]` ("the account summary carries the day's P&L and the positions' unrealised total"),
`[portfolio]` ("the summary's unrealised total follows the live marks between the broker's updates").
