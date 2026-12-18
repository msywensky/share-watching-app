# Handoff: bracket orders (2026-12-18)

Where the bracket work stands, for whoever picks it up next. The plan is `docs/bracket-orders-plan.md` (phases B0 to
B10), and its decisions are in `docs/decisions/0018-*`. Each phase has an "As built" note in the plan. `docs/STATUS.md`
has one row per phase.

## State

| Phase | State | Branch / PR |
|---|---|---|
| B0 plan, B1 stop orders, B2 service and journal, B3 IB, B4 Alpaca | Merged into `main` | #82, #83, #85, #87, #88 |
| B5 order lines on the chart (display only) | Open, on `main` | `feat/bracket-b5`, #90 |
| B6 placing a bracket on the chart | Open, stacked on B5 | `feat/bracket-b6`, #92 (base `feat/bracket-b5`; retarget to `main` once #90 merges) |
| B7 working brackets | Not started: next | (stack on `feat/bracket-b6` while #92 is open) |
| B8 to B10 | Not started | |

On B6 (macOS): full `swa_tests` passes (789 cases), and so does `ntf_tests`.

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
- **Windows CI.** It has failed two order-ticket layout tests on `main` since #84. The cause predates the bracket work.

## B7: what to do next

Scope (plan B7):
- dragging a working line to modify it, behind a Settings switch (default "ask"), with a prompt and Undo;
- the Held and Working · OCO labels;
- the filled entry becoming the open-position line;
- Cancel exits and Flatten (D5);
- the warning 15 minutes before the close (D6, from the calendar, so early closes count).

Tests: see the plan's B7 entry.

Where to start:
- **Dragging.** `ChartView` already drags **draft** lines by ref (`Drag::OrderLine`, `drag_ref_`, `order_drag_moved` /
  `order_drag_finished`), and only lines with `OrderLine::draft`.
  - B7 adds working lines: those with `OrderLine::grip` set, which is the app's own Working or PartiallyFilled orders
    (`ui::chart_orders`).
  - A bracket leg is draggable only where the router has `bracket_leg_modify`.
  - Keep acting on order refs, never overlay indices: B5's review found a wrong-order cancel from stale indices.
- **Modifying.** A modify goes through `OrderService` (validate, confirm, submit with an Amend draft), as the Orders panel's
  amend does. A refusal puts the line back. Order state changes only through the service's apply rule.
- **Settings.** The new key `chart_order_drag_confirm` (default true) is already named in the plan's "Store changes".
  Record it in `docs/data-model/orm.json` (the Setting note and `checked_against`).
- **Labels.** HELD and WORKING · OCO already come from the service (`held`, entry fills summed over the chain).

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
