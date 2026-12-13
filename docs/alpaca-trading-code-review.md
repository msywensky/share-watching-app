# Review: Alpaca trading code (phases A0–A3) against the plan

Reviewed 2026-12-12. Scope: the uncommitted working tree (new `src/alpaca/alpaca_trading.{hpp,cpp}`, the Alpaca REST/stream/entry/history changes, the order lane in `src/market/net.{hpp,cpp}`, `OrderService::track_unknown`, the portfolio panel's Available column, the tests, and the docs) against `docs/alpaca-trading-plan.md`, `docs/decisions/0013-alpaca-trading.md`, `docs/RUNTIME_MODEL.md` and `docs/data-model/orm.json`.

Method: read every changed file; traced the order path from the ticket to the journal; built and ran the full `swa_tests` suite (green: 416 test cases, 1 skipped, 11,914 assertions, `ctest -LE perf` green). Nothing in this change has touched a real Alpaca account; the owner's paper checks in the A3 exit criteria are pending, and every finding below that needs a real account is marked as such.

**Bottom line: do not point this at an account with real money. Even for paper trading, fix the three blockers first.** The code is careful in the places that matter most (journal before send, never resend, ambiguous → Unknown + lookup, cancels not gated, empty-id DELETE/PATCH refused), and the tests are real tests against a realistic fake. But the review found defects the fake cannot see: a cross-restart fill double-count that corrupts the journal's fill accounting, a trading path coupled to the *market-data* stream rather than the *trading* connection, and a stuck PendingReplace state. There are also undocumented deviations from the plan that 0013 does not record.

---

## Blockers

### B1. Fills are double-counted after a restart — the cumulative-quantity watermark is session-only

`AlpacaOrderRouter::filled_hw_` and `seen_execs_` are in memory only (`alpaca_trading.cpp:267`, `RUNTIME_MODEL.md` says so). The dedupe rule for fills is "publish only when the order's cumulative quantity passes what was already published" (`alpaca_trading.cpp:824-838`). After a restart the watermark is 0, so the first reconcile re-publishes every fill in its window (first run: 3 days back) from the FILL activities.

Those re-published executions carry the **activity's id**, which is not the stream's `execution_id` (the code assumes this: `alpaca_trading.cpp:1110`, "unmeasured, plan Still open 3"). `OrderService::on_execution` keys executions by `exec_id` (`order_service.cpp:1203-1206`), so the journal now holds the same fill twice under two ids. `TrackedOrder::filled()` sums the executions map (`order_service.cpp:60-68`), so:

- a 2-share order with one share filled before the restart reads as **2 filled** after the restart (Filled);
- `avg_fill`, `commission` and the netting in `available_to_close` (`order_service.cpp:274-308`) are all wrong; the over-counted `filled()` under-allows closes (fail-closed, but wrong) and inflates the order's reported quantity.

0013 claims "This holds whether or not Alpaca's activity id matches the stream's execution id" — that is true only within a session. The owner's own A3 exit sequence (a market buy that fills, then a restart with an order open) hits this whenever a fill happened before the restart and the ids don't match.

**Fix:** make the dedupe restart-safe. Either seed `filled_hw_` from the journal at startup (the journal's executions carry `cum_qty`; take the max per broker order id), or dedupe in `OrderService::on_execution` by (broker_order_id, cum_qty) — an execution whose `cum_qty` does not exceed the max already journaled for that order is a duplicate, not a new fill. The second is smaller and survives a broker id change. Also note the fallback path (`x.cum_qty <= 0`) double-publishes even within a session, because the activity id and the stream's execution id differ; treat a missing `cum_qty` as un-deduplicable and log it loudly.

### B2. Trading is coupled to the market-data stream, not to the trading connection

`OrderService::account_refusal` refuses every order unless `b->status.state == "connected"` (`order_service.cpp:339-341`), and `positions_complete` requires the same (`order_service.cpp:257-264`). For IB that status is the TWS connection — the trading connection. For Alpaca, `BrokerStatusTopic{alpaca}` is published by `AlpacaLiveProvider` (`alpaca_live.cpp:705-726`) — it is the **market-data** stream's state, not the trade-updates stream's and not the account REST read's.

Consequences, all fail-closed but all wrong:

- If the market-data stream is down (data entitlement refused, Alpaca data outage, or simply still "connecting" at startup) while REST and the trade-updates stream are healthy, every order is refused with *"Account PA•••567 is not on the broker's current login."* — a false statement; the account is on the login.
- `positions_complete` is false, so a **closing** order is refused with *"the broker's positions aren't loaded"* even though the positions were just read from REST and are complete.
- The trade-updates stream being down does **not** show up here at all; it is gated separately in `write_gate()` (`alpaca_trading.cpp:771-780`). Two different connections, one status word.

**Fix:** publish the trading-relevant status for the Alpaca broker — e.g. the account read's result and the trade-updates stream's state — as the `BrokerStatusTopic{alpaca}` the order service reads, or drop the `state == "connected"` requirement for brokers whose status comes from a data stream (the account gates in `trading_blocked()` and the stream gate in `write_gate()` already cover trading safety; `positions_complete` should hinge on the position list's own `complete` flag and generation, which it already carries).

### B3. An ambiguous PATCH can leave the original order PendingReplace forever

At send time, `OrderService` creates the replacement order and sets the original to `PendingReplace`; the 10 s ack timer is armed only for the **new** ref (`order_service.cpp:755-760`, `arm_ack_timer(watched)` with `watched = ref`). The original order gets no timer.

If the PATCH's reply is lost (timeout, 500, dropped connection — the case the code handles as "unclear", `alpaca_trading.cpp:1007-1009`):

- the router looks up the **new** ref; if the replace never landed, Alpaca has no such order → the new order is published Unknown ("Alpaca has no order with this client order id");
- the original order stays `PendingReplace`. The reconcile's open-orders read publishes it as Working with its **old** details; `on_update` takes the `cur == PendingReplace && live_next` branch, `amend_landed()` is false (old qty ≠ the amend's new total), and it does `changed(*o); return;` — the state never leaves `PendingReplace` (`order_service.cpp:1110-1124`).

It stays that way until a restart (the journal reloads non-terminal states as Unknown) or until the owner cancels the order. Until then the netting counts the pending amend's larger quantity forever, and the ticket refuses any further amend ("An earlier change to this order isn't confirmed…", `order_service.cpp:387-392`). This is a special case of the plan's Still-open 1 / 0013's open item (1) ("Closed-orders reconcile filters by submit time… Fix: look up each working or Unknown order by id") — but it is worse for the original order than "Working": it wedges the amend path, not just the state display.

**Fix:** arm the ack timer for the original order too when an amend is sent (or give it one at `PendingReplace` entry), and when that timer ends in Unknown — or when the lookup for the replacement finds nothing — unwind the original order's pending amend (`restore_pending` to `before_change` with the reason). Separately, the closed-orders reconcile needs the fix 0013 already names: look up each Working/Unknown order by id instead of filtering by `after=`.

---

## Major

### M1. The 200 reply is treated as a state change — undocumented deviation from decision 4

Decision 4 (0013) and plan A3 item 1 both say the REST reply is a receipt, not a state change; the state stays Submitting until a `new`/`accepted` event or a reconcile read confirms it. The code publishes the order from the reply:

- place: `publish_record(o, state_for_status(o.status), "order_status")` on any 200 with an id (`alpaca_trading.cpp:934-940`);
- amend: the replacement order is published from the reply the same way (`alpaca_trading.cpp:980-990`).

The old order is correctly held at PendingReplace (Replaced comes only from the event/reconcile), so the dangerous half of decision 4 is honoured. But the new order goes straight to Working (or whatever the reply's status maps to), skipping Submitting. It is truthful (a 200 with an id means Alpaca accepted the order) and arguably better UX, but it contradicts the written decision, and it is not recorded in 0013 as a deviation. Either document it in 0013 ("the reply's status is accepted as the new order's first state; the old order's state still comes only from the stream") or keep the reply as a receipt and let the `new` event drive the state. Do not leave the decision record contradicting the code.

### M2. A refused cancel restores the order to Working — a 404 means Alpaca has no record of it

On a definite refusal of a cancel (e.g. Alpaca's `40410000` "order not found"), the router publishes Unknown with `warning_only`/`change_refused`/`Refused::Cancel` (`alpaca_trading.cpp:1036-1043`). `OrderService::on_warning` → `undo_pending(…, Change::Cancel)` → `restore_pending` puts the order back to `before_change` — **Working** — with Alpaca's message as a warning (`order_service.cpp:1020-1044`). The order is unknown to Alpaca; it is not Working. The reconcile that `on_warning` triggers will not fix it: the open read won't find it, and the closed read is bounded by `after=last_reconcile-60s` (or submit-time semantics, per the plan's Still-open 1), so a recently-placed order that vanished stays invisible to it.

The order can sit in the dock as Working forever, and the owner may then amend it (a PATCH to an order Alpaca doesn't have → another refusal) or count it in the netting. **Fix:** when a change-refusal names the order as unknown (404 / `40410000`), the order should go to Unknown with the reason, not back to `before_change`. The warning path needs an "order not found" case, or the router should publish a non-warning Unknown for a 404 on a cancel/amend of an order Alpaca can't find.

### M3. `replaced_by` is wiped by the `replaced` event — the journal loses the old→new link

`map_trade_event` builds `u.replaced_by = OrderHandle{kId, {}, o.replaced_by}` — **empty `order_ref`** (`alpaca_trading.cpp:644`). `OrderService::on_update` then does `o->replaced_by = u.replaced_by->order_ref` — overwriting the link `OrderService` set at send time (`target->replaced_by = new ref`) with an empty string, and `find("")` finds nothing, so the new order's `replaces` is never set (`order_service.cpp:1152-1155`). The journal persists `replaced_by: ""` (`journal.cpp:210`). Decision 2 says "the journal keeps the chain through the ids, so a lookup always finds the order the app sent last" — this breaks it across restart.

0013 lists this as open item (5) and calls it "still open". It is a small, well-understood fix: the router sees the `new` event for the replacement (it carries the replacement's `id` **and** its `client_order_id`, which the router chose). Keep a `broker_order_id → client_order_id` map for the orders this app sent (or learn it at the PATCH reply) and fill in `replaced_by->order_ref`. This should land before A4, not after.

### M4. A dashboard order with a UUID client id is app-owned — the netting and the ticket treat it as ours

`is_app_order_ref` is `QUuid::fromString(...).isNull() == false` (`alpaca_trading.cpp:599`). Alpaca's own app generates UUID client order ids, so an order entered on the dashboard is `app_owned` for `OrderService`: it is netted in `available_to_close`, counted against the limits, and offered for amend in the ticket (the read-only "outside the app" path is not taken). 0013 lists this as open item (3) and names the fix: a prefix on the app's refs (e.g. `swa-<uuid>`), with `is_app_order_ref` checking the prefix. It is cheap, it removes a whole class of "the app touched an order it didn't place" bugs, and it also makes the journal's origin unambiguous. Do it before A4.

### M5. After a mid-session drop, an order can be sent before the reconcile has run — and a failed reconcile blocks nothing

On `Listening`, the router sets `listening_ = true` and immediately calls `reconcile_reads(…)` with the result discarded (`alpaca_trading.cpp:807-815`). `write_gate()` only checks `listening_` (`alpaca_trading.cpp:775-779`). So the moment the stream reconnects, the owner can place an order while the reads that would discover fills that happened during the outage are still in flight — the netting can be sized against a stale position.

Worse, if those reads fail (REST down, 5xx), `listening_` stays true and nothing blocks the write; the order goes out blind. The plan's A5 dispatch gate says trading resumes only after a reconnect **and** a reconcile that finds no missed fills; 0013 defers that gate to A5, which is fair, but the gap should at least be closed for the window between reconnect and reconcile completion.

**Fix (small):** a `reconciling_` flag: set it in `on_stream_state(Listening)`, clear it in `reconcile_reads`'s completion (success or failure — but on failure keep writes blocked and say so). `write_gate()` refuses while it is set. That is the A5 rule, minus the missed-fills audit.

### M6. done_for_day orders are unamendable and uncancellable in the ticket until manually resolved

`state_for_status("done_for_day")` is Unknown (correct, never guessed), and `OrderService::validate_order` refuses any op on an Unknown order — including a **cancel** (`order_service.cpp:378-381`). Every unfilled DAY order reaches `done_for_day`, so after the first market close the Orders dock holds Unknowns that the owner cannot cancel from the ticket; the only exit is the dock's resolve button. The plan says `done_for_day` "must not look like a fault" — in the dock it doesn't (it's excluded from the unresolved count, `order_service.cpp:853-859`), but the ticket still treats it as broken.

**Fix:** either map `done_for_day` to a resolvable state in the ticket (allow cancel, refuse amend with "Alpaca has ended this order for the day"), or let `validate_order` permit a cancel on a `done_for_day` Unknown. Needs the owner's call, since it touches the Unknown contract.

### M7. The docs were not updated honestly — stale claims in four places

- `docs/decisions/0013-alpaca-trading.md:3` — "Status: accepted for phases A0 and A1", and the "Phase A0 and A1 as built" section says "The router (`AlpacaOrderRouter`) refuses every order… The stream is not started yet". Both are stale: A2 and A3 are built, the router sends orders, the stream is started. The later sections say so, but the front matter and the A0/A1 section read as current.
- `docs/requirements-traceability.md` — the A0–A1 row describes `AlpacaOrderRouter` as "refuses every order in A0"; the A3 row is accurate.
- `docs/STATUS.md` — the A0 row says "no behaviour change"; the change adds `market::Orders` to the Alpaca entry's features, so the ticket's Alpaca entry points appear. A0's exit criterion as written is already false.
- `docs/data-model/orm.json` (F27 note) — "stocks hold status and exchange"; the daily asset refresh writes **exchange only** (`alpaca_entry.cpp:96`), only the resolve path writes status. And the note doesn't mention that the daily-refresh rows are written with `fetched_at` = now (fine, but it is why the cache works).
- `src/alpaca/alpaca_trading.hpp:2-6` and `alpaca_entry.cpp:108` — header comments still describe A0/A1 ("no orders sent", "refuses every order until A3").
- The plan itself (`alpaca-trading-plan.md`) is status "proposed; phases A0 to A3 built" — that part is accurate.

Also: 0013 does not record the source-retention of each reconcile read (plan A3 item 6 requires it), and the requirements-traceability A0 row cites "`parse_error` (a refusal needs a 4xx with a code; 429 is not one)" which is accurate.

### M8. Positions are never re-read after a trade-updates reconnect or after a fill — acknowledged, but it is a netting risk, not just a display lag

0013 open item (4) lists it. The consequences are larger than the note suggests: `available_to_close` nets against the position list plus held-back executions, and held-back only covers fills received **after** the list's as-of time (`order_service.cpp:280-307`). A fill that arrives, is recorded, and is then followed by a reconcile-triggered reconnect does not refresh the list; the next close is sized against a list that predates the fill plus the held-back executions — which is correct — but the portfolio panel and `held()` show the old quantity indefinitely (the 30 s timer only runs while trading is on for the account). The plan A1 items 3 and 8 both require the re-read on reconnect. This is the one A1 item that is simply missing; wire `account_.reload()` into the router's `Listening` handler and after each fill, as 0013 already promises.

---

## Minor

1. **The lane's rate is not a registry setting.** Plan A0 item 3: "Its rate is a registry setting… defaults to 60." The lane is constructed with the hard-coded default (`alpaca_trading.cpp:88`, `lane_(std::move(order_transport))` at `:673`). Make it a setting (or at least a constant named in one place) before A5 measures the real limit.
2. **A refused trade-updates connection never retries and the write-gate message is wrong.** `ReconnectPolicy::clear_refusal()` is never called; once `State::Refused`, the stream never reconnects until an app restart (contrast the live-data stream's "until the key changes" path). And `write_gate()` says "the app is connecting to Alpaca's trade updates" — for the refused case it is not connecting and never will be. Say "Alpaca refused the trade-updates connection; trading is blocked until the keys are fixed and the app is restarted."
3. **A fill event with no `execution_id` is silently dropped** (`alpaca_trading.cpp:661`). No execution is published; the position/netting never sees the fill until the next reconcile. The docs say fills carry it, but "the app doesn't map it yet" should at least `qWarning`.
4. **`or_zero` maps an unparseable `qty` to 0** and `update_from` publishes `filled = 0`; a fill with a garbage `qty` journal-records a 0-quantity execution. Harmless today; log it.
5. **`update_from` maps any non-`market` type to Limit** (`alpaca_trading.cpp:552`). Out of scope (stop orders are not supported), but a stop order would be reported to the ticket as a limit order. Return Unknown for types the app doesn't know.
6. **A non-standard option's multiplier is hard-coded to 100 in `parse_positions`** (`alpaca_trading.cpp:118`); an adjusted contract's position shows the wrong multiplier. The contract record knows better; the position should carry it or mark the kind without a multiplier.
7. **Missing `size` counts as standard** in `contract_from` (`alpaca_trading.cpp:492`: `!isfinite(size) || …`). A contract whose size the API omits passes the standard check. The multiplier check still guards the common case; treat a missing size as unknown, not standard.
8. **The fills read takes one page of 100** (`alpaca_trading.cpp:1100`, no pagination) — 0013 open item (8). Before any live trading this must page or bound the window by `last_reconcile_` (it does have `after=`, so the window is bounded; 100 fills in one reconcile interval is plausible on a busy account).
9. **The closed-orders reconcile filters by `after=`** — 0013 open item (1); see B3. Note the `after=` semantics in Alpaca's orders API are submit-time, which is exactly why an order placed before the window that ended during the outage is invisible. The fix (look up each Working/Unknown order by id) is small and should land with B3.
10. **`test_alpaca.cpp:741`** — comment says "from phase A2" on the `provides(market::Orders)` check; the flag landed with A0's entry change. Nit.
11. **`broker_conformance.hpp`** — `broker_id_of` is a reasonable accommodation, but the suite's `place_op` does not set `still_valid`, so the conformance "an op the order service no longer holds valid is refused" case exercises only the generation/still_valid path, not Alpaca's write-gate ordering. Fine as is.
12. **The fake pushes frames as text only.** The paper stream is documented to use binary MessagePack frames; `frame_json` is unit-tested for both, but the stream's `binaryMessageReceived → on_text` path is never exercised end-to-end. Add a binary frame to `FakeOrderBook::push` for one test.
13. **No "drop mid-order that reconciles" test** — plan A3 item 9 lists it; the suite covers reconcile-after-the-fact and unclear-send, but not stream-drop → fill at Alpaca → reconnect → reconcile publishes the missed fill. This is the test that would have caught B1's sibling case.
14. **`AlpacaOrderLane`'s 60 s default timeout** (`net.hpp:36`) — 0013 open item (7). The ack timer (10 s) fires first, so the user sees Unknown at 10 s; the reply at 60 s then re-publishes (possibly flipping Working → Unknown → Working). Consider a shorter timeout for the lane's requests, or suppress the reply's state when the ack timer already fired.
15. **`amend`'s 200 publishes the replacement as Working before the `replaced` event arrives** — see M1; if you keep the reply-as-state behaviour, at least hold the replacement at Submitting until its `new` event, mirroring the place path's treatment of the original.
16. **`AlpacaAccount` refreshes only while trading is on** — the portfolio shows quantities from the last read for the whole session otherwise. The plan A1 item 3 asks only for the 30 s timer while trading is on, so this is conformant; but the owner should know the portfolio's quantities go stale all day if trading is off. Consider a slower timer (e.g. 5 min) whenever the portfolio panel is visible.
17. **`positions_complete` and `account_refusal` also gate on the live-data `BrokerStatusTopic`** — see B2; if you fix B2 by publishing the trading status from the trade-updates stream, the portfolio panel's PAPER/LIVE badge and the status bar's masked account number keep working unchanged (they read the same topic).
18. **`requirements-traceability.md` A0 row** says "`AlpacaOrderRouter` (refuses every order in A0)" — stale (see M7); the A3 row is the accurate one.
19. **`docs/STATUS.md` A0 row** "no behaviour change" — stale (see M7).
20. **`docs/decisions/0013` "Phase A0 and A1 as built"** — stale (see M7). Also the A0/A1 section says "The stream is not started yet", which directly contradicts the A3 section; a reader who stops after the first section is misinformed.

---

## Plan-conformance checklist (A0–A3)

**A0 — foundations**
1. Registry entry with `account()`/`router()`, built in `main.cpp`, offered on all platforms — **done** (`alpaca_entry.cpp:53-54`, `:177`).
2. Capabilities (LMT/MKT, DAY, whole shares, `modify_keeps_id` false, `options` false, `preview` false) — **done** (`alpaca_trading.cpp:679-691`).
3. Order lane, own transport and bucket, `op_problem()` at the write, never retries — **done**, except the rate is not a registry setting (Minor 1) and the default is unmeasured (Still open 2, acknowledged).
4. Trade-updates connection on a `FeedThread` with `ReconnectPolicy`, ordered hub delivery — **done**; the "blocked: order updates unavailable" state is only a write-gate refusal, never surfaced in Settings or the status bar, and the refusal never retries (Minor 2).
5. Settings → Trading lists Alpaca accounts — **not done** (no change to the Trading page in this diff; the accounts do appear once read, via `orders.accounts()`, so this may be satisfied by the existing page — verify).
6. Docs in the same change — **done**, but see M7 (stale claims) and the missing source-retention note for the reconcile reads (plan A3 item 6).
7. `orm.json` note — **done**, but see M7 (the note's "stocks hold status and exchange" is wrong for the daily-refresh rows).

**A1 — account and positions (read-only)**
1. `AlpacaAccount : IBrokerAccount`, reads `/v2/account` and `/v2/positions` on start and each reconnect — **partial**: on start and on the 30 s timer, yes; on each trade-updates reconnect, **no** (M8; 0013 open item 4).
2. Account gates as refusals with reasons — **done** (`trading_blocked()`, applied in `account_refusal`).
3. Refresh after each fill and on a 30 s timer — **timer done**; after each fill, **no** (M8).
4. Option `avg_cost` per premium point; docs' example in tests — **done** (`parse_positions`, `test_alpaca_trading.cpp` "positions: shorts are negative…").
5. Portfolio panel shows Alpaca positions; `qty_available` shown — **done** (Available column, `portfolio_panel.cpp:94,151`). Broker label: via the account selector/PAPER-LIVE badge, not a per-row column — acceptable.
6. `BrokerStatusTopic{alpaca}` with paper flags; status bar masks to last 3 — **done** (`main_window.cpp:179-188`, `base::mask_account`).
7. Synthetic-JSON tests (account, stock, short option, fractional, docs' example, empty list, failed read → incomplete) — **done**.
8. Restart never treats stored positions as complete — **done** (nothing is persisted; `positions_` starts nullopt).

**A2 — contracts and ticket quotes**
1. `resolve()` by symbol/OCC, cache in `broker_contract`, `InflightMerger` — **done**.
2. Refusals with reasons; multiplier/size from the record — **done**, except the `deliverables` check is absent (documented deviation in 0013 — the single-contract endpoint doesn't return them; a contract with differing deliverables and size/multiplier 100 would pass; "check on paper before a live order" — the owner must do this).
3. Tick ladders, values unmeasured — **done as defaults**, acknowledged (Still open 7).
4. Live market order needs SIP; paper accepts any feed — **done** (`market_order_feed_ok`, enforced at the write; freshness stays with the order service's quote-age rule — correct layering).
5. Mixed-case option resolves by OCC symbol — **done**, tested.
6. Uncovered shorts refused before send — **not applicable yet** (A4; the check is an order-time check).
7. Tests — **done** (resolve, ladders, mixed-case 404, failed lookup not stored, concurrent lookups merged).

**A3 — stock orders, paper**
1. Place; journal before send; reply is a receipt — **journal before send: done**; reply-as-receipt: **no** (M1).
2. Ambiguous send → Unknown + lookup by `client_order_id`; never resent — **done**, tested (unclear place looked up, not resent).
3. Amend as replace; new `client_order_id`; journal before PATCH; old order PendingReplace until the event — **done**, with the stuck-PendingReplace edge (B3) and the `replaced_by` wipe (M3).
4. Cancel; 204 → PendingCancel; final state from the event/reconcile; never refused by `op_problem` for the blocked case — **done** for the stream gate; the generation check still applies to cancels (consistent with IB; decision 0011's "cancels are never checked" refers to `still_valid`, which cancels don't carry). The 404-restore-to-Working bug is M2.
5. Status stream; event table; `done_for_day` labelled and not counted as unresolved — **done**, tested (`[trading][counts]`, `state_for_status` cases). The `accepted`-as-Working deviation is documented in 0013 with a sound reason (the 10 s Submitting timeout).
6. Reconcile on each connect and at start: open orders, closed since last reconcile, FILL activities, positions — **partial**: three reads done; positions are **not** re-read by the reconcile (M8); the closed-orders `after=` filter has the known submit-time hole (Still open 1 / B3); the fills read takes one page (Minor 8); source retention is not recorded in 0013.
7. Outside orders shown read-only — **done**, tested; the UUID-collision caveat is M4 (open item 3).
8. Market orders regular-session only; `price_for(Strict)` on live — **done** (generic order-service checks + the SIP gate at the write).
9. Tests — **mostly done**: place/amend/cancel/lookup/fill-once/outside/stale-generation/reconcile/status-table/conformance. **Missing**: the drop-mid-order-then-reconcile test (Minor 13), and the replace-race test against the fake (the fake pushes `replaced` before `new` synchronously, so the out-of-order case is only half-exercised).

---

## What the tests do and don't prove

The suite is genuinely good: 50 `[alpaca][trading]` cases against a fake that owns a WebSocket server and an in-memory book; the conformance suite runs against it; the account/positions/parse/lane/stream/router paths are all covered; `[trading][counts]` covers the `done_for_day` exclusion. All green, and the earlier crash (reply callback on freed memory) is fixed with the `alive_` token, which the review confirms is used consistently.

The fake cannot see: real Alpaca's frame types (text vs binary in the wild), the real `trade_updates` event ordering, the real `FILL` activity's fields (`cum_qty`, the id), the replace race, the second-connection refusal, the rate limit, and the actual status names Alpaca sends. Every one of those is a "Still open" item that needs the owner's paper account. **None of the owner's paper exit criteria have been run.** The code review can and did find B1–B3 by reading; the paper run will find more.

---

## Strengths

- Journal-before-send, never-resend, ambiguous → Unknown + lookup: implemented as written, including for the amend's new ref and for the 404 "not found" case.
- The order lane is separate from the REST scheduler, with its own transport — decision 5 honoured in structure.
- Cancels are not gated by the stream gate (they are still gated by the generation check, as for IB).
- `DELETE`/`PATCH` with an empty broker order id are refused before any request — the cancel-all foot-gun is closed and tested.
- `done_for_day` is not counted as unresolved (0011-style "don't train the owner to dismiss Unknowns").
- The `alive_` liveness token fixes a real use-after-free class; every reply callback that touches the router uses it.
- The paper flag comes from the host, fails closed on any unknown host, and reaches `OrderService` through the one publisher of `BrokerStatusTopic{alpaca}`.
- Positions are never complete from an earlier run; a failed read leaves the list incomplete and `held()` returns nullopt — nothing is sized against a stale list at startup.
- The docs (0013, STATUS, traceability, RUNTIME_MODEL, orm.json) were updated in the same change — the process is right even where the content is stale (M7).

---

## Recommended order of work

1. **B1** (journal/`on_execution` dedupe by cum_qty, or seed the watermark from the journal) — with a test: fill before restart, restart, reconcile, assert `filled()` is unchanged.
2. **B2** (publish the trading status from the trade-updates stream / account read, or drop the `state == "connected"` requirement for Alpaca) — with a test: data stream down, trading still possible.
3. **B3** (ack timer for the replaced order + the closed-orders by-id lookup) — with a test: ambiguous PATCH, replace never landed, assert the original order returns to Working/Unknown and the netting releases the pending amend.
4. **M3** and **M4** (fill in `replaced_by->order_ref` from the `new` event; prefix the app's refs) — both small; do them now, not in A5.
5. **M1, M2, M5, M6** — M1 by documenting the deviation in 0013 or aligning; M2 needs an "order not found" case in `on_warning`; M5 is a `reconciling_` flag; M6 needs the owner's call.
6. **M7** — fix the four stale docs in the same change as the code that made them stale.
7. Then the owner's paper exit criteria for A3, and only then A4. Do not start A4 until B1–B3 are closed and the paper run has happened; A4 adds options, where every one of these bugs costs 100× more per contract.

**Not reviewed here:** live-trading enablement (A5, correctly untouched), the option path (A4, not started), and Alpaca's actual API behaviour (Still-open 1–13, all unmeasured). The plan's own rule applies: if a paper measurement contradicts the plan, the plan changes before the code does.

---

## Disposition (response, 2026-12-12)

Each finding was checked against the code before anything changed. "Fixed" means code and a test; "Documented" means
the decision record says why it stays; "Open" means it is not done. Details are in 0013, "Review fixes".

| Item | Disposition | Note |
|---|---|---|
| B1 double-counted fills | Fixed | `OrderService::on_execution` drops an execution the held total already covers. The review said the journal reloads `cum_qty`; it does not, so the sum is used. |
| B2 trading coupled to the data stream | Fixed | `IOrderRouter::status_gates_trading()`; Alpaca returns false. IB unchanged. |
| B3 PendingReplace stuck | Fixed in part | Replacement Rejected undoes the change. The wedge needs `pending_amend`, which replace mode never sets, so it applied to in-place amends only. Closed-orders by-id lookup is still open. |
| M1 reply treated as state | Documented | Kept: a 200 with an id is acceptance. Plan item 4 and 0013 say so. |
| M2 refused cancel back to Working | Fixed | A 404 is Unknown, not a warning. |
| M3 `replaced_by` wiped | Fixed | `OrderService` keeps the send-time link. |
| M4 dashboard orders app-owned | Fixed | `swa-` prefix on every client id; a bare UUID is outside the app. |
| M5 writes before the reconcile | Fixed | `reconciling_` gate; a failed read keeps writes blocked. |
| M6 `done_for_day` not cancellable | Owner's call | Recommendation: leave it. Alpaca has ended the order; the dock's resolve is the exit. |
| M7 stale docs | Fixed | 0013 (status, A0/A1), plan, STATUS, traceability, orm note, header comments. |
| M8 positions not re-read | Fixed | Reload on each stream reconnect and after each new fill. |
| Minor 2 refused stream message | Fixed | Says the connection was refused, not that it is connecting. Retry is still not attempted. |
| Minor 7 missing size | Fixed | Not standard. |
| Minor 10 comment | Fixed | |
| Minor 14 lane timeout | Fixed for writes | 10 s on place, amend and cancel. |
| Minor 1, 3, 4, 5, 6, 8, 12, 13, 16 | Open | Listed in 0013 "Review fixes", with reasons. 8 must be fixed before live use. |
| Minor 9 closed-orders `after=` | Open | The lookup by id for working orders is the next A3 item. |
| Minor 15, 17 to 20 | Done or documented | Covered by M1, B2 and M7. |

**Corrections to the review** (checked against the code): the journal does not read `cum_qty` back; the `pending_amend`
wedge applies to in-place amends, not to Alpaca's replace mode; the daily asset refresh's `0` for `fetched_at` is
replaced with the write time by the store, so those rows are not stale.

**What this does not settle.** The fake cannot show Alpaca's real behaviour. The owner's paper checks in the A3 exit
sequence have not been run, and A4 should not start until they have.
