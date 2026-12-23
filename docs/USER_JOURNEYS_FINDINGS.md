# Stock trade entry: defects, duplication and efficiency findings

**Status:** found while drawing [`USER_JOURNEYS.md`](USER_JOURNEYS.md), reading `feat/alpaca-trading-a0-a3` at `64dd520`,
2026-12-13. Every `file:line` refers to that commit, where the defect was found; `USER_JOURNEYS.md` and
`RUNTIME_MODEL.md` cite the fixed code (`43f12e1`). Nothing was run: each finding comes from reading the code, with the
scenario that would show it. A finding marked **needs a test** has not been reproduced.

**Priority.** **P1**: can send a wrong order, lose a fill, or state something the owner acts on that isn't true. **P2**: the
app shows the wrong thing on the order path, or its state after a restart differs from the running app's, while the order
itself stays safe. **P3**: a minor defect, a cleanup, or a cost that grows with use. No P1 was found.

**Fix batches.** The owner scheduled the fixes in four PRs: batch 1 (#51), user-facing correctness (DEF-01, DEF-02, DEF-06
with DRY-02, DEF-10); batch 2 (#52), echo deduplication and UI cost (DEF-05, PERF-01, PERF-02, PERF-03, PERF-05); batch 3
(#53), Alpaca and outside-order edge cases (DEF-04, DEF-07, DEF-08, DEF-09); batch 4 (#54), the documents and the start-up
load (DOC-01 to DOC-10, DEF-03, PERF-04). The Status column follows them; each fixed finding says how it was fixed.

**Before fixing.** Order-path changes go through `trading-safety-reviewer` as well as `code-reviewer` (CLAUDE.md). A change
to what the journal writes updates `docs/data-model/orm.json`. A change to runtime state updates `docs/RUNTIME_MODEL.md`.

## Summary

| Id | Pri | Finding | Main location | Status |
|---|---|---|---|---|
| DEF-01 | P2 | A refusal that comes back synchronously never reaches the ticket, which reports "Order sent" | `order_ticket.cpp:276-281`, `:752-762`; `order_service.cpp:762-800` | Fixed (batch 1, #51) |
| DEF-02 | P2 | The journal replay ignores fills shown only by executions, so `current()` and a restart disagree with the app | `order_service.cpp:1229-1237`; `journal.cpp:388-392` | Fixed (batch 1, #51) |
| DEF-03 | P3 | A restart keeps finished orders (and their executions) for 3 days, not for the year as documented | `order_service.cpp:29`, `:1329-1331` | Fixed (batch 4, #54) |
| DEF-04 | P3 | On a replacing broker, the old order's PendingReplace has no acknowledgement timer | `order_service.cpp:756-759` | Fixed (batch 3, #53) |
| DEF-05 | P3 | Any order update, even an unchanged echo, bumps the epoch and refuses every op still waiting to be written | `order_service.cpp:887-893`, `:1184` | Fixed (batch 2, #52) |
| DEF-06 | P3 | Cancel is offered for an order the broker can't identify yet; the op is journaled, then refused | `orders_panel.cpp:369-371`; `order_service.cpp:383-387` | Fixed (batch 1, #51) |
| DEF-07 | P3 | Alpaca reconcile fills carry no `order_ref` and can create a phantom outside order | `alpaca_trading.cpp:1165-1176` | Fixed (batch 3, #53) |
| DEF-08 | P3 | An app-owned update for an order not in memory is shown as "outside the app" | `order_service.cpp:1052-1053` | Fixed (batch 3, #53) |
| DEF-09 | P3 | The Unknown banner counts orders placed outside the app, and they can be "resolved" | `order_service.cpp:854-859` | Fixed (batch 3, #53) |
| DEF-10 | P3 | Changing the limits doesn't refuse an op confirmed under the old limits | `order_service.cpp:118-126` | Fixed (batch 1, #51) |
| DOC-01 | P3 | Alpaca writes `order_event.source = 'lookup'`, a value the model doesn't list | `alpaca_trading.cpp:1052` | Fixed (batch 4, #54) |
| DOC-02 | P3 | `order_op.client_id`, `order_op.perm_id` and `order_event.remaining` are never written | `stores.cpp:70-78`; `journal.cpp:178-190`, `:222-235` | Fixed (batch 4, #54) |
| DOC-03 | P3 | `payload_hash` is not the hash of `payload_json` | `order_service.cpp:561`; `journal.cpp:171-175` | Fixed (batch 4, #54) |
| DOC-04 | P3 | Outside orders' executions are journaled without `raw_json.outside` | `journal.cpp:244-247` | Fixed (batch 4, #54) |
| DOC-05 | P3 | `draft` and `previewed` are never taken by an order | `order_service.hpp:79` | Fixed (batch 4, #54) |
| DOC-06 | P3 | `RUNTIME_MODEL.md`'s line numbers are from `7c90276` | `docs/RUNTIME_MODEL.md` | Fixed (batch 4, #54) |
| DOC-07 | P3 | `RUNTIME_MODEL.md` §3 names `record_op` as the only blocking call; `flush()` blocks too | `journal.cpp:285`, `:422` | Fixed (batch 4, #54) |
| DOC-08 | P3 | `RUNTIME_MODEL.md` §2's list of the methods that change `TrackedOrder` is incomplete | `order_service.cpp` | Fixed (batch 4, #54) |
| DOC-09 | P3 | `orm.json` F30 says `replaces_ref` is written for amends; only for amends that replace | `order_service.cpp:683-690` | Fixed (batch 4, #54) |
| DOC-10 | P3 | `RUNTIME_MODEL.md` §4.1 Open item: settled by reading, still untested | `order_service.cpp:286-297` | Fixed (batch 4, #54) |
| DRY-01 … DRY-11 | P3 | Duplicated predicates, constants, keys and builders | see [Duplication](#duplication) | DRY-02, DRY-07: fixed (batch 1, #51); the rest not scheduled |
| PERF-01 | P3 | `OrderService::order()` scans the deque; the Orders table calls it per cell | `order_service.cpp:840-844` | Fixed (batch 2, #52) |
| PERF-02 | P3 | Every reconcile appends one `order_event` per reported order, changed or not | `order_service.cpp:1069` | Fixed (batch 2, #52) |
| PERF-03 | P3 | Every order change rebuilds the Portfolio Transactions table from scratch | `main.cpp:316-317`; `portfolio_panel.cpp:395-416` | Fixed (batch 2, #52) |
| PERF-04 | P3 | Start-up reads and parses the whole year's journal, then drops most of it | `journal.cpp:284-398`; `order_service.cpp:1307`, `:1329-1331` | Fixed (batch 4, #54) |
| PERF-05 | P3 | The Orders panel recounts all four tabs over every order on each change | `orders_panel.cpp:82-88`, `:340-346` | Fixed (batch 2, #52) |
| PERF-06 | P3 | The confirmation hash serialises the request again at each step | `journal.cpp:155-161` | Closed, no change (owner) |

---

## Defects

### DEF-01 (P2) A synchronous refusal is lost by the ticket, which says "Order sent"

**Status: fixed (batch 1, #51).** `OrderService::send` notes a refusal the router gives inside `dispatch()` and returns it as
`SubmitResult{sent = false, message}` with the order's ref; the ticket shows it in red. `dispatch_failed` now names the op's
own order (the replacement for a replace), which the ticket follows. The Orders panel keeps the refusal instead of writing
"Cancel sent.". Tests: "a router that refuses before the transmit leaves nothing working" (`[trading][gate]`) and "the ticket
shows the router's refusal instead of 'sent'" (`[trading][ui]`).

**What.** `OrderService::send` hands the op to the router and returns `SubmitResult{sent = true}` (`order_service.cpp:800`).
"Sent" means "handed over" (`order_service.hpp:67`). A router may answer the dispatch inside `dispatch()` itself. The callback
then marks the order Rejected (`:779-782`) and emits `dispatch_failed` (`:798`) before `submit()` returns. The ticket filters
that signal by `ref == last_ref_` (`order_ticket.cpp:276-281`). `last_ref_` is cleared when the ticket opens (`:333`) and set
only after `submit()` returns (`:759`), so the signal is dropped. The ticket then shows the green "Order sent. Follow it in
the Orders panel." (`:760-762`).

**Where refusals are synchronous.**
- Alpaca: `AlpacaOrderLane::send` runs `pump()` at once (`alpaca_trading.cpp:184-187`), and the check runs inside it
  (`:211-216`). `write_gate` refuses until `trade_updates` is listening (`:790-793`) and while the reconcile after every
  reconnect is running (`:794`, `:828-834`). The live SIP rule refuses too (`:954-956`).
- Demo: every refusal in `dispatch`/`dispatch_now` (`demo_broker.cpp:123-125`, `:136-145`).
- IB: the front `op_problem` check (`ib_orders.cpp:349-352`).

**Second instance, amends that replace.** `dispatch_failed` carries the old order's ref for an amend (`order_service.cpp:798`).
`last_ref_` is the new order's ref (`:700`, `order_ticket.cpp:759`). An Alpaca amend refused at the router never reaches the
ticket, even when the refusal is asynchronous.

**Third instance, the Orders panel.** `OrdersPanel::cancel_selected` writes "Cancel sent." (`orders_panel.cpp:394-395`). It
writes this after the `dispatch_failed` handler (`:302`) has already shown "Not transmitted: …", so the refusal is
overwritten.

**Scenario.** The first Alpaca order after start-up, before the trade-updates stream is listening. The Orders dock shows the
order Rejected, "Not transmitted: Order updates are not connected yet…". The ticket says "Order sent".

**Fix.** After `submit()` returns, read `svc_->order(res.order_ref)`. If it is already Rejected, show its message in red. Also
match `dispatch_failed` on the amend's target ref. In the Orders panel, set "Cancel sent." only when the order is
PendingCancel after the call. Test: a ticket test with `DemoBroker::Faults::refuse_dispatch`, asserting the status label shows
the refusal (`tests/app/test_trading_ui.cpp`).

### DEF-02 (P2) The journal replay ignores fills shown only by executions

**Status: fixed (batch 1), by journaling rather than a second fold.** `on_execution` journals the state the executions move
the order to as a `local` event (`OrderService::journal_local`), the way `RUNTIME_MODEL.md` D7 already treats every local
transition, so `load()` replays it with the one rule it has. Journals written before the fix still reload such an order as
Unknown until the reconcile answers (the safe direction). Test: "an order filled by its executions alone reloads as filled"
(`[trading][journal]`).

**What.** `OrderService::on_execution` moves an order to PartiallyFilled or Filled from its executions, through `fold_state`
(`order_service.cpp:1229-1237`). It journals the execution (`:1221`) but no state event. `OrderJournal::load` folds the status
events (`journal.cpp:361-366`). It uses executions only to lift a Rejected that came from an error (`:388-392`). Breaks
`RUNTIME_MODEL.md` §2.1 ("the state after a restart must equal the state the running app had") and the promise in
`journal.hpp:88-89` ("so it is what the running app holds").

**Scenario.** On IB, the connection drops after `execDetails` for the whole quantity but before the `orderStatus Filled`. The
app shows Filled. `OrderJournal::current(ref)->state` is `"working"`. After a restart the order loads as Unknown and blocks a
like order (`unknown.duplicate`) until reconcile answers. **Needs a test**: publish `working`, then one execution for the full
quantity with no Filled status, then compare `rig.journal->current(ref)->state` with `rig.order(ref).state` and reload.

**Fix.** In `load()`, fold each execution in `id` order with the same rule as `on_execution`: running filled against the
request's quantity gives PartiallyFilled or Filled, through `fold_state(..., "execution")`. Put that rule in one helper that
both paths call. That is item 1 of `RUNTIME_MODEL.md` §2.1, "Enforcement required". Folding at the end of the replay is not
enough: a late status must meet the state in the order the events came.

### DEF-03 (P3) A restart keeps 3 days of finished orders, not the year

**Status: fixed (batch 4, #54).** Decision A of `docs/trading-cleanup-plan.md` settles it: a restart reads open orders and
every order of the current year. `load_journal` no longer drops finished orders older than 3 days (`kKeepFinishedMs` is
gone), so D2 holds. The Orders panel still shows today's finished orders unless "Show earlier orders" is on. Test: "a restart
reads every order finished this year, with its executions" (`[trading][journal]`).

**What.** `load_journal(true)` reads from the start of the calendar year (`order_service.cpp:1307`). It then drops every
finished order not updated for `kKeepFinishedMs` = 3 days (`:29`, `:1329-1331`), along with its executions. The Portfolio's
Transactions tab reads `executions_of` (`:1353-1359`), so after a restart it lists 3 days of fills. `RUNTIME_MODEL.md` D2
says it shows "this year's executions loaded from the journal at start". "Show earlier orders" reads everything (`:1288-1291`).

**Fix.** Decide which is intended. Either correct D2, or load this year's executions for the portfolio apart from the order
rows. See PERF-04 for the read cost.

### DEF-04 (P3) The replaced order waits with no timer of its own

**Status: fixed (batch 3, #53).** When a replacement's wait ends and the order it replaces still shows PendingReplace,
`ack_timeout` reconciles the broker, which reports where both stand. Test: "an unanswered replace doesn't leave the replaced
order pending: the app asks the broker" (`[trading][amend]`).

**What.** For an amend on a broker that replaces (Alpaca), the ack timer watches the new order (`watched = ref`,
`order_service.cpp:756-759`). The old order is set PendingReplace with `amend_waiting` (`:714-719`) and has no timer.
`ack_timeout` on the new order makes the new order Unknown. It doesn't reconcile unless that order was PendingCancel
(`:936`, `:945`), and it doesn't touch the old order.

**Scenario.** The PATCH times out. The lookup by client id then fails with an error other than 404
(`alpaca_trading.cpp:918-921`). The new order is Unknown, while the old order stays PendingReplace until the Orders panel is
opened or the stream reconnects. Until then it can't be amended (`order.done`, `order_service.cpp:383-386`). It can still be
cancelled. **Needs a test.**

**Fix.** Arm a timer on the old ref too. Or, when the replacement times out, reconcile the broker.

### DEF-05 (P3) Unchanged order echoes refuse ops in flight

**Status: fixed (batch 2, #52).** `changed()` keeps a fingerprint per order of every field validation, the cancel rule and the
netting read (`order_key`), and bumps the epoch only when it moves. A message, a reconcile's sources or an echo no longer
refuses an op waiting at a router. Test: "an unchanged report doesn't refuse an op waiting at the router; a changed order
does" (`[trading][gate]`).

**What.** `transmit_check` refuses an op if the epoch moved after its confirmation (`order_service.cpp:637-660`). `changed()`
bumps the epoch (`:887-888`). `on_update` calls `changed()` on every path, even when nothing changed (`:1082`, `:1115`,
`:1133`, `:1184`). The reconcile callback calls it for every Unknown order (`:1259`). Each reconcile republishes every open
and completed order: IB at `ib_orders.cpp:659-660`, Alpaca at `alpaca_trading.cpp:1135-1154`. Positions already avoid this:
the service compares a holdings fingerprint (`order_service.cpp:130-146`, `:157-163`).

**Scenario.** An IB amend of an order restored from the journal waits in `with_contract` while the contract is resolved again,
up to the 5 s market-rule wait (`ib_orders.cpp:262-277`, `:27`). Meanwhile the owner opens the Orders panel, which
reconciles (`orders_panel.cpp:442-446`). The echoes bump the epoch, and the amend is refused: "The order's account, position
or orders changed while it waited for the broker". Fail-closed, but a false refusal.

**Fix.** Bump only when something validation reads has changed: state, quantity, side, the pending flags, executions, or
outside details. Or key the epoch by account.

### DEF-06 (P3) Cancel offered before the broker can identify the order

**Status: fixed (batch 1), with DRY-02.** `TrackedOrder::cancellable()` is the one rule: own, identified by the broker
(`broker_order_id`), and Working, PartiallyFilled, PendingReplace, or Submitting after the write. The cancel check refuses
the rest with `order.notyet` before anything is journaled; Cancel, Cancel all working and the count use it. Tests: "a cancel
waits until the broker has identified the order" (`[trading][cancel]`), "the Orders panel offers Cancel only once the broker
has identified the order" (`[trading][ui]`).

**What.** A single Cancel is enabled for any own order in a working state except PendingCancel (`orders_panel.cpp:369-371`).
That includes Submitting. `validate_order` allows it too (`order_service.cpp:383-387`). `cancel_all_working` uses a stricter
rule, `Submitting && dispatched` (`:627-629`). With no broker id, every router refuses the cancel: IB "No valid order id"
(`ib_orders.cpp:404-409`), Alpaca "hasn't confirmed this order yet" (`alpaca_trading.cpp:1069`), demo "unknown order"
(`demo_broker.cpp:207-210`). By then the app has written `order_op[cancel]`, `order_event[local/pending_cancel]` and the
restoring local event. With DEF-01, the panel then shows "Cancel sent.".

**Fix.** Make one rule, `OrderService::cancellable(const TrackedOrder&)`: own, working, not PendingCancel, and a non-empty
`broker_order_id`. Use it in `validate_order` (refusal `order.notyet`), `cancel_all_working` and the panel (DRY-02).

### DEF-07 (P3) A phantom outside order from Alpaca's reconcile fills

**Status: fixed (batch 3, #53).** `reconcile_reads` holds the fills until both order reads have answered (or failed), then gives
each fill the app's order ref from those records (Alpaca order id to client id). Test: "reconcile publishes the fills after
the order records, under the app's order ref" (`[alpaca][trading][orders]`), with the order reads answering after the fills
read (`FakeHttp::Shared::delay`).

**What.** The fills read from `/v2/account/activities/FILL` carry no `order_ref` (`alpaca_trading.cpp:1165-1176`). `match()`
then falls back to `perm_ref` and `broker_order_id` (`order_service.cpp:866-883`). An order that never received an Alpaca
record has neither, for example after a crash between the POST and its reply. The three reconcile reads answer in any order
(`alpaca_trading.cpp:1135-1185`). If the fills answer first, `on_execution` creates `ext:alpaca:<order id>` as an outside
order, state Filled (`order_service.cpp:1190-1207`). The closed-orders read then matches the app's own order by its client id.
The result is two rows, with the fill under the outside one. Netting is not affected: the outside row is final, and
reconcile fills have `received = 0`. **Needs a test.**

**Fix.** Publish the fills after the two order reads finish. Set `x.order_ref` from those reads (order id → client id) when
the order is the app's.

### DEF-08 (P3) An app-owned update for an order not in memory is shown as outside

**Status: fixed (batch 3, #53).** `on_update` (for an app-owned report) and `on_execution` (for one that names an order ref) call
`OrderService::restore`. It reads the order back from the journal through `from_journal`, the same build `load_journal` now
uses, before the report is applied. Test: "a report of the app's own order that isn't in memory reads the order from the
journal" (`[trading][journal]`).

**What.** When `match()` finds nothing, `on_update` creates the order with the update's own ref if the update is app-owned,
but always with `app_owned = false` (`order_service.cpp:1052-1053`). IB's completed orders (`ib_orders.cpp:660`) can report
an app order finished more than 3 days ago, which the restart skipped (DEF-03). It appears with the app's UUID as "outside the
app". "Show earlier orders" then skips that ref because it is already in memory (`order_service.cpp:1309-1311`), so its
journal executions never load.

**Fix.** For an app-owned ref that isn't in memory, load that order from the journal (`journal_.load(0, ref)`) before
applying the update.

### DEF-09 (P3) The Unknown banner counts outside orders

**Status: fixed (batch 3, #53).** `track_unknown` counts the app's own orders only, `mark_resolved` refuses an outside order, and
the Orders panel offers Mark resolved for the app's own orders only. An outside Unknown order is still listed, labelled
"outside the app". Tests: "an Unknown order from outside the app isn't counted as the app's, and can't be marked resolved"
(`[trading][outside]`) and "the Orders panel lists an outside Unknown order without the banner or Mark resolved"
(`[trading][ui][outside]`).

**What.** `track_unknown` has no `app_owned` filter (`order_service.cpp:854-859`). An IB `Inactive` order placed in TWS
(`ib_orders.cpp:164-166`) raises the banner "Nothing is resent automatically" (`orders_panel.cpp:349-352`) for an order the
app never sent. "Mark resolved" is offered for it (`orders_panel.cpp:375`) and writes a local event under an `ext:` ref that
the journal never reads back (`order_service.cpp:1284`; `journal.cpp:338`).

**Fix.** Count and offer resolution for own orders only, or label outside Unknowns apart.

### DEF-10 (P3) Lowering a limit doesn't stop an op confirmed under the old one

**Status: fixed (batch 1, #51).** `set_limits` returns at once when nothing changed; otherwise it bumps the epoch and writes only
the settings that changed. Test: "changing a trading limit refuses an op confirmed under the old limits" (`[trading][gate]`).

**What.** `set_limits` doesn't call `bump_epoch()` (`order_service.cpp:118-126`). The comment at `order_service.hpp:240-241`
lists what bumps it: orders, positions, account switches, the sign-off. Limits are left out, though `validate_order` reads
them (`order_service.cpp:497-511`). An op waiting at the router is sent under the old limit. The window is short: at most the
deadline, about 8 s (`:682`). `TradingPage::save` also rewrites all four settings on every save, changed or not
(`dialogs.cpp:1549-1554`).

**Fix.** Bump the epoch in `set_limits` when a value changes, and write only the changed settings.

---

## Data model and documentation drift

- **DOC-01.** `AlpacaOrderRouter::amend` publishes the replacement's rejection with `source = "lookup"`
  (`alpaca_trading.cpp:1052`). `orm.json`'s `Source` value type and the comment on `OrderUpdate::source` (`broker.hpp:149`)
  list `order_status, open_order, completed_order, execution, commission, error, local`. The value is stored in
  `order_event.source`. `fold_state` treats it as neither `error` nor `local`, so that Rejected is final. Either add `lookup`
  to both lists, or use `error` (outrankable) or `local`. **Fixed (batch 4, #54):** `orm.json`'s `Source` and the comment on
  `OrderUpdate::source` list `lookup`; its Rejected stays final.
- **DOC-02.** Columns declared and never written: `order_op.client_id` and `order_op.perm_id` (`stores.cpp:70-73`; not bound
  in `record_op`, `journal.cpp:178-190`), and `order_event.remaining` (`stores.cpp:75-76`; not bound in `append_update`,
  `journal.cpp:222-235`). `orm.json` F29 and F33 list them as facts. Observation 4 covers only `order_event.op_id`. **Fixed
  (batch 4, #54):** `orm.json` observation 4 ("Declared journal columns are never written") names all four columns; F29 and
  F33 say so. **Then used (owner's decision, #56):** `order_op.client_id` records the API client each op is sent as, and an
  amend or cancel of an order placed as another client is refused (`order.client`); `order_event.op_id` carries the last op
  recorded for the order; `order_event.remaining` keeps the broker's figure, for diagnosis; `order_op.perm_id` is dropped
  (user version 3). The observation is removed.
- **DOC-03.** `payload_hash` is computed at confirm over the draft (`order_service.cpp:561`, again at `:598`). For a place,
  the draft has no `order_ref` yet. `payload_json` is written with the new `order_ref` and `replaces_ref`, wrapped as `{kind,
  request, broker_order_id, replaces_ref}` (`journal.cpp:171-175`). So the hash can't be recomputed from the row.
  `RUNTIME_MODEL.md` D6 says `payload_json` is "bound by `payload_hash`". Either hash what is stored, or say what the hash
  covers. **Fixed (batch 4, #54):** `RUNTIME_MODEL.md` D6 and `orm.json` F29 say what the hash covers and that it pins the
  confirmation.
- **DOC-04.** `append_execution` writes no `raw_json.outside` (`journal.cpp:244-247`). Only status events carry it (`:209`).
  `orm.json` F31 and `RUNTIME_MODEL.md` §1 imply all outside events are marked. Only the `ext:` prefix of `order_ref`
  identifies these execution rows. **Fixed (batch 4, #54):** `RUNTIME_MODEL.md` §1 and `orm.json` F31 say that only status
  and local events carry the marker.
- **DOC-05.** `OrderState::Draft` and `Previewed` (`broker.hpp:120`) are in `orm.json`'s 12 `OrderState` values. No
  `TrackedOrder` or `order_event` ever takes them. `Draft` is only the member initializer (`order_service.hpp:79`), and a
  preview writes `order_preview` (`journal.cpp:265-282`). Say so in `orm.json`. **Fixed (batch 4, #54):** `orm.json`'s
  `OrderState` note says so.
- **DOC-06.** `RUNTIME_MODEL.md` cites lines at `7c90276`. `64dd520` moved them in `order_service.cpp` and `broker.hpp`. The
  corrections the journeys need are in `USER_JOURNEYS.md` §7, RM-1. **Fixed (batch 4, #54):** `RUNTIME_MODEL.md` cites
  `43f12e1`, every reference checked against it.
- **DOC-07.** `RUNTIME_MODEL.md` §3 calls `record_op` "the one blocking call" on the GUI thread. `OrderJournal::load` (and so
  `current`) and `op_count` call `flush()`, which is `StoreWriter::run` (`journal.cpp:285`, `:414`, `:422`;
  `stores.cpp:158`). `load` runs in the `OrderService` constructor and on "Show earlier orders". **Fixed (batch 4, #54):**
  `RUNTIME_MODEL.md` §2 and §3 list `load`, `current` and `op_count` with `record_op`.
- **DOC-08.** `RUNTIME_MODEL.md` §2 lists `set_state`, `on_update` and `on_execution` as the methods that change
  `TrackedOrder`. `send`, the dispatch callback, `ack_timeout`, `undo_pending`, `restore_pending`, `on_warning`,
  `mark_resolved`, the reconcile callback, `set_env` and `load_journal` do too. All are `OrderService` members on the GUI
  thread, so the rule holds; the list doesn't. **Fixed (batch 4, #54):** `RUNTIME_MODEL.md` §2 lists every member that
  changes `TrackedOrder`.
- **DOC-09.** `orm.json` F30: `replaces_ref` is "Written for amends". It is written only for amends on a broker that replaces
  (`modify_keeps_id = false`, `order_service.cpp:683-690`); an IB amend leaves it NULL. **Fixed (batch 4, #54):** `orm.json`
  F30 says when it is written.
- **DOC-10.** `RUNTIME_MODEL.md` §4.1 (Open): outside orders "probably count" in `available_to_close`. They do: no
  `app_owned` filter (`order_service.cpp:286-297`). Add the test the Open item asks for (a working outside sell against a
  long position), then close the item and `orm.json` observation 5's Open clause. **Fixed (batch 4, #54):** the test is a
  section of "covered closes count working, pending and Unknown closes and skip the size limits"; §4.1's item and observation
  5 are closed.

---

## Duplication

| Id | What is repeated | Where | Suggested shape |
|---|---|---|---|
| DRY-01 | The duplicate-order key `broker\|account\|symbol\|side\|qty\|price` | `order_service.cpp:540-541` (check) and `:740-741` (record) | One `recent_key(broker, account, request)`. Today a change to one silently disables the warning |
| DRY-02 (fixed, batch 1) | "Can be cancelled" | `OrderService::cancel_all_working` (`order_service.cpp:627-629`), `cancellable_count` (`orders_panel.cpp:49-50`), and a looser rule for a single cancel (`orders_panel.cpp:369-371`, `order_service.cpp:383-387`) | `OrderService::cancellable(const TrackedOrder&)` (DEF-06) |
| DRY-03 | The 30 s confirmation lifetime and its expiry | `kConfirmationMs` (`order_service.cpp:25`) and `kConfirmMs` (`order_ticket.cpp:30`); the dialog computes its own `expires_at` from the wall clock (`order_ticket.cpp:741-742`), a few ms after the service's (`order_service.cpp:566`) | Show `c->expires_at` and use the service's clock. Today the dialog can enable Place order just after the service's confirmation expired; `submit` then refuses, fail-closed |
| DRY-04 | The final states | `market::order_state_terminal` (`broker.cpp:104-107`); SQL literals `'filled', 'cancelled', 'rejected', 'replaced'` (`journal.cpp:293`); the Closed tab's list (`orders_panel.cpp:74`) | Build the SQL list from `order_state_key` over the final states |
| DRY-05 | Side and type wire text | `"BUY"/"SELL"`, `"MKT"/"LMT"` at `journal.cpp:108`, `:110`, `:146`, `:148`, `:213`, `:215`, `:246`, `:355`; `ib_orders.cpp:187`, `:189`, `:555`, `:557`; `orders_panel.cpp:144` | `side_key`/`side_from_key` and `type_key`/`type_from_key` beside `order_state_key` in `broker.hpp` |
| DRY-06 | "Reconcile this broker on the next turn of the event loop" | `QPointer` + `QTimer::singleShot(0, …reconcile(id))` at `order_service.cpp:245-248`, `:1040-1043`, `:1104-1107`, `:1174-1178` | A private `schedule_reconcile(broker)` |
| DRY-07 (fixed, batch 1: `OrderService::journal_local`) | A local `OrderUpdate` for the journal | `send` (`order_service.cpp:720-726`), `set_state` (`:901-908`), `mark_resolved` (`:1276-1283`) | One `local_update(o, state, message)` |
| DRY-08 | Alpaca "update for ref and id" | `update_from(TradeOrder{id, wire_client_id(ref)}, …)` and `TradeOrder none; none.client_order_id = …` at `alpaca_trading.cpp:973`, `:980`, `:1015`, `:1023`, `:1025`, `:1034`, `:1040`, `:1050`, `:1077`, `:1084`, `:1091` | `publish_for(ref, id, state, source, message, refused)` |
| DRY-09 | "Working or pending" state lists | `pending_or_working`, `pending_state` (`order_service.cpp:43-47`), `ack_timeout` (`:933`), `live_next` (`:1088`), `cancel_all_working` (`:628-629`), `OrdersModel::in_tab` (`orders_panel.cpp:71-77`), demo (`demo_broker.cpp:261`, `:366`) | Predicates in `broker.hpp` next to `order_state_terminal` |
| DRY-10 | Dead branch | `OrdersModel::cell_text` "Symbol": both sides of the `?:` are `display_name()` (`orders_panel.cpp:141`) | Drop the conditional |
| DRY-11 | Dead statement | The `ExecDetails` handler ends with `if (e.client_id != client_id_) return;` (`ib_orders.cpp:76`) | Remove it, or add the intended work after it |

---

## Efficiency

### PERF-01 `OrderService::order()` is a linear scan, called per table cell

**Status: fixed (batch 2, #52).** `order()` reads `by_ref_`.

`order()` walks the deque (`order_service.cpp:840-844`). `find()` uses the `by_ref_` index (`:861-864`), and both return the
first order with the ref, so `order()` can use the index with no change in behaviour. `OrdersModel::data` calls `order(row)`
→ `svc_->order(ref)` for each cell and role: display (`orders_panel.cpp:133`), tooltip (`:163`) and foreground (`:191`). A
repaint costs rows × columns × roles × N. With "Show earlier orders" on, N is the whole journal.

### PERF-02 The journal grows on every reconcile

**Status: fixed (batch 2, #52).** `on_update` returns before journaling a status that repeats a settled order exactly (`is_echo`:
Working, PartiallyFilled or final, no pending change, the same state, status, ids, fill count, message and details).
`on_execution` does the same for an execution the order already holds unchanged; a later commission still counts. Everything
else goes the whole way, as before. Test: "a reconcile adds nothing to the journal for orders and executions that haven't
changed" (`[trading][journal]`).

`on_update` appends every `OrderUpdate` before it checks whether anything changed (`order_service.cpp:1069`). A reconcile
republishes every open and completed order (IB `ib_orders.cpp:659-660`; Alpaca `alpaca_trading.cpp:1135-1154`; demo
`demo_broker.cpp:245`). Reconcile runs often:
- on each connect (`order_service.cpp:243-249`)
- each time the Orders panel is shown (`orders_panel.cpp:445`)
- on Refresh and Check again
- after each warning or error (`order_service.cpp:1039-1043`, `:1173-1179`)
- after each Alpaca stream reconnect (`alpaca_trading.cpp:833-834`)

`order_event` gains a row per reported order each time, and `load()` replays them all. Executions are deduplicated by
`UNIQUE (source, exec_id)`; status events have no natural key (`RUNTIME_MODEL.md` §1.1). Skip the append when a non-final
echo matches the in-memory order: same state, `broker_status`, filled and details. That drops exact duplicates without
inventing a key.

### PERF-03 Every order change rebuilds the Transactions table

**Status: fixed (batch 2, #52).** `OrderService::executions_changed` is emitted from `on_execution` and `load_journal` only, once
per event-loop turn, and `main.cpp` wires it to the portfolio instead of `orders_changed`. Covered by the PERF-02 test (no
signal for a reconcile; one for two executions in one turn).

`orders_changed` is wired to `BrokerPortfolioService::executions_changed` (`main.cpp:316-317`). `changed()` emits it on every
order update (`order_service.cpp:891`). `PortfolioPanel::refresh_transactions` then copies every execution through
`executions_of` (`order_service.cpp:1353-1359`). It also makes a new `QTableWidgetItem` per cell and runs
`resizeColumnsToContents` (`portfolio_panel.cpp:395-416`). A reconcile of N orders does this N times on the GUI thread
(PERF-02). Emit `executions_changed` only from `on_execution` and `load_journal`, and coalesce it with a 0 ms single-shot.

### PERF-04 Start-up reads a year of journal to keep 3 days

**Status: fixed (batch 4, #54).** With DEF-03's decision nothing read is dropped. `OrderJournal::load` decides which orders
to read once, in the op statement; the event statement reads those orders' events by ref (`json_each` over the kept refs,
index `order_event_ref`) instead of computing the final set again. The journal-load test checks that each kept order's state
comes from its events.

`load(start_of_year)` reads every `order_op` and `order_event` row of the year and parses their JSON. It does this under the
store lock on the GUI thread, after a blocking flush (`journal.cpp:284-398`). `load_journal` then drops each finished order
older than 3 days (`order_service.cpp:1329-1331`). The `kept` filter decides "final" with a `MAX(id) … GROUP BY order_ref`
over all of `order_event`. It runs once per statement, twice per load (`journal.cpp:290-294`, `:300`, `:329-330`). It uses
the last reported state (`order_current`'s rule), not `fold_state`. That only reads more than needed: whenever the last
state event is final, the fold is final too. (One case was the other way round: a rejection only an error reported, with a
fill that outranks it. The start left such an order from an earlier year out until 0021's DE7.) Put the 3-day rule into the SQL `since` for finished orders, and compute the
final set once. DEF-03 decides what the portfolio needs.

### PERF-05 The Orders panel recounts everything on each change

**Status: fixed (batch 2, #52).** `OrdersModel::counts` counts the four tabs in one pass with the day computed once
(`OrdersModel::Day`), and the panel recounts once per event-loop turn; the Unknown banner still follows at once. Test: "the
Orders panel's tab counts follow the orders" (`[trading][ui]`).

On every `orders_changed` and `unknown_changed`, `refresh_counts` recounts all four tabs over every order
(`orders_panel.cpp:295-301`, `:340-346`, `:82-88`). Each count runs `in_tab`, with two `QDateTime` conversions per order in
`same_day` (`:32-34`, `:68-80`). `update_actions` adds `cancellable_count` (`:44-53`). With PERF-02, a reconcile of N orders
costs on the order of N² `QDateTime` conversions. Coalesce the refresh, or keep the counts as orders change tab.

### PERF-06 The confirmation hash serialises the request again at each step

**Status: closed, no change (owner's decision, 2026-12-13).** The hash at `submit` is the check that the order sent is the
order the owner confirmed, so it has to be computed again from the draft as it stands then; caching it would remove the
check. `record_op`'s serialisation is a different document (`payload_json` adds the new `order_ref` and `replaces_ref`;
DOC-03). Each costs a JSON document and a SHA-256 over a few hundred bytes per click, which is small next to the network
round trip that follows.

`payload_hash` builds the request's JSON and a SHA-256 at `confirm` (`order_service.cpp:561`). It does so again at `submit`
(`:598`) and for each cancel (`:620`, also per order in `cancel_all_working`). `record_op` serialises the request once more
(`journal.cpp:171-175`). Small on its own; worth folding into the DOC-03 change.

---

## Checked and found sound

- **Order across topics.** `DataHub` keeps FIFO per subscription, not across `OrdersTopic` and `ExecutionsTopic`
  (`hub.cpp:153-190`), so an execution can be applied before the status published just before it. The rules tolerate
  this:
  - final states stay final (`fold_state`)
  - an outside order made from an execution is matched later by `perm_ref`
  - `on_execution` leaves a pending order's state alone (`order_service.cpp:1229`)
- **Position copies in validation.** `validate_order` reads the position list from the hub up to five times per run
  (`positions_complete`, `position`, `available_to_close`). `PositionList` holds a `QVector`, which is implicitly shared, so
  these copies are reference-count bumps.
- **Journal-before-dispatch.** Every place, amend and cancel commits `order_op` with `StoreWriter::run` before the router
  is called (`order_service.cpp:695-699`, `:762`), and a failed commit sends nothing.
- **Cancel exemptions.** A cancel skips the trading switch and the live sign-off but not `account.unknown`
  (`order_service.cpp:343-346`), and Alpaca skips `write_gate` for it (`alpaca_trading.cpp:1068-1071`), as decision 0011
  says.

## Open questions (behaviour of the brokers, not of the code)

- **Q-1.** If Alpaca accepts a PATCH (200) and later sends `order_replace_rejected`, does it also send an event for the
  replacement? If not, the replacement stays Submitting until its ack timer makes it Unknown. `on_warning`'s reconcile
  (`order_service.cpp:1039-1043`) may then find it in neither list. Check on paper.
  **Read again after #53: a defect on the app's side, whatever Alpaca sends.** The 200 reply publishes the replacement as an
  order (`alpaca_trading.cpp:1017`). `order_replace_rejected` names the old order, and `undo_pending`
  (`order_service.cpp:1104`) restores it and clears `replaced_by`, but leaves the replacement as it is. Once the reply has
  made it Working, its ack timer is gone; if Alpaca reports it in neither list, no reconcile changes it, and the Working tab
  shows an order that doesn't exist. First in the order below.
- **Q-2.** The app never calls `reqAutoOpenOrders`, so an order entered in TWS shows only after a reconcile, and its row is
  a snapshot until the next one (`USER_JOURNEYS.md` §4.2). Is that the intended v1 behaviour? A stale Working outside close
  counts in the netting and lowers what can be closed (the safe direction).
  **Decided (owner, 2026-12-13): intended for v1.** An order entered in TWS appears at the next reconcile and is a snapshot
  until the one after. `reqAutoOpenOrders` works only on client id 0 and binds new TWS orders to that client, and a stale
  Working outside close only lowers what can be closed.

## Remaining work

Batches 1 to 4 (#51 to #54) fixed every finding they scheduled. In order, the rest:

1. **Q-1**: on a refused Alpaca replace, settle the replacement as well (Rejected unless it has fills). Test: a fake that
   answers 200, then sends `order_replace_rejected` for the old order.
2. **A test for the order fingerprint** (#52). A waiting op is refused only when a field in `order_key`
   (`order_service.cpp:59`) changes. One section per field that validation reads, and a comment on `TrackedOrder`, so a new
   field can't be left out. Before step 4 rewrites the state checks.
3. **DRY-03**: the confirmation dialog shows the service's `expires_at`, on the service's clock; `kConfirmMs` goes.
4. **DRY-09 with DRY-04 and DRY-10**: state predicates in `broker.hpp` beside `order_state_terminal`, used by the order
   service, the Orders panel and the demo; the journal's SQL list of final states built from `order_state_key`.
5. **DRY-06 and DRY-01**: `schedule_reconcile(broker)` and `recent_key(...)` in `order_service.cpp`.
6. **DRY-05**: `side_key`/`type_key` shared by the journal and the Orders panel. Not `ib_orders.cpp`: IB's wire values only
   happen to match the journal's.
7. **DRY-08**: one `publish_for(...)` for the Alpaca router's eleven update builders. Independent of the rest.
8. **DRY-11**: delete the dead `return` in the `ExecDetails` handler, with the next IB change.

The four journal columns that were never written (DOC-02) are settled in #56: three are written and `order_op.perm_id` is
dropped. Closed without a change: PERF-06 and Q-2.
