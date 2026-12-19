# Handoff: bracket orders (2026-12-18, after B7)

Where the bracket work stands, for whoever picks it up next. The plan is `docs/bracket-orders-plan.md` (phases B0 to
B10), and its decisions are in `docs/decisions/0018-*`. Each phase has an "As built" note in the plan. `docs/STATUS.md`
has one row per phase.

## State

| Phase | State | Branch / PR |
|---|---|---|
| B0 plan, B1 stop orders, B2 service and journal, B3 IB, B4 Alpaca, B5 order lines | Merged into `main` | #82, #83, #85, #87, #88, #90 |
| B6 placing a bracket on the chart | Open, on `main`; `main` merged in after #90 and #91 (`orm.json` keeps both sides' notes) | `feat/bracket-b6`, #92 |
| B7 working brackets | Merged into `feat/bracket-b6`, so it reaches `main` with #92 | `feat/bracket-b7`, #93 |
| B8 hardening and the owner's paper check | Not started: next | |
| B9, B10 | Not started | |

On B7 (Windows MSVC): `[chart]` passes, with 31 new cases in `[chart][working]` (and a hidden screenshot), after both reviews.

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
- **Windows CI.** It has failed two order-ticket layout tests on `main` since #84. The cause predates the bracket work.
  On B7 (Windows MSVC, locally) these are "in a narrow window the chain scrolls sideways…" and "an option's name keeps its
  strike and C/P in the header…" (`test_trading_ui.cpp`).
- **A flaky B4 test.** "after a restart, Alpaca bracket legs are known by the ids…", section "the service gives the
  exits' ids" (`test_alpaca_trading.cpp:2233`), failed about one run in five on Windows. It checks the recorder's state
  as soon as the reconcile callback has run, without waiting for the hub's queued update. A `wait` on the state would
  fix it, if that order of delivery is intended.
- **Another flaky test, outside the bracket work.** "the demo lists a synthetic chain and models option quotes with local
  greeks" (`test_options.cpp:926`, `delta < 1` came out as exactly 1.0) failed once in a full run and passed three times
  alone.
- **An expired test option, on every branch since 2026-12-19.** The Alpaca option fixture `AAPL261218C00250000`
  (`test_alpaca_trading.cpp`, `expiration_date` 2026-12-18) is now refused as expired by the router's `expiry < today`
  check (`alpaca_trading.cpp:546`). Five `[alpaca]` cases and "the Alpaca router passes the broker conformance suite…"
  fail on `main` too until the fixture's date moves out (a separate fix).

## B8: what to do next

Scope (plan B8): documents, the traceability doc, the user journey, and screenshots in both themes. Then the owner's paper
session on IB and Alpaca:
- place, modify, let one exit fill, cancel, flatten;
- sell part of the position from the ticket under working exits (the warning, then the flag).

If B3 and B4 showed that both brokers shrink the exits to a partial fill, the netting may be relaxed here, with tests.
Stock brackets are done at the end of B8.

What B7 left for B8 to check on paper:
- **Alpaca.** A bracket leg has no grip there (`bracket_leg_modify` is false until D8 is answered). Single orders drag
  and are replaced: the chart draws only the new order.
- **Cancel exits on Alpaca.** One cancel takes the whole group. The chart asks with the service's `bracket.cancel_all`
  text, and Flatten waits for the broker's word instead of stopping at the first refusal.
- **The open-position line.** With the Trades layer on the same account, the chart draws both the open-position line
  and the Trades layer's open-trade line (0016 O8). Decide whether one should give way.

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
