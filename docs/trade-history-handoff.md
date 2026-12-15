# Handoff: trade history H1 to H6 (2026-12-14)

Where the implementation of [`trade-history-plan.md`](trade-history-plan.md) stands, what the reviews found, and what to
do next. Written when a session ran out of budget, and kept up to date since. Phase state is in [`STATUS.md`](STATUS.md); decisions are
in [`decisions/0015-trade-history.md`](decisions/0015-trade-history.md) and, for the chart overlays' amendments,
[`decisions/0016-chart-trade-overlays.md`](decisions/0016-chart-trade-overlays.md). Delete this file when the trade history is merged.

## Branches

All are stacked on `main` at `713f351` (after PR #69, the overlay plan). Each phase branch holds the phases below it.

| Branch | Tip | Holds |
|---|---|---|
| `feat/trade-history-h1` | `35328cc` | H1: `OrderJournal::read_fills`; 0016 amendment: the recorded underlying price on `FillRow` |
| `feat/trade-history-h2` | `4b02e67` | H2: the `swa_trades` engine; 0016 amendment: `Trade::matches`, a digit-ending root known as a stock is its own underlying |
| `feat/trade-history-h3` | `3ae6ab8` | H3: `TradeHistoryService`, wiring, CLI; the H2/H3 review fixes (`f5e7130`); 0016 amendment: leases, the demo's fixed session on DEMO1/DEMO2 |
| `feat/trade-history-h4` | `28199f3` | H4: the Charts / Trade history view switch and the page frame |
| `feat/trade-history-h5` | `bad3ef0` | H5: KPI cards, day table, completeness badge, `pnl_style`, fee estimates in Settings → Trading |
| `feat/trade-history-h6` | the PR's head | this handoff (`82b2733`); the review and CI fixes for H1 to H5 (`b941ad0`); H6, the P&L calendar (`9cb414f`); H7, the charts (`60cfdd0`); the H6 review's fixes (`84ace07`); the page's minimum width (`7b924eb`); H8's documents; the final review's fixes |

The plan asks for one PR per phase. Draft PR #70, from `feat/trade-history-h6`, holds everything so it is reviewed and
CI-tested in one place. The fixes in `b941ad0` touch H1, H2, H4 and H5 code, so the phase branches above don't have them:
merge the PR whole, or split it with `b941ad0` going with H5.

## Checks run (macOS, AppleClang, Homebrew Qt 6.8)

- Full `swa_tests` at `7b924eb`: 600 cases; 599 pass, 1 skipped (an existing time-of-day test). One history test
  ("…the minute in progress…", `test_history.cpp:659`) failed once in a full run and passes alone: it depends on the
  clock, in code this work doesn't touch.
- `[perf]`, the new case under load, 60 s: see 0015 "As built in H8".
- CI on PR #70:
  - at `82b2733`: Linux failed the floating-chart test, Windows the narrow-layout test (fixed in `b941ad0`).
  - at `9cb414f`: Windows still couldn't narrow the page, which led to the real fix in `7b924eb` (the filter bar held
    the page, and so the main window, about 1,550 px wide there). Linux failed "IB reconciliation reads open and
    completed orders and the executions" (`test_ib_orders.cpp:484`), untouched by this work and passing locally three
    times out of three: likely a timing race.
  - Windows' "an option's name keeps its strike and C/P in the header" (`test_trading_ui.cpp`) fails on `main` too.
- Smoke: `--demo --demo-trade-history --trade-history --fresh-workspace --screenshot out.png`, dark and light themes
  (theme: `Setting` `theme` = `["light"]` in the data folder's `user2.db`). The screenshots are not committed; rerun the
  command for the owner's H5 and H6 reviews.

## Owner decisions taken this session (2026-12-14)

On the overlay plan's amendments (recorded in 0015, 0016 and the plans):
1. A root ending in a digit that the instrument master knows as a stock or ETF (the demo's DEMO1) is its own underlying.
   Otherwise one digit is dropped (AAPL1 → AAPL, DEMO21 → DEMO2).
2. The overlays' **Today** runs from the last trading date through the date a fill made now lands on
   (`TradeHistoryService::through()`), so a weekend-evening fill (dated Monday, D16) counts at once.
3. H1's test writes `raw_json.underlying` itself in SQL; C1 tests the writer.

## Reviews

- **H2/H3 code review:** all seven findings fixed in `f5e7130`.
- **Trading-safety review of `35328cc` (the fill read) and `bad3ef0` (Settings → Trading):** no blocking finding; no path
  to an unintended, duplicate, lost or vanished order. Its two notes are done in `b941ad0`: a test saves Settings →
  Trading with an order service and the fee rows (a replace-mode demo router), and `read_fills` reads
  `raw_json.underlying`'s fields only when their JSON type is the written one. For C1's review it asks that the quote
  lookup can never delay, fail or skip `append_execution`, and that `INSERT OR IGNORE` by `exec_id` stays the only
  de-duplication.
- **Code review of the 0016 amendments, H4 and H5:** no correctness bug. Its findings are fixed in `b941ad0` (the week
  clamped to the calendar's month, the views switching back to Charts, "Fees pending", "1 contract", the KPI tooltips,
  the font change, the untested rules, the nits) except one: `28199f3`'s commit message ends "…and set_active on show and
  hide", but the code holds a lease. Reword it when the stack is merged (a squash merge rewrites it anyway).
- **H6 (and `b941ad0`):** no correctness bug; its findings are fixed in `84ace07` (a chosen month without trades keeps
  the page; Return, Enter and Space choose a calendar cell, also on macOS; `isInFloatingContainer` for the view switch;
  the override cleared when the page changes the selection itself; titles and accessible texts).
- **H7, H8 (the plan's final pass):** no correctness, threading or data bug. Fixed: the ticker chart's bars were slivers
  at the default size (value gutters only where a loss or a gain needs one; the bars keep 40% of the width); money axes
  step by $1 at least and `money_short` shows cents below $10 (a -$1.65 expiry no longer reads "-$2", "-$2"); a one-day
  curve range puts its point mid-plot; dots at zero are whole; texts elided in the calls vs puts chart; the "+N more"
  tooltip caps at 15 names; `isInFloatingContainer` for Orders and the View menu's panel toggles too; the perf case
  asserts 500 ms (CI runners) and the perf ctest entry has 600 s for three cases; the docs (a test name, the read after
  the lease goes, what the perf case stands in for).

## Pre-existing issues found (outside this plan)

- `InstrumentMaster::ensure` (`src/market/market.cpp` ~331) drops **every** trailing digit when it creates an option's
  underlying, and the master's underlying wins in `normalise`. A DEMO1 option ensured without an underlying id would be
  filed under a synthesized "DEMO". Carry into C2 and C3.
- IB execution corrections are linked only within one session (`src/ib/ib_account.cpp` ~614-619).

## What is left

1. CI green on PR #70 (Windows' order-ticket width test fails on `main` too).
2. The owner's paper check (plan H8 item 3) and sign-off. Done in H8 otherwise: the `[perf]` case under load, USER_JOURNEYS §8, RUNTIME_MODEL's status line, `orm.json`'s commit,
   traceability, STATUS. CLAUDE.md already lists the test areas and CLI options.

## For the chart overlays (C1 to C4)

Already built for them: `FillRow::underlying_*` (H1), `Trade::matches` by leg index (H2), `TradeHistoryService::lease()`
and `through()` (H3), `ChartWindow::shown_in_workspace()` (H4, the helper C3's lease uses), and the demo's fixed session on
DEMO1/DEMO2 for the C3 smoke test. C2's signature in the overlay plan names types that don't exist (`Result`,
`AccountKey`, `Mode`); use the service's `trades()` and `Trade::underlying`.
