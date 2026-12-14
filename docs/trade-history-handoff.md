# Handoff: trade history H1 to H6 (2026-12-14)

Where the implementation of [`trade-history-plan.md`](trade-history-plan.md) stands, what the reviews found, and what to
do next. Written at the end of a session that ran out of budget. Phase state is in [`STATUS.md`](STATUS.md); decisions are
in [`decisions/0015-trade-history.md`](decisions/0015-trade-history.md) and, for the chart overlays' amendments,
[`decisions/0016-chart-trade-overlays.md`](decisions/0016-chart-trade-overlays.md). Delete this file when H6 is merged.

## Branches

All are stacked on `main` at `713f351` (after PR #69, the overlay plan). Each phase branch holds the phases below it.

| Branch | Tip | Holds |
|---|---|---|
| `feat/trade-history-h1` | `35328cc` | H1: `OrderJournal::read_fills`; 0016 amendment: the recorded underlying price on `FillRow` |
| `feat/trade-history-h2` | `4b02e67` | H2: the `swa_trades` engine; 0016 amendment: `Trade::matches`, a digit-ending root known as a stock is its own underlying |
| `feat/trade-history-h3` | `3ae6ab8` | H3: `TradeHistoryService`, wiring, CLI; the H2/H3 review fixes (`f5e7130`); 0016 amendment: leases, the demo's fixed session on DEMO1/DEMO2 |
| `feat/trade-history-h4` | `28199f3` | H4: the Charts / Trade history view switch and the page frame |
| `feat/trade-history-h5` | `bad3ef0` | H5: KPI cards, day table, completeness badge, `pnl_style`, fee estimates in Settings → Trading |
| `feat/trade-history-h6` | this commit | H6 **in progress**: the calendar widget and draft tests, not built yet (see "H6") |

The plan asks for one PR per phase. The draft PR opened from `feat/trade-history-h6` holds everything so it can be
reviewed and CI-tested in one place; it can be split into the phase branches above when they are merged in order.

## Checks run (macOS, AppleClang, Homebrew Qt 6.8)

- Full `swa_tests` at `bad3ef0`: 581 cases, all pass. `"[trades]"`: 76 cases. `"[trades][ui]"`: 20 cases.
- **Not run:** CI on Linux GCC and Windows MSVC, `ntf_tests` (untouched code), the `[perf]` load test.
- Smoke: `--demo --demo-trade-history --trade-history --fresh-workspace --screenshot out.png`, dark and light themes
  (theme: `Setting` `theme` = `"light"` in the data folder's `user2.db`). The screenshots were not committed; rerun the
  command for the owner's H5 review.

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
  to an unintended, duplicate, lost or vanished order. Notes still open:
  1. No test saves Settings → Trading with both an order service and the fee group (`ctx.brokers` set). Add one to
     "Settings → Trading switches accounts and keeps the limits" with an invalid fee, and one with a replace-mode demo
     router (reports no commission) to show its fee rows.
  2. `read_fills` would read a text `"px"` as a price, and accepts any `basis`. Harmless before C1; tighten with
     `json_type(...) IN ('real','integer')` or check in C1's review that only numbers are written.
- **Code review of the 0016 amendments, H4 and H5:** no correctness bug in leases, the worker, the save path, the chart
  demand rule or the KPI figures. Open findings, most severe first:
  1. **Week view vs the weekly total (shows in H6).** `TradeHistoryPanel::show_week` lists Monday to Friday whole, but
     `month_grid`'s weekly total counts only in-month days. Clamp the week to the calendar's month, and show the date in
     the Time column in week mode ("Tue 15:50").
  2. **Some actions don't switch back from the Trade history view:** Indicators → Script editor
     (`main_window.cpp` ~504), `send_to_charts` / `new_chart_window` from a floating Watchlist or Portfolio, and the
     `add_to_watchlist` handlers. Call `show_view(View::Charts)` there; add a test.
  3. **Fees card says "not reported" when fees are only pending** (all fills IB with commissions not yet arrived). Add a
     `Summary::fees_pending` flag in `summarise` and show "Fees pending".
  4. **"1 contracts"** on the Options volume card: use the plural helper.
  5. **KPI wording vs the plan:** no 0DTE-by-contracts tooltip (`Summary::zero_dte_contracts` unused); Largest win/loss
     put the contract and date inline rather than in a tooltip (two dates on one line); the no-drawdown tooltip drops "by
     closed trades per day". Implement, or record the deviation in 0015 "As built in H5".
  6. **Stale commit message:** `28199f3`'s body ends "…and set_active on show and hide"; the code holds a lease.
  7. **Untested rules:** the one-digit strip (`DEMO21…` with an empty master → DEMO2) and the `!own_root` branch of
     `multiplier_assumed` (a DEMO1 option without an order multiplier).
  8. Nits: KPI value fonts don't follow a font change; `place_cards` re-places on every narrow resize;
     `restore()` doesn't reset `day_chosen_`; a misplaced comment above `history_env.fee_rate` in `main.cpp`.

## Pre-existing issues found (outside this plan)

- `InstrumentMaster::ensure` (`src/market/market.cpp` ~331) drops **every** trailing digit when it creates an option's
  underlying, and the master's underlying wins in `normalise`. A DEMO1 option ensured without an underlying id would be
  filed under a synthesized "DEMO". Carry into C2 and C3.
- IB execution corrections are linked only within one session (`src/ib/ib_account.cpp` ~614-619).

## H6: what is done and what is left

Done (this commit, not compiled into anything yet):
- `src/ui/pnl_calendar.{hpp,cpp}`: `PnlCalendarModel` (rows are weeks, MON–FRI and WEEKLY TOTAL; roles for date, net,
  trades, in-month, holiday, week, selected; tint by sign; accessible text), `PnlCalendarDelegate` (day number, net,
  "N trades", "Holiday", the 2 px Highlight ring, a focus ring), `PnlCalendar` (title "P&L calendar — October 2026",
  ‹ Prev month / month / Next month ›, the summary line "October 2026 summary: Net P&L … | N green days / M red days |
  Win ratio …"; signals `prev_requested`, `next_requested`, `day_clicked`, `week_clicked`; Enter on a cell = click).
- `tests/app/drafts/h6_calendar_tests.cpp.draft`: the plan's eight H6 tests, written against the API below, values
  checked by hand against V10. Not in CMake.

Left:
1. Add `ui/pnl_calendar.cpp ui/pnl_calendar.hpp` to `swa_ui` in `src/CMakeLists.txt`; fix compile errors.
2. In `TradeHistoryPanel`: put a `PnlCalendar` in `calendar_box_` (drop the section's own title or hide it), add
   `calendar()` accessor. In `refresh_sections`, fill it from `svc_->month_grid(selection, cal_year_, cal_month_)`.
3. D10 month logic: with a month chosen, Prev/Next change the month box (±1 index); with Whole year they move only the
   calendar (keep an override month until the selection changes). Disable Prev at January and Next at the timeframe's
   last month (`trades::months(tf, svc_->through())`). With Whole year and no trades, show the timeframe's last month.
4. `day_clicked` → `show_day`, `week_clicked` → `show_week` (clamped, review finding 1); after `refresh_day`, call
   `calendar->set_selection(day_from_, day_to_, week_)`. On a palette change, `calendar->set_style(style_)`.
5. Move the draft tests into `tests/app/test_trades_ui.cpp` (they use `PageRig`, `add_v10` and `r.page->calendar()`),
   delete `tests/app/drafts/`.
6. Docs: STATUS H6, traceability row, RUNTIME_MODEL (the calendar model's copy of the grid and the override month),
   plan status line, 0015 "As built in H6". Screenshot for the owner. Commit `feat: the trade history calendar`.
7. code-reviewer on H6; then H7 (QPainter charts) and H8 (hardening, docs, the owner's paper check).

## For the chart overlays (C1 to C4)

Already built for them: `FillRow::underlying_*` (H1), `Trade::matches` by leg index (H2), `TradeHistoryService::lease()`
and `through()` (H3), `ChartWindow::shown_in_workspace()` (H4, the helper C3's lease uses), and the demo's fixed session on
DEMO1/DEMO2 for the C3 smoke test. C2's signature in the overlay plan names types that don't exist (`Result`,
`AccountKey`, `Mode`); use the service's `trades()` and `Trade::underlying`.
