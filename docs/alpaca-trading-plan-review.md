# Review: Alpaca trading plan (`docs/alpaca-trading-plan.md`)

Reviewed 2026-12-12 against `docs/alpaca-trading-plan.md` (written 2026-12-12), the project
conventions in CLAUDE.md, and Alpaca's public documentation as of that date (WebSocket
streaming, Working with /orders, Replace Order, Get Order by Client Order ID, Options
Trading Overview, Get an option contract, Account Activities, Idempotency, Websocket
Streaming). Checked by fetching the live docs; where a page did not settle a point, it is
listed as unverified.

## Summary

Yes — starting A0 and A1 is reasonable, provided the decision-record contradiction
(decision 9 vs the owner decision vs A2/A4) is fixed before `0013` is written, because A0
bakes the decisions into a permanent record. The plan gets the hard parts right: no resend
of ambiguous sends, journal-before-send, no reply-as-state, paper-first, and
positions-derived close intent with a completeness gate. The Alpaca facts I could check are
mostly accurate, with one real doc-consistency problem (activity type names) and a few
load-bearing assumptions (second `trade_updates` connection, `done_for_day`) that the plan
defers to "measure later" but that A3/A5 depend on. The biggest technical gap is that the
order lane's failure classification is incomplete (a 429 or other bodyless 4xx is assigned
to neither "refusal" nor "Unknown/lookup"), and the mid-session loss of `trade_updates` is
not wired into the dispatch gate.

## Findings

### Blockers

None. Nothing in A0/A1 requires a measurement that hasn't been scheduled, and A1 is
read-only.

### Major

1. **Decision 9 contradicts the owner decision, A2 item 6, A4 item 4, and the A4 exit
   criteria — and it isn't marked.** Owner decision 1 explicitly says the app does *not*
   check covered shares/uncovered shorts ("This covers approval levels, buying power,
   covered shares, uncovered shorts and the expiry cut-off (decision 9)"). A2 item 6 says
   "The app doesn't check approval levels, buying power, covered shares…". A4 item 4 says
   "The app doesn't check approval levels, buying power, covered shares or uncovered shorts
   (decision 9)". A4's exit expects "an uncovered short call is rejected by Alpaca with the
   reject shown." But decision 9 says "Uncovered short options are refused in the app… a
   put without the cash to cover it, is refused before it is sent." Three citations of
   decision 9, two opposite rules. **Fix:** pick one. The owner decision is the later,
   explicit instruction, so decision 9 should be rewritten or struck. Do this while writing
   `0013` in A0, not after.

2. **The order lane never classifies a 429 (or a bodyless 4xx).** Decision 3 enumerates
   ambiguous sends as "timeout, dropped connection, 5xx or unparseable reply → Unknown".
   Decision 8 maps 403/422/404 with a code to refusals. A `429 Too Many Requests` falls in
   neither bucket, and decision 5's lane ("never retries") means a 429'd POST is either
   silently dropped or misreported as "rejected". If reported as rejected, the ticket shows
   a clean rejection for an order whose arrival is unknown. **Fix:** state that any response
   without a definitive, parseable Alpaca error document (timeout, reset, 5xx, 429,
   unparseable 4xx) goes to Unknown + lookup; only a documented 4xx code with a body is a
   refusal. Apply the same to PATCH and DELETE. Also note the plan never says what the lane
   does on 429 for *reads* (scheduler backoff is unspecified there).

3. **Mid-session loss of `trade_updates` is not in the dispatch gate.** A0 item 4 blocks
   trading only when the *startup* connection is refused. If the stream drops mid-session
   and reconnect keeps failing, orders can still be sent — they will execute and fill with
   no fill events arriving until the next reconcile. A5 item 4 covers a second *instance*,
   but not this. A5's dispatch gate lists "a lost quote, a reconnect, an expired
   confirmation" but not "order-updates stream down". **Fix:** add "updates stream not
   connected (after reconnect attempts are exhausted)" as a dispatch-blocker in A5 item 1,
   and specify the block lifts only after a successful reconnect **and** a reconcile that
   confirms no missed fills.

4. **`done_for_day` is unmapped and is the normal terminal state of every unfilled DAY
   order.** Every day orders don't fill, they will emit `done_for_day`; per Still-open 8 and
   A3 item 5 it becomes Unknown and "stays visible until the owner resolves it". Within days
   of paper testing the Orders dock is full of false alarms, which trains the owner to
   dismiss Unknowns — exactly the state decision 11 relies on being rare and meaningful.
   **Fix:** treat `done_for_day` (and arguably `expired`) as mapped terminal states in A3,
   with the raw status kept, or at minimum not as "unresolved"; reserve Unknown for
   genuinely unrecognized events. Needs only one measurement at the first market open.

5. **A5's second-instance mitigation assumes Alpaca refuses a second `trade_updates`
   connection (Still open 6) — unverified.** If Alpaca allows N connections, both instances
   receive both orders' events, each shows the other's orders as "outside the app", and both
   can trade the same account concurrently — the exact failure A5 item 4 exists to prevent,
   with no fallback in the plan. **Fix:** don't make the mechanism depend on an unmeasured
   broker behavior. Add an app-side guard (lock file/flag in the data directory, or a
   "another instance may be connected to this account" interlock) and treat Alpaca's refusal,
   if any, as a bonus signal. Measure Still open 6 *before* A5's design is frozen, not in
   parallel with it.

### Minor

6. **Activity-type names in the plan contradict the docs.** Still open 3 says the fill
   activity type is unknown; the Account Activities reference documents `FILL` (with
   `cum_qty`/`leaves_qty`). The plan's `OPEXC`/`OPTRD` come from the options *overview*
   pages (broker-facing examples), while the Trading API activities reference lists `OPXRC`
   (exercise), `OPASN` (assignment) and `OPEXP` (expiry), with no `OPTRD`. **Fix:** cite
   `FILL` as the documented name (keep a paper confirmation), and mark all option NTA names
   "verify on paper" rather than asserting them.

7. **A3 item 3, "the complete last-sent order is kept for retries"** reads as if the PATCH
   may be retried, which decision 3 forbids. Presumably it means the journal retains the
   last sent payload for crash recovery. **Fix:** state explicitly that the new
   `client_order_id` minted for the PATCH is written to the journal **before** the PATCH is
   sent (the same rule as the POST in A3 item 1). Otherwise the crash-during-PATCH recovery
   rests entirely on following `replaced_by` from the old order — workable, but it should be
   stated, not implicit.

8. **Decision 1 wording.** "A replacement that Alpaca rejects leaves the original order as
   it was" is wrong in the common race: if the original already filled, it is not "as it
   was", it is filled. The behavior (don't touch the original; record the rejection) is
   right; the wording isn't. One-line fix.

9. **Restart semantics of the positions cache isn't stated.** A1 requires `complete == false`
   until the first full read after start; make it explicit that persisted positions from
   disk are never loaded as `complete` — they may be displayed, but must not authorize a
   close. This closes the crash → stale-list → close-sized-on-stale-data path.

10. **Corporate actions / symbol changes are unhandled.** An overnight split changes held
    qty; an OCC root change changes option symbols; a cached `broker_contract` can go stale
    silently. Low severity (Alpaca rejects intent mismatches as a backstop), but the plan
    should say positions and contracts are re-validated after every reconnect, not only on
    the 30 s timer.

11. **Duplicate-order guard across the ticket.** Nothing in A3/A4 stops the ticket from
    submitting a second order for a symbol that already has a working one. If deliberate,
    say so in the plan; if not, it's a cheap duplicate guard. (Question, not a defect.)

12. **PDT terminology.** Owner decision 4 is fine in intent; note that for margin accounts
    the operative framework is FINRA's intraday-margin rule rather than the legacy
    day-trade-call numbers, and neither is predictable by the app. No change needed; don't
    write PDT numbers into code later.

### Checked and found sound

- PATCH semantics: new order id, no `type` field, buying-power reservation for the larger
  of the two orders, cannot-replace statuses, `qty must be > filled_qty`, options example
  exists — matches current docs.
- Error-code mapping by `40310000`/`42210000`/`40410000` with messages unmatched — correct;
  `position intent mismatch, inferred: X, specified: Y` with `42210000` is verbatim from the
  docs.
- `trade_updates` auth/listen handshake, JSON vs MessagePack, text vs binary frames, paper
  stream being binary, `execution_id`/`position_qty` on fill events — matches the streaming
  doc.
- Option contract lookup (`GET /v2/options/contracts/{symbol_or_id}`), `ppind`, `size` vs
  `multiplier`, `deliverables` only in the list call, `40410000` on not found — matches.
- Decision 4 (reply is a receipt; state from stream/reconcile), decision 5 (separate order
  lane), decision 6 (host-based paper flag), decision 7 (no crossing zero), decision 11
  (Unknown, never guessed) — internally consistent and consistent with the project's safety
  rules (journal-before-send, no resend of ambiguous sends).
- Phase ordering and numbering; A3 market-open gating; A4's dependency on A3's state
  machine; exit criteria for A3/A4/A5 are owner-executable and don't require fills on a
  closed market.
- The option `avg_entry_price` interpretation in A1 item 4 (per share, cost basis =
  qty × price × 100) matches the docs' example.

## Unverified claims, and how to verify on paper

Items 4 and 10 gate details of A3; item 6 gates A1/A4 position bookkeeping; item 2 gates A5;
the rest are confirmation, not architecture.

1. **Trading API rate limit (Still open 2)** — not documented anywhere I could find (only
   the Broker API limit page exists, and it publishes no numbers). Verify by reading
   `X-RateLimit-*`-style headers on Trading API responses and observing the first 429; set
   the lane bucket below it. The plan's method is fine once it targets response headers
   rather than "breakage".
2. **Second `trade_updates` connection refusal (Still open 6)** — no doc states the limit.
   Open a second connection with the same keys and record the response/error frame. Needed
   *before* A5's design is frozen, not in parallel with it.
3. **Duplicate `client_order_id` (Still open 1)** — POST twice with the same id on paper;
   record HTTP status and body. Low consequence either way (the app never resends by
   design), but record the result.
4. **`partial_fill` carries `execution_id` (Still open 4)** — the docs' JSON example shows
   `execution_id` only on `fill`. Confirm on paper (large limit sell at the bid) before the
   A3 state machine assumes it.
5. **Replace race (Still open 5)** — hard to force deterministically (amend a resting order
   the moment it starts filling). If not observed in N attempts, record "not observed;
   state machine tolerates out-of-order `replaced`/`fill`" — which the design already does,
   so this is not blocking.
6. **`position_qty` units on option fill events** — the docs' examples are equity or mleg.
   Confirm whether it counts contracts or underlying shares. If shares, A1 item 3's
   "update position from fills" corrupts option positions; fall back to re-reading positions.
7. **Activity type names** — `FILL` is documented; `OPXRC` vs `OPEXC` differ between doc
   pages and `OPTRD` appears only in the options-overview pages. Verify all three on paper
   (A3 item 6).
8. **Paper stream frame encoding** — docs say paper uses binary frames but don't say whether
   the bytes are MessagePack or JSON. Dump one raw frame and log it; the decoder already
   handles both, so this is confirmation only.
9. **`expired` vs `done_for_day` timing (Still open 11, and finding 4)** — place an unfilled
   DAY limit order and a market-on-close-ish order; record exactly which event arrives and
   when. This settles finding 4.
10. **`done_for_day` / `held` / `pending_review` reachability (Still open 8)** — may never
    occur on paper. If never observed, keep them Unknown but map documented event names to
    something other than "unresolved" so the Orders dock doesn't cry wolf.

## Measurements that must precede design decisions vs. those that don't

- **Before design:** Still open 2 (A0's default bucket value — needs a method, not just
  "measure"), Still open 6 (A5 mitigation shape), Still open 3 (A3's reconcile query; docs
  already answer this — just use `FILL`), Still open 4 (A3's PARTIALLY_FILLED path),
  option-fill `position_qty` units (A1/A4 position bookkeeping).
- **Can wait for the phase that consumes them:** Still open 1, 5, 7, 8, 9, 10, 11.
- Still open 8 should not wait for A5 or later — it should land in A3, otherwise every
  unfilled DAY order is permanently "Unknown" from the first day of testing.

## Resolution in the plan

Applied in `docs/alpaca-trading-plan.md`:

- Finding 1: owner decision 1, A2 item 6, A4 item 4 and the A4 exit now say the same thing as decision 9. The uncovered-short
  check stays, because the owner asked for it to be restored after the first answer. Decision 9 was not struck.
- Findings 2 and 8: decision 3 lists the ambiguous cases, decision 8 says only a documented 4xx with a parseable body is a refusal, and decision 1 is reworded.
- Finding 3: A5 item 1 blocks sends while the order-updates stream is down, and lifts the block only after a reconnect and a clean reconcile.
- Finding 4: `done_for_day` is shown as ended for the day and not counted as unresolved. Its final state is to be measured at the first open.
- Finding 5: A5 item 4 uses a local lock file. The plan also says a local lock cannot see a second machine.
- Finding 6: A3 and the API table cite `FILL`. Option activity names are marked for verification (Still open 13).
- Finding 7: the PATCH's new client id and payload are journaled before the request is sent.
- Finding 9: positions from an earlier run are never `complete`.
- Finding 10: positions and contracts are re-read after each reconnect.
- Finding 12: the plan writes no PDT numbers into code.
- Unverified claim 6: the app no longer computes positions from `position_qty` (A1 item 3), so its units don't matter for bookkeeping.

Not applied: finding 11 (a duplicate-order guard). It is an owner question and is not in the plan yet.
