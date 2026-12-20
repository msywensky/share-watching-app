# Handoff: bracket orders (2026-12-19, after B9)

Where the bracket work stands, for whoever picks it up next. The plan is `docs/bracket-orders-plan.md` (phases B0 to
B10), and its decisions are in `docs/decisions/0018-*`. Each phase has an "As built" note in the plan. `docs/STATUS.md`
has one row per phase.

## State

| Phase | State | Branch / PR |
|---|---|---|
| B0 plan, B1 stop orders, B2 service and journal, B3 IB, B4 Alpaca, B5 order lines | Merged into `main` | #82, #83, #85, #87, #88, #90 |
| B6 placing a bracket on the chart, B7 working brackets | Merged into `main` | #92 (with #93) |
| B8 hardening and the owner's paper check | Merged into `main` | #94 |
| B9 IB order conditions (the paper spike, then the groundwork) | Built, to review | `feat/bracket-b9` |
| B10 option brackets on the chart (IB) | Not started: next | |

On B9 (Windows MSVC): the full `swa_tests` (one known skip) and `ntf_tests` pass.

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
- **Older builds.** Don't run a build from before B9 on a data folder with option brackets open: it would amend an exit
  without its condition (0018, "Older builds").
- **B9: conditions without market data.** The spike couldn't answer what IB does with a price condition on a stock the
  account has no real-time data for: SPY and NSRGY both had it. If some underlying lacks a subscription, run the spike
  with `SWA_IB_SPIKE_NODATA=<symbol>` (0018, "B9 paper spike"). Until then B10 refuses an option bracket whose
  underlying the app can't see live from IB.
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

## B10: what to do next

B9 left these in place (0018, "B9 as built"):
- `market::PriceTrigger` on `OrderRequest`;
- IB's encoding and read-back, re-sent with every modify;
- `conditional_exits`, true on IB only;
- `op_problem`'s refusal by every other router;
- the order service's `trigger.*` and `amend.trigger` checks;
- the "conditions changed outside" rule.

B10 builds on them:
- `validate_bracket`: lift `bracket.options` for IB, and give the exits their triggers. The ticket fills in their method
  and regular hours, from two new Settings → Trading fields (proposed defaults: the last price, regular hours only).
- Refuse an option bracket whose underlying the app can't see live from IB, a real-time stream (the spike's caveat).
- A dragged exit line moves its trigger's level: an amend of `request.trigger->price` (an amend may change nothing else
  of it).
- The ticket's contract picker, the underlying-price lines with "≈" option prices, and the "Held by IB" note.
- The paper check, in regular hours:
  - SPY crosses a level, IB sends the exit, and which price triggers it;
  - whether IB still reports the condition on an exit after it fired. If it drops it, every fired exit reads as
    "conditions changed outside", and that needs a rule.

From B9's reviews, for B10:
- `BracketDraft::legs()` copies the entry's request, a trigger included, into both exits. B10 must clear it and set
  each exit's trigger itself.
- Round a trigger's level to the watched contract's tick before the confirmation. `amend_landed` compares levels
  within 1e-9, and the spike only sent whole cents: if IB rounds a level, the amend never lands, and the order stays
  `order.amend.pending`.
- `current_request` doesn't remap `trigger.instrument` (an id local to one store file). Nothing reads it yet.
- A report that changes the type and the conditions together takes only the type. Amends are refused either way.
- Make a build refuse trading on an orders store newer than it knows (0018, "Older builds"), and bump the store's
  version when option brackets go live.
- B10's ticket and confirmation must show the trigger's level: an amend carries the order's trigger, the broker's
  level included.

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
- IB names an attached child's OCA group itself (seen on paper in B9). A modify must carry the group TWS reports:
  re-sending the app's own name is refused with 10326, and the order is left as it was. The router does this through
  `legs_`; a hand-written live test must do it too.
- The B9 spike needs regular hours only for what fires. On a weekend IB holds every order with warning 399, which is
  enough for acceptance, the OCA group, the read-back and a modify.
