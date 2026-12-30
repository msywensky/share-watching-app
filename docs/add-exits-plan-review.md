# Review: Add exits to a position already held

Reviewed [the plan](add-exits-plan.md) against the local checkout at `1732ef3`, [RUNTIME_MODEL.md](RUNTIME_MODEL.md), and decisions [0018](decisions/0018-bracket-orders.md), [0019](decisions/0019-alpaca-option-brackets.md) and [0020](decisions/0020-quick-trade-tp-sl.md). This is a static review, not a broker acceptance test.

**Recommendation:** Keep the core design: reusing `bracket_id` with an explicit, hash-bound `OrderRequest::exits_only` marker, sending stop-first on IB with both legs transmitting, keeping single exits on the ordinary single-order path, and separating GTC (X8) and Alpaca option pairs (X9). Before X2, finish the entry-assumption audit, close the write-time quote guard gaps, and unify `dispatch_exits`'s contract. Before X3 and X4, address the IB parentless-OCA and Alpaca OCO-root traps in the routers. Before X5 and X6, resolve single-exit conditional orders, option-price stop modification, Portfolio quote demand, and partial-pair Flatten semantics.

## P1 — Resolve before X2 / X3 / X4

### 1. Finish the Part 2 entry-assumption audit (X2 / X4 / X5)

Part 2's table (`add-exits-plan.md:77–88`) catches the main entry-reading paths, but several more in `src/trading/order_service.cpp` assume a bracket has an `Entry` leg or skip safety checks whenever `market::is_exit(r.bracket_role)` is true:

- **`OrderService::bracket_problem` (`src/trading/order_service.cpp:2123–2129`):** requires `e && tp && sl` and calls `bracket_shape_problem`. Without an `exits_only` branch, every exit pair reports `"an order of it is missing"`, which makes `OrdersModel` stamp `" · cancel only"` on both rows (`src/ui/orders_panel.cpp:162`, `:186`) and disables Modify (`:479`). Require **both** legs to agree on `exits_only == true` so a bracket with a lost entry never passes as a pair, and add an `amend.exits_only` refusal (`r.exits_only != target->request.exits_only`, parallel to `amend.basis` at `order_service.cpp:993`).
- **Alpaca's `bracket.cancel_all` prompt (`src/trading/order_service.cpp:824–839`):** Part 2 notes `bracket.exit_alone` (`:840`), but on Alpaca `cancel_cancels_bracket` runs **first** and checks `const bool bought = e && e->filled() > kEps;`. With no entry, `bought` is false, so cancelling an Alpaca OCO leg would falsely tell the user *"the entry and the other exit are cancelled too"* instead of warning that the position stays open with no exit.
- **Checks skipped by `if (!exit)` in `validate_order`:**
  - `unknown.duplicate` (`order_service.cpp:1184`): an unresolved Unknown closing order on the same symbol must still block a new exit pair.
  - `cover_issues` (`order_service.cpp:1191`): a **stock** exit pair on shares that cover short calls must still raise the `cover.stock` warning (`:619–624`).
  - `intent.positions` / `intent.fill` (`order_service.cpp:1124`): on a broker with `position_intent` (Alpaca), a lagging fill not yet in `positions_of` must refuse (`intent.fill`) for `exits_only` as well.
  - `duplicate` 5 s guard (`order_service.cpp:1229`, `:1449`): `send_bracket` doesn't record in `recent_`; double-submitting an exit pair on partial free shares within 5 s should ask first (or record a pair key in `recent_`).
- **`OrderService::watch_open_orders` (`order_service.cpp:3131–3140`):** passes `o.request.parent_ref` for exits, which is empty for an `exits_only` pair. That breaks Alpaca restart recovery unless `WatchedOrder` links the stop to the take profit (see item 3).
- **`key_request` (`order_service.cpp:101–113`):** include `exits_only` (and `exit_basis`) so the order fingerprint reflects every field validation reads.

Acceptance: add unit tests in `test_add_exits.cpp` covering `bracket_problem` on valid pairs vs. broken entry-less brackets, `bracket.cancel_all` text on an Alpaca-style pair, `unknown.duplicate`, `cover.stock`, and a 5 s repeat pair.

### 2. Close the write-time quote guard gaps for live exit pairs (X2)

Part 2 (`add-exits-plan.md:80`) says `transmit_check` must check a live stop's quote at the write, and Part 3 (`:102–104`) requires a strict, fresh quote for **both sides** on live accounts (from this broker for option-price exits). Checking `src/trading/order_service.cpp:1337–1371` and `:1471–1489` shows three gaps:

1. **`StopLimit` is exempt in `transmit_check`:** line 1353 only checks `OrderType::Market || OrderType::Stop`. A live `StopLimit` exit pair (or an amend of one) would pass the write check after the quote used at submit went stale, even though validation required a strict fresh quote (`order_service.cpp:1079`) to prove it won't trigger at once.
2. **Two-sided and broker-source checks at the write:** `transmit_check` checks only `d.request.side` and does not check `quote_provider == broker` or `feed == "live"`. On an amend, `send()` (`:1475–1489`) attaches `premium_write_check` only when `const auto* e = bracket_leg(..., Entry); if (e && ...)`, so amending a live `exits_only` premium stop would bypass `premium_write_check` completely. Add a dedicated pair write-check helper (checking both bid and ask freshness on the captured quote, and broker-sourced live streaming for option-price pairs) for both `send_exits` and amends of live `exits_only` legs.
3. **Stock-price (conditional) exit pairs at the write:** `!d.request.trigger` (`:1354`) rightly skips checking the *option's* quote, but an `exits_only` conditional pair goes live immediately (unlike a held child waiting for a limit entry). State whether `send_exits` also rechecks freshness of the captured **underlying** quote at the write (parallel to `premium_write_check`) or explicitly accepts validation-time freshness.

Also check `AlpacaOrderRouter::live_feed_problem` (`src/alpaca/alpaca_trading.cpp:1360–1368`): it requires SIP for live `Stop` and exempts `StopLimit` (per 0018 B1). State whether live Alpaca OCO keeps that rule.

Acceptance: fake-router tests delaying dispatch until only the bid or only the ask expires assert zero writes for both `Stop` and `StopLimit` live pairs (placement and amend).

### 3. Fix all five Alpaca `group_role == "entry"` assumptions (X4)

The plan notes (`add-exits-plan.md:116–118`) that `annotate` and `match_exit` look for an entry today and must match an OCO pair by its take profit. `src/alpaca/alpaca_trading.cpp` has **five** places that assume `"entry"` is the group root:

1. **`parse_trade_order` nesting fallback (`alpaca_trading.cpp:668–680`):** if a nested order lacks `group_id`/`group_role`, line 672 hardcodes `t.group_role = "entry"`. For `order_class == "oco"`, the top-level order is `take_profit`, so that fallback would misclassify an OCO take profit as an `Entry`.
2. **`publish_update` held-leg flush (`alpaca_trading.cpp:1061`):** flushes `held_legs_` only when `bracket_role == BracketRole::Entry`. If the stream delivers an OCO's `stop_loss` frame before its `take_profit`, the stop stays held until the 3 s timer fires and can be published as an outside order. Flush `held_legs_` when an OCO root (`take_profit` with `order_class == "oco"`, or a `take_profit` carrying an app client id) is published.
3. **`reconcile` list ordering (`alpaca_trading.cpp:1530`):** `std::stable_partition` puts `o.group_role == "entry"` first, not `"take_profit"` ahead of `"stop_loss"`. In a flat (`nested=false`) reconcile response, an OCO stop can be processed before its take profit. Partition `"entry"` first, then `"take_profit"` before `"stop_loss"`.
4. **`watch_orders`, `lookup`, and `lookup_missing` across a restart (`alpaca_trading.cpp:1066–1077`, `:1167–1172`, `:1575`):** today `watch_orders` marks every `is_exit` order as `Watched::exit = true` and rebuilds `bracket_refs_` from `parent_ref`. For an Alpaca OCO, **the take profit carries the app's `client_order_id`** (`wire_client_id(tp_ref)`), while only the stop loss lacks one. If `Watched::exit` is true on the take profit, `lookup_missing` (`:1575`) will **skip** an unconfirmed take profit (empty `broker_id` after a crash during POST) instead of looking it up by `client_order_id`. Carry whether a watched order has its own client id (or `exits_only` + the take profit's ref as the stop's `group_root_ref`) so restart recovery rebuilds the TP→SL map and unclear-POST recovery looks up `tp_ref` by `client_order_id` then calls `read_nested(tp_id)`.
5. **`annotate` held message (`alpaca_trading.cpp:1121`):** if Alpaca reports an OCO's stop as `status == "held"` while the take profit works (checked in X1), line 1121 stamps `"Held by Alpaca until the entry fills."` — wrong for an OCO pair.

Also verify in X1/X4 what happens if **the take profit itself is replaced (`PATCH`)** on Alpaca (`modify_keeps_id == false`): does the replacement keep `group_id` and `group_role == "take_profit"`, and does `groups_` / `match_exit` still recognize the child stop loss after a TP replace and a restart?

### 4. Pin IB parentless OCA `legs_`, partial-write / partial-reject rules, and `bracket_flag` (X1 / X2 / X3)

Checking `src/ib/ib_orders.cpp`:

- **`legs_` recording and modify guard (`ib_orders.cpp:563–573`, `:918`):** `on_open_order` only inserts into `legs_` when `o.parent_id > 0`, and `dispatch` Amend refuses any exit with `leg->parent_id <= 0`. For a parentless OCA pair, `parent_id == 0` and `oca_group` is non-empty. Record `legs_` when `o.parent_id > 0 || !o.oca_group.isEmpty()`, and branch the Amend guard on `op.request.exits_only`: an `exits_only` leg requires `!leg->oca_group.isEmpty() && leg->parent_id == 0`; an attached bracket child still strictly requires `leg->parent_id > 0`. Keep storing whatever `o.oca_group` TWS actually reports back (remember B9's finding in `0018:179`, `:200` that TWS renamed attached children's OCA group and rejected the app's name with error 10326).
- **Never put an `exits_only` pair in `unconfirmed_` or `inert_` (`ib_orders.cpp:792–803`, `:633–656`):** both orders transmit (`transmit = true`), stop first. If the socket drops after the stop (`n == 1`), the stop is live and protecting the position — it must **not** be placed in `inert_` (which auto-cancels on the next connection), and `OrderService::send_exits` must **not** run `send_bracket`'s partial-send cancel message (`order_service.cpp:2353–2356`). Only the unwritten target is marked `Rejected` (`Not transmitted`).
- **Partial rejection by TWS (stop rejected, target accepted):** because both transmit in one block, TWS can reject the stop (e.g. price crossed the bid in transit) while accepting the target. Today `bracket_flag`'s `gone` branch (`order_service.cpp:2377`) only runs while `entry_may_fill(*e)` is true, so it never fires without an entry. Define the exact `exits_only` `gone` rule in X2: flag `"Stop loss refused: N have no stop"` / `"Take profit refused: N have no target"` (or `"cancelled"` if cancelled outside) while the sibling is still live (or when a stop was `Rejected` with neither leg filled), and make sure an intentional user cancel of the pair doesn't leave a permanent flag.
- **Note on IB `openClose`:** `OrderRequest::effect = Close` is an app-side pin (`PositionEffect::Close`), while IB's wire encoder writes its default `openClose` (`src/ibproto/ib_messages_orders.cpp:131`). Note in Risks/X1 that pinning `Close` does not make IB refuse an exit if the position was closed elsewhere.

### 5. Specify position-derived state, partial-pair Flatten, and multi-pair chart behaviour (X5 / X6)

Today `bracket_position` (`src/ui/chart_working.cpp:177–199`), `ui::chart_orders` (`src/ui/chart_orders.cpp:173–245`), `BracketCard::refresh` (`src/ui/chart_working.cpp:393–476`), `flatten_blocker` / `flatten_bracket` (`src/ui/chart_window.cpp:2585–2693`), `expiring_brackets` (`src/ui/chart_working.cpp:143–174`), and `OrdersPanel::cancel_all` (`src/ui/orders_panel.cpp:544–550`) all derive side, held quantity, average cost, and whether a position is protected from `entry_filled - exits_filled`.

Resolve these five concrete questions before X5/X6:

1. **Where does `avg_cost` come from?** `OrderService::position()` (`order_service.hpp:332`) returns only `std::optional<double>` (quantity), not `avg_cost`. Expose a read-only `position_info(broker, account, symbol)` (reading `positions_of` from the hub, keeping `PositionsTopic` as the single copy) rather than caching a second copy in the UI. When positions aren't complete or `avg_cost <= 0`, omit P&L and the open line rather than computing P&L from 0.
2. **What quantity does Flatten close on a partial pair?** If the account holds 100 shares and this pair protects 60 (with 40 free or in another pair), Flatten should close `min(pair_remaining, same_side_position, available_to_close)` — i.e., **what this pair protects** (60), matching how a bracket flattens `pos.held()` (`chart_window.cpp:2585`), not the whole 100-share position. `flatten_blocker` checks `available_without_exits(bracket_id)` against that same quantity.
3. **Multiple pairs (or a filled bracket + a pair) on the same symbol:** drawing a separate `"position:" + bracket_id` `OPEN` line at `avg_cost` for every pair creates stacked overlapping lines. Either label each with its pair's quantity or draw at most one position line per `(account, symbol)` and keep opening each pair's card from its exit tags (already wired at `chart_window.cpp:2699`).
4. **`BracketCard` "Add exits…" when exits end (`add-exits-plan.md:141`):** `BracketCard::refresh` (`chart_working.cpp:405`) already stays visible in `"EXITS DONE"` state for a filled bracket while `pos.held() > 0`. Adding an **"Add exits…"** button to `"EXITS DONE"` works cleanly for both a filled bracket whose exits expired/cancelled and an `exits_only` pair whose card is already open while the account still holds the position.
5. **`expiring_brackets` and `OrdersPanel::cancel_all`:** `expiring_brackets` (`chart_working.cpp:143`) currently takes only `orders`, not positions. For an `exits_only` pair with an open Day exit, warn conservatively (whenever an `exits_only` Day exit is open, or unless positions are complete and proven flat on that side); do the same in `OrdersPanel::cancel_all` (`orders_panel.cpp:548`) so Cancel all never omits an `exits_only` pair from its unprotected-position warning.

## P2 — Resolve before X5 / X6 / X8

### 6. Revisit `ticket_modifies` for option-price exit pairs (X5)

`ticket_modifies` (`src/ui/order_ticket.hpp:181–183`) refuses Modify on any `Stop` or `StopLimit` with a non-empty `bracket_id`, because B7 assumed every bracket stop is dragged on a chart. Now the order ticket supports stops (`STATUS.md:107`), and **option-price exit pairs are not drawn on the chart** (`add-exits-plan.md:145`, `0020 T7`). Without updating `ticket_modifies`, the user has **no way to modify the stop of an option-price exit pair** (or a Quick Trade option-price bracket) anywhere in the app. Either allow ticket Modify on `Stop`/`StopLimit` bracket/pair exits when `caps.bracket_leg_modify` is true (keeping quantity locked), or state explicitly in the plan that option-price stops are cancel-and-re-add only.

### 7. Fix single-exit edge cases in the Add exits window (X5)

The plan routes a single exit through ordinary `confirm` / `submit` (`add-exits-plan.md:71`). Three edge cases need explicit rules:

1. **Single exit on an IB option with "Stock price" (`PriceTrigger`):** today `validate_order` (`src/trading/order_service.cpp:1004–1005`) refuses any trigger where `!market::is_exit(r.bracket_role)` (`trigger.where`). Turning off Take Profit while on **Stock price** would therefore be refused! Decide in X0 whether to allow a single closing option order to carry a `PriceTrigger` (updating `trigger.where`, adding `trigger_now_issues` on Place, and checking chart drawing for single triggered orders) or require both switches on for Stock price in v1.
2. **Pinning `PositionEffect::Close` on a single exit:** ordinary `confirm()` calls `position_effect()` (`order_service.cpp:555`), which falls back to `PositionEffect::Open` if the position shrank or closed before submit. A single exit placed from "Add exits…" must fail closed if it no longer fits `Close` (matching Quick Trade's SELL rule in Q3), never open a position the other way.
3. **Already-reached target on a single exit:** ordinary limit sells below the bid only emit a `price.through` notice (`order_service.cpp:1215`). Decide whether a single target in Add exits… shares `exits.target.side` refusal (for consistency with the pair mode) or stays a notice.

### 8. Unify `dispatch_exits` argument order and partial-send contract (X2 / X3 / X4)

The plan writes `exits_shape_problem(take_profit, stop_loss)` (`add-exits-plan.md:60`) but `dispatch_exits(stop_loss, take_profit, done)` (`:68`). Because both arguments have type `OrderOp`, reversing the order across adjacent APIs invites silent swaps. Keep `(take_profit, stop_loss)` everywhere (matching `dispatch_bracket(entry, take_profit, stop_loss)`), or pass named structs (`ExitPairOps` / `ExitPairResults`). IB's router still writes the stop frame first internally and maps the two results back by role.

Also state the `dispatch_exits` partial-send invariant in `broker.hpp` and assert it in `broker_conformance.hpp`: `stop_loss` may be `sent = true` with `take_profit` `sent = false`, while `take_profit` must **never** be `sent = true` when `stop_loss` is `sent = false`.

### 9. Specify live quote demand and underlying lookup for Portfolio-launched Add exits… (X5)

Both B10 and QB3 hit stale-quote refusals on IB paper when no open widget held a streaming bid/ask demand (`0018:367–371`, `0020:128–131`). When Add exits… opens from the Portfolio (with no chart and no option chain open):
- the window must hold a live `Quote` demand for the contract (via `OrderFormCore` or its own `DataHub` demand);
- for IB options with **Stock price** exits, the window must also resolve the underlying's IB contract (`IOrderRouter::resolve`) and hold a live `Trade | Quote` demand for the underlying, discarding stale callbacks on account/contract change.

Document these owners in `RUNTIME_MODEL.md` in X5 (not just X2–X4).

### 10. Define where "last pair's levels filled in the next day" lives (X5 / X6)

`add-exits-plan.md:147–148` and `:224` prefill yesterday's pair levels after Day exits expire, but don't specify storage or edge cases:
- **Source (no new storage):** derive from `OrderService::orders()` (the journal already loads this year's finished orders at start-up): pick the most recent finished `exits_only` pair (or filled bracket) for `(broker, account, symbol)` whose exits ended unfilled (`Cancelled`), and read its TP/SL prices or trigger levels.
- **Edge cases:** always size Quantity from current `available_to_close` (never yesterday's quantity); show a short hint (*"From previous exits"*) when prefilled; if an overnight gap crossed a prefilled level, keep it visible with its refusal reason rather than silently substituting ATR defaults.
- **Phase placement:** put this in X5 (in the window itself) so it works from Portfolio as well as from the chart in X6.

### 11. Strengthen X1 paper spikes, Alpaca `$0.01` rule, and X8 GTC notes (X1 / X2 / X4 / X8)

- **Alpaca `$0.01` stop distance (`add-exits-plan.md:41`, `:107`):** enforce via a neutral `BrokerCapabilities` field (e.g. `min_oco_stop_distance`), never by branching on `broker_id == "alpaca"` (`src/market/broker.hpp:4`). Also check Alpaca's rule on the **target** side (at least `$0.01` beyond current market) and on sub-$1 stocks in X1.
- **Additions to X1 paper spikes:**
  - **IB:** test whether TWS rejects both legs or accepts the target alone when the stop in a parentless OCA block is rejected; test both `STP` and `STP LMT` on a held option; confirm whether modifying a leg after TWS reports `openOrder` requires TWS's reported `ocaGroup`.
  - **Alpaca:** test `order_class: "oco"` on a **short** stock (`side: "buy"`) as well as long (or gate short-stock Alpaca OCO until verified); test `PATCH` replace on both the take profit and the stop loss (and `stop_limit`) and verify `group_id`/`group_role` survive; confirm what `status` the stop holds while the target works.
  - **Cleanup:** since X1 buys 1 share and 1 cheap option, require confirmed cleanup of **both** working orders and test positions even if a mid-spike assertion fails.
- **Two X8 (GTC) traps to note now:**
  - `OrderJournal`'s `startup_read_sql()` (`src/trading/journal.cpp:502–516`) already keeps all non-final orders across year boundaries, **but** if one leg of a GTC pair ended in December while its sibling stayed open into January, the finished leg won't load at start-up unless sibling refs of open brackets are included.
  - Alpaca's `reconcile` defaults `after` to 3 days ago on first start (`src/alpaca/alpaca_trading.cpp:1495`): `watch_orders` will catch a GTC order that filled while the app was closed for >3 days, **but** `read_fills` won't fetch its FILL activity from >3 days ago (leaving `fills_missing > 0` without the execution row). X8 should widen or anchor `read_fills` when an older watched order turns up filled.

## Thoughts on the owner's questions (1–5)

All five recommendations are sound:
1. **Day now, GTC in X8:** Strongly agree. Both routers hardcode `Tif::Day` on read-back today (`alpaca_trading.cpp:619`; IB's `on_open_order` at `ib_orders.cpp:931–941` never sets `d.tif`), and multi-day reconciliation + corporate actions belong in their own phase.
2. **Stock-price exits on held IB options in v1:** Agree — B9/B10 already built the wire, data rule, and chart support, and unlike option-price exits they aren't paper-only. Just settle the single-exit `trigger.where` question (item 7) in X0.
3. **Short options:** Strongly agree with deferring. Wide ask stops and assignment/margin risks make leaving them out the right call.
4. **Alpaca single option exit before X9:** Agree, gated on X1 confirming Alpaca takes a single option stop and with `PositionEffect::Close` strictly enforced (item 7).
5. **Quick Trade "Held" link:** Agree with later. Portfolio + Chart cover the entry points without cluttering Quick Trade.

## Small verification and doc fixes

- **Store version & downgrade test (`add-exits-plan.md:153–154`):** `src/store/stores.cpp:132–140` is already at **v6** (DE7), so X2 takes **v7** (and AB3 takes v8, or vice versa — never shared, per 0020). In X2, extend the downgrade regression (`tests/app/test_option_bracket.cpp:580`) to assert v6 refuses trading on a v7 store, while v7 reads legacy v6 brackets unchanged and still flags a v6 bracket with a missing entry as incomplete (never as a pair).
- **Test tags:** tag `test_add_exits.cpp` with `[trading][exits]` (and singular `[option]`, matching `test_option_bracket.cpp`, not `[options]`) so the verification command in `add-exits-plan.md:258` runs it.
- **Reproducible demo screenshots (`add-exits-plan.md:260`):** `--demo --symbol DEMO1 --screenshot out.png` opens a flat DEMO1 chart with no position and no Add exits window. Specify a hidden `[.screenshot]` gallery case (like B8's `SWA_BRACKET_GALLERY`) or a demo seed with a held position so X5 and X6 dark/light screenshots are reproducible.
- **Paper-only capability check (`add-exits-plan.md:28`, `:207`):** state whether X2 reuses `BrokerCapabilities::premium_option_brackets_paper_only` for `exits_only` option-price pairs on IB or adds a sibling field; reusing it keeps one switch to flip once IB paper checks close.
- **Paper-only fallback on paper accounts with no quote:** Part 3 (`add-exits-plan.md:98–103`) specifies strict live quotes, but should also state what paper accounts do when no quote is available (Estimate fallback + notice for stop/target side, matching B1's `stop.quote` notice on paper, or refusal).
