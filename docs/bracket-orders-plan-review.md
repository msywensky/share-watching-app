# Review: Bracket orders plan (`docs/bracket-orders-plan.md`)

Reviewed 2026-12-16 against `docs/bracket-orders-plan.md` and `docs/decisions/0018-bracket-orders.md`, both at `14ee2a3`, and against the code they cite. Written by Claude, reviewed by the owner.

## Summary

The design is sound. Making a bracket three ordinary orders that share a `bracket_id` — one
confirmation over three payloads, one `journal` transaction for the three ops, all state derived
from `order_op`/`order_event` — reuses the order path's existing invariants instead of inventing a
parallel one, and it is the only shape consistent with RUNTIME_MODEL 2.1. Phasing (demo and
conformance first via B2, IB and Alpaca behind it, options last behind a paper spike) is right, and
the scope cuts (options trigger on the underlying only, no app-held exits, chart is the only entry
point) are the right ones. The code references in the plan were spot-checked and are accurate:
`OrderRequest`/`BrokerCapabilities` (`src/market/broker.hpp:56,185`), `encode_place_order`
carrying `transmit`/`parent_id`/`oca_group` (`src/ibproto/ib_messages_orders.cpp:105-109`), the
"conditions the app doesn't read" string (`src/ib/ib_orders.cpp:566`), `available_to_close`
netting (`src/trading/order_service.cpp:390`), `implied_vol` (`src/market/black_scholes.hpp:36`),
`contextMenuEvent` (`src/chart/chart_view.cpp:3014`).

Two things will bite before B2 lands as designed (findings 1 and 2), one state the plan misses
entirely (finding 3), and one warning signal the design implies but the plan never writes down
(finding 5). None of these are structural; all are fixable in the plan text.

## Findings

### Blockers (fix in the plan before B1/B2 starts)

1. **The stock exits are never linked to each other.** B9 puts the option exits in one OCA group;
   B3 writes entry/target/stop with `parentId` and never says how one exit's fill cancels the
   other. If IB's attached-child semantics cancel the sibling, the plan must say so explicitly and
   B3's paper check must verify it. If they do not, both exits can fill in a fast gap and the
   "both exits fill" risk in the plan is a design outcome, not a race. The encoder already writes
   `oca_group` (`ib_messages_orders.cpp:106`), so one shared OCA group on the two children is
   free either way. The Risks section assumes an OCA exists; the phases never create one. Decide,
   write it in B3, and make the demo broker and the conformance suite match (an exit fill cancels
   the sibling, or does not, as decided).

2. **The netting rule under-counts in the partial-fill case, or relies on an unverified broker
   behaviour.** "Exits count in `available_to_close` only up to the quantity their entry has
   filled" is only safe if the broker shrinks (or cancels) the exit to the filled quantity after a
   partial fill followed by a cancel — which is exactly what D4 defers to paper. `available_to_close`
   today subtracts each working order's *own* remaining quantity (`order_service.cpp:412-424`),
   i.e. the exit's 100, not the entry's 40. If a broker keeps the exit at full size, the owner is
   shown more available quantity than exists and the app can send a sell that, with the exit,
   exceeds the position. Fix: net the exit by its own remaining working quantity (which the app
   already tracks via `filled()`), capped by whatever the paper checks establish the broker
   actually does — never by the entry's fill alone. Until the paper checks land, implement the
   conservative reading.

3. **Orphaned exits when the entry dies without filling.** The plan covers cancel-by-the-app and
   fill paths, but not: a Day entry that expires unfilled, a broker-side *rejection* of the entry,
   or a cancel of the entry placed from TWS. Do the held children then linger forever, work
   forever, or get cancelled by the broker? The plan must answer this and put it on the B3/B4
   paper checklists ("what happens to held children when the entry expires / is rejected / is
   cancelled outside the app"), and reconcile must at least flag — preferably cancel or refuse
   resolution of — any working exit whose entry is terminal. As written, an exit can outlive its
   bracket and open an unintended position later.

### Major

4. **Reduced positions are not detected.** If the owner reduces or closes the position outside
   the bracket (TWS, the Alpaca dashboard, the ticket after the exits are working), the exits can
   oversell into a short. The app cannot prevent it, but nothing in the plan detects it either.
   The Risks section flags "both exits filled more than the entry" only after the fact. Add a
   working-state check and warning: when a bracket's combined exit quantity exceeds the current
   position (or turns a partial position through zero), surface it in the Orders dock and on the
   chart tag, the same way the both-exits-filled flag is described. Note this interacts with
   finding 2: the same signal belongs in both places.

5. **The warning for closing the position manually is missing where the exits live.**
   Related but distinct: an owner who wants out *now* has no in-app path except Flatten, and no
   warning that selling normally will leave the exits working. One line in the plan (and one on the
   position/exit context or Orders row) closes this: "position reduced; exits still working for
   N".

6. **"At most the set offset away" (stop-limit rule) references a setting that does not exist.**
   No `Setting` key, no default, no spec. Either define the key (name, default, range) in the plan
   and in B2's `Setting` list, or drop the clause and keep only the tick-ladder rule.

### Minor

7. **Stop-limit exits are unsafe in exactly the fast-gap case and get no extra scrutiny.** A
   stop-limit leg does not become a market order; it can fail to fill precisely when the stop
   matters. The plan routes both through the same "stop" path with the same SIP-style reasoning
   it applies to stop entries, which is sound for *entries* (stop becomes market) but not for
   *exits*. Add one line to Risks (or to the stop-limit choice in the ticket/confirmation): a
   stop-limit exit may not execute in a gap; that is the owner's trade-off for price certainty.

8. **"with the rate limit holding the three together" (B3) is undefined under load.** State the
   failure mode: if the rate limiter cannot fit all three, do all three wait as a block (and what
   cancels them if the owner cancels the draft meanwhile), or is partial dispatch allowed? The
   existing crash-gate language covers journal→dispatch, but not partial dispatch *within*
   `dispatch_bracket`; one clause ("the group waits and is cancelled as a unit; never a subset")
   suffices.

9. **D1/D2 widen the drag surface to every working order, but the phases only test brackets.**
   D1 recommends that any of the app's working orders be draggable, and D2 makes foreign orders
   read-only; B5–B7 only exercise bracket legs. Add explicit tests: a refused amend on a non-bracket
   order (e.g. an Alpaca order with `bracket_leg_modify` false) puts its line back, and a foreign
   order's tag shows no drag or ×. Also note the deliberate coupling D1 introduces: the chart's
   trading account chip inherits the Trades-layer account setting (0016 O3) — worth one sentence in
   B5 so it doesn't read as accidental coupling later.

10. **B9 should note the market-data dependency of conditions.** IB evaluates price conditions on
    its servers using IB's market data; an underlying the account has no data rights for may never
    trigger the exit, and the app would show a healthy-looking bracket that cannot fire. One line
    in B9's paper-check list (underlying used in the spike must be one the account subscribes to;
    record the data-rights caveat in the decision record).

11. **Partial dispatch within `dispatch_bracket` vs. journal crash.** The plan's crash gate covers
    "dying after the intent leaves three maybe-sent orders that reconcile resolves like single
    orders". Make explicit that this also covers the window *during* `dispatch_bracket` between the
    first and third write (reconcile cancels untransmitted orders of ours, including children of an
    entry that was rejected or expired), so no additional code path is needed — or if one is
    needed (e.g. the app must itself sweep children), say so.

12. **`Held` state should be named against IB/Alpaca status vocabulary** (IB `PreSubmitted`, Alpaca
    legs in held status) so reconcile and the UI agree on the mapping; today the plan says
    "PreSubmitted children of an unfilled entry are shown as Held" but the reverse mapping (what
    Alpaca reports for a bracket leg) is not pinned down. Reconcile's behaviour for a held child
    whose parent is gone (finding 3) hinges on this.

### Paper-check additions (B3/B4/B9 checklists)

- Does one attached child's fill cancel the sibling (IB), or is one OCA group required (Alpaca's
  `bracket` class — does it also cancel the sibling?).
- What are held children after (a) entry expires unfilled at the close, (b) entry rejected at
  placement, (c) entry cancelled from TWS/dashboard.
- Partial entry fill followed by entry cancel: do the exits shrink to the filled quantity, stay at
  original size, or get cancelled (both brokers)? This decides finding 2.
- B9 spike: the data-rights caveat above; and confirm conditions on attached children are accepted
  and the children stay one OCA group.

### Doc nits

- Line 55: `swa_atr` exists as a plugin; the plan is right not to load it, but B6 should state the
  new ATR function lands next to the plugin's implementation (or duplicates its math with a golden
  vector test) so the two cannot drift silently.
- Finding 6 covers the undefined "set offset". Replace with the tick-ladder rule or a named,
  defaulted Setting.
- D6's "without a sound" is unexplained; one clause ("a sound would compete with the chart's
  alerts") is enough.
- The mockup reference says "an option bracket held by the app, which the owner then ruled out" —
  consider striking that screen from the mockup or marking it ruled out in place, so future readers
  don't re-litigate it.

## What was verified

Code facts cited in the plan were spot-checked at `14ee2a3`: `BrokerCapabilities` fields,
`OrderRequest` (no stop price), `encode_place_order` (no conditions written; `oca_group`,
`parent_id`, `transmit` carried), `available_to_close` netting on the closing side, journal
`record_op` single-row-before-dispatch, `position_effect`/`confirm`/`submit` flow,
`implied_vol`/`price` in `swa_market`, `swa_atr` plugin, `contextMenuEvent` location, and the
"conditions the app doesn't read" path. Broker-side behaviour (IB sibling cancel, Alpaca leg
resizing, rejection semantics) was **not** verified against live documents or a paper session; it
is all flagged above for the paper checks the plan already schedules.
