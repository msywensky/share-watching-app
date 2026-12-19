# Handoff: bracket orders (2026-12-19, after B8)

Where the bracket work stands, for whoever picks it up next. The plan is `docs/bracket-orders-plan.md` (phases B0 to
B10), and its decisions are in `docs/decisions/0018-*`. Each phase has an "As built" note in the plan. `docs/STATUS.md`
has one row per phase.

## State

| Phase | State | Branch / PR |
|---|---|---|
| B0 plan, B1 stop orders, B2 service and journal, B3 IB, B4 Alpaca, B5 order lines | Merged into `main` | #82, #83, #85, #87, #88, #90 |
| B6 placing a bracket on the chart, B7 working brackets | Merged into `main` | #92 (with #93) |
| B8 hardening and the owner's paper check | Built, to review | `feat/bracket-b8` |
| B9 IB order conditions (a paper spike first), B10 option brackets | Not started: B9 next | |

On B8 (Windows MSVC): the full `swa_tests` (one known skip) and `ntf_tests` pass, after both reviews.

## Waiting on the owner

- **B3 paper check (IB).** Run the `[.ib-live]` bracket case and the B3 checklist in the plan, and put the results in 0018.
- **B4 paper check (Alpaca):**
  - D8 (can a held leg be replaced?);
  - the REST group fields;
  - the stream's leg events;
  - cancelling one order cancels all;
  - partial fills.

  Put the results in 0018. `bracket_leg_modify` stays false on Alpaca until D8 is answered.
- **B6 on paper.** Place a bracket from the chart on each broker.
- **B7 on paper.**
  - Drag a stop and a target on IB, with the switch on and off.
  - Cancel exits and Flatten on each broker.
  - The close warning on a trading day.
  - A decision: should a dragged line on a LIVE account always ask, whatever the switch says? Today the switch applies to
    paper and live alike; the prompt shows the LIVE badge.
- **B8 paper session.** The checklist is in 0018, "B8 paper session". It covers both brokers: place, modify, one exit
  filling, cancel, Flatten, a partial sale with the warning and then the flag, an exit cancelled outside the app, and D8.
  It also asks for the gallery's screenshots (`SWA_BRACKET_GALLERY=<dir>`).
- **The netting.** It is not relaxed: B8 waits for the B3 and B4 partial-fill checks. If both brokers shrink the exits to
  a partial fill, `bracket_exit_hold` could count the filled part only, with tests.

## Known, not fixed

- **A leg replaced on Alpaca's dashboard.** Alpaca's replace makes a new order, which the app doesn't link to the
  bracket: the leg drops out of the bracket's lines and card. This depends on D8, and is in the paper checklist.
- **The flag can flicker.** After a partial sale under working exits, the positions may arrive before the sale's
  execution. Until the fill is in, the flag reads "Position 10, exits for 14". This is display only.
- **The open-position line and the Trades layer** both draw an open line on the same account (0016 O8). Whether one
  gives way is the owner's question in the checklist.
- **The flag plate's contrast.** In the light theme the flag is white ink on amber, as the tags are (about 2.9:1). The
  owner decides from the gallery whether the plates, and the tags, take dark ink.
- **A market entry with both exits gone** has no line to carry the flag; the card shows it.
- **A leg the broker never had** (an Unknown leg no reconcile names) keeps Flatten refused until the owner closes the
  position from the order ticket after checking at the broker. Nothing moves such a leg out of Unknown once the entry
  has filled.

## B9: what to do next

Plan B9 starts with a paper spike on IB, before any code:
- Does IB accept a price condition on an attached child order?
- Do the children stay one OCA group?
- What happens without real-time data for the underlying?

The answers go in 0018. If IB says no, the plan comes back for review. Then: price conditions in `encode_place_order`
(from IB's public documentation only), the `conditional_exits` capability, and reading the app's own conditions back
from openOrder.

## Conventions that bit us

- PRs go to the fork only: `gh pr create --repo msywensky/share-watching-app --base <base> ...`.
- Commit messages use Conventional Commit prefixes and end with the Co-Authored-By line.
- Every phase updates, in the same change:
  - STATUS;
  - RUNTIME_MODEL (runtime state);
  - `orm.json` (Setting keys or store changes);
  - the traceability doc;
  - the plan's "As built";
  - CLAUDE.md's test list (new test files).
- Each phase runs the `code-reviewer` and `trading-safety-reviewer` agents, then mutation-checks the key fixes.
  - When mutation-checking by editing files in place, write the restored file fresh. A restored old timestamp makes
    ninja skip the rebuild, and the binary keeps the mutation.
  - Quote Catch2 test names that contain an apostrophe carefully in the shell.
- Chart order-line tests need prices inside the bars' range (9.5 to 10.5 in the rigs): the lines never change the price
  scale, so a line outside the range has no tag to hit.
- The demo broker's test switches are in `DemoBroker::Options` (not `Faults`); B6 added `no_stop_bracket_entry`.
  `Faults` has the per-call ones: `bracket_lose_leg` makes a persistent Unknown leg, `delay_dispatch_ms` past the ops'
  deadline makes a later refusal, `cancel_outside` a cancel in TWS.
- The chart ticket's quantity starts at 1: a test that wants 10 sets `quantity_box()`.
- An Alpaca test reading the recorder right after a reconcile callback must wait: the hub delivers its updates queued.
- Catch2 splits a test spec at a comma: name such a test by a wildcard prefix.
