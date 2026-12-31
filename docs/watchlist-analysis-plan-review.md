# Review: Chart and Analysis tabs in the watchlist

Reviewed [the plan](watchlist-analysis-plan.md) and [decision 0025](decisions/0025-watchlist-analysis-tab.md) (with the proposed mockup in [mockups/new-ui.html](mockups/new-ui.html)) against the local checkout at `7986efc`, [RUNTIME_MODEL.md](RUNTIME_MODEL.md), [orm.json](data-model/orm.json), and decisions [0022](decisions/0022-watchlist-chart.md) and [0023](decisions/0023-vwap-from-1-minute-bars.md). This is a static review.

**Recommendation:** Keep the core architecture: a pure `swa_analysis` module at L5 over immutable `BarSeriesPtr` snapshots on the thread pool, three series (`5m` extended, `1m` extended, `1D`) with `15m`/`1H`/`4H` derived from `5m` to avoid IB's 365-day `M1` lookback, read-only `You` kept strictly separate from `WatchlistChart`, and deferring options IV/expected move (WA6), gamma levels (WA7), and table columns (WA8). Before WA1, resolve the mathematically impossible whip-zone specification, closed-bar detection on `BarSeries`, and regular-session filtering before `1H`/`4H` derivation. Before WA2–WA4, fix the `1m`-after-`5m` sequencing deadlock, the `WatchlistChart` "unchanged" vs. `setup_reads()` conflict, and the `You` account-resolution gap when a connected broker account has no journaled trades yet.

## P1 — Resolve before WA1 / WA2 / WA3 / WA4

### 1. Whip zone's SMA 200 contradicts "previous day's regular 2-minute bars" (WA1)

The plan states *"Regular-session bars unless a row says otherwise"* (`watchlist-analysis-plan.md:83`) and defines Whip zone as *"The highest and lowest of five values from the previous day's 2-minute bars: SMA 20 and SMA 200 at the close, the close, and the last hour's high and low"* (`:121`).

- A full US regular session is 390 minutes = **195** 2-minute bars (and an early-close half day is 210 minutes = 105 bars). One session of regular 2-minute bars can never produce an SMA 200.
- `default_lookback_days(Interval::M1)` is 30 calendar days (`src/history/history.cpp:320–322`, ~20 trading days ≈ 3,900 regular 2-minute bars), so rolling SMA 20 and SMA 200 continuously across prior regular sessions up to the previous session's close is completely feasible—it just needs to be stated explicitly.
- Clarify the "last hour" on an early-close session (the last 60 minutes before that session's actual close, e.g. 12:00–13:00 ET on a 13:00 close, not hardcoded 15:00–16:00 ET) and the minimum history required (200 closed regular 2-minute bars up to the previous session's close; note that if the previous day was a low-volume stock with quiet 2-minute gaps, confirm whether SMA 200 counts 200 *non-placeholder* 2-minute bars).

Acceptance: WA1 specifies whether SMA 200 rolls across prior regular sessions, defines its minimum-bars message, and adds a unit test covering a full day and an early-close half day.

### 2. `1m`-after-`5m` sequencing deadlocks when `5m` is already open, and needs a failure/fallback rule (WA3)

The plan says *"The 1m series opens after the 5m one has loaded, so it finds its bars in the store"* (`watchlist-analysis-plan.md:171–172`, `0025:33`). Checking `HistoryService::open` (`src/history/history.cpp:472–504`) reveals three cases the plan must handle explicitly:

1. **`5m, Extended` is already open elsewhere (`e.refs > 0`):** e.g., an open `ChartWindow` showing extended-hours `5m` for the same symbol. `HistoryService::open` increments `refs`, returns `e.snap` synchronously, and **does not call `schedule_load` or emit `series_updated`**. If `WatchlistAnalysis` waits for `series_updated`, `1m` will never open. Open `1m` immediately whenever `open(5m)` returns a snapshot with `snap->pending.isEmpty()` (or on the first `series_updated` whose snapshot has `pending.isEmpty()`).
2. **`5m` fails (`fetch_failed`):** if `5m` fails on a network/disconnected error, opening `1m` anyway would immediately fire duplicate requests for the same missing 30 days. Keep `1m` closed while `5m` has an unresolved fetch error, and open it once `5m` recovers (or read stored `1m` bars via `HistoryService::build_now` without fetching if partial offline readings are required per `:142`).
3. **Coarser source fallback (`snap->source`):** if the provider returns `FetchError::Unavailable` for `M1`, `HistoryService` remembers it (`negative_put("unavailable:...")`, `history.cpp:1077`) and falls back along `1m -> 5m -> 1h -> 1d` (`choose_source`, `:246`). Both the `5m` and `1m` snapshots then carry coarser bars in `snap->source` (`types.hpp:122`). `swa_analysis` must check `snap->source` before computing 1m/5m-dependent readings; otherwise the `1m` arrow and 2m whip zone would silently compute over 5m or daily bars.

Acceptance: WA3 tests cover (a) `5m, Extended` already open in a chart window before selecting the row in Analysis, (b) `5m` fetch failure producing zero `1m` fetch requests, and (c) an `M1`-unavailable symbol not computing a bogus `1m` arrow from `5m`/`1d` bars.

### 3. Closed-bar detection (E6), `BarSeries::tail`, and regular-session anchoring for derived `1H`/`4H` bars (WA1)

Several details of `BarSeries` (`src/base/types.hpp:91–131`) and `HistoryService` (`src/history/history.cpp:818–835, 1050, 1253–1358`) are easy to get wrong if WA1 isn't explicit:

- **Do not use `!is_provisional(b)` to mean "closed bar" (E6):** `HistoryService` sets `kBarProvisional` on *every* bar ending within the last 30 minutes (`kFinaliseMs`, `history.cpp:28, 1050`) and on *every* bar in `tail` (`:1253`), including bars that have already closed. Filtering out `kBarProvisional` would drop the last 30 minutes of closed 1m and 5m bars. Closed bars must be selected by `b.t_end <= now` (and for derived `15m`/`1H`/`4H` bars, only buckets with `bucket.t_end <= now` are closed—not merely because their latest constituent 5m bar closed).
- **Read `BarSeries` through `count()` / `at(i)` and skip placeholders:** live bars live in `BarSeries::tail` (with `replace_last` superseding `bars.back()`, `types.hpp:109–116`), and `bars` may contain `kBarMissing` placeholder rows with `NaN` OHLC (`history.cpp:912–918`). Both must be handled before passing bars to `aggregate_intraday` or TA functions.
- **Filter `5m, Extended` to the regular session *before* deriving `1H` and `4H`:** extended US hours start at 04:00 ET, so 09:30 ET is 330 minutes after the extended open. `330` divides evenly by 5 and 15, so 5m extended bars align cleanly on 09:30 ET—**but `330` does not divide by 60 or 240**. Calling `aggregate_intraday` on unfiltered extended 5m bars would anchor 1H/4H buckets to 04:00 ET instead of 09:30 ET. Filter the 5m bars with the regular `SessionCalendar` first, then aggregate against that regular calendar (`clock_aligned = false`) so 1H runs `09:30, 10:30, ...` and 4H runs `09:30, 13:30`.
- **Exclude today's live daily bar from closed-bar daily readings:** during market hours, `HistoryService::on_live_bar` merges today's live session bar into the `1D` series' `tail` (`history.cpp:1279–1288`). The `1D` arrow (E6), Daily EMA 50/200, and ATR 14 (*"daily bars before the session"*, `:106`) must exclude today's in-progress daily bar (e.g. `trading_date < session_date` while the session is open), whereas 52-week high/low (*"Daily bars, and the session so far"*, `:122`) includes it.

Acceptance: WA1 tests feed synthetic `BarSeries` values containing `tail`, `replace_last == true`, `kBarProvisional` closed bars, `kBarMissing` placeholders, extended-hours 5m bars, and an in-progress `1D` live bar, asserting exact agreement with `HistoryService`'s regular `15m`/`1H`/`4H` builds and E6 stability while a bar is forming.

### 4. "You" account resolution fails for connected accounts with no closed trades yet, and misses `MainWindow` wiring (WA4)

The plan resolves the `You` section's account via *"the one the charts' Trades layer uses (`chart_trades_account`, through `trades::default_account`)"* (`watchlist-analysis-plan.md:126`).

- `TradeHistoryService::accounts()` (`src/trades/trade_history.hpp:153`) contains only accounts that have **fill rows in the journal**. A newly connected paper/live account with an open position or working order (e.g. carried over from TWS/Alpaca before any fill was journaled in SWA, or after `Clear history`, or while `TradeHistoryService` is still reading its first chunk) is present in `BrokerPortfolioService::accounts()` and `OrderService::accounts()` but **absent** from `TradeHistoryService::accounts()`.
- Calling `trades::default_account(trade_history->accounts(), saved)` in that case either returns `std::nullopt` (hiding the user's real position and working orders) or silently selects a *different* account that happens to have old journal fills!
- Look at `ChartWindow::orders_account()` (`src/ui/chart_window.cpp:1991–2008`) for how charts already handle this split: prefer `chart_trades_account` when present in the active account list, then fall back to connected broker/order accounts. Building a unified account list (connected `BrokerPortfolioService` + `OrderService` accounts merged with `TradeHistoryService::accounts()`) and applying `trades::default_account` over that union guarantees Position and Working orders always show for a connected account even with zero journaled fills.
- **Missing wiring:** `MainWindow` currently forwards `ChartWindow::trades_account_chosen` only to `charts_` (`src/ui/main_window.cpp:740–742`). WA4 must also forward it to `watchlist_` (and/or `WatchlistAnalysis`), otherwise changing the account in a chart's Trades menu will not update the Analysis tab without a restart (violating WA4's *"an account change show up"* test at `:253`).

Acceptance: WA4 tests include (a) a connected broker account holding a position and a working order with zero journaled fills, asserting Position and Working orders appear and Last 12 months shows `"No closed trades"`, and (b) changing the account in a `ChartWindow` Trades menu updating `WatchlistAnalysis` live.

### 5. `WatchlistChart` "doesn't change" conflicts with E9 and 0022's `setup_reads()` invariant (WA2)

The plan amends 0022 D7 so that *"When the row changes while the Chart tab is hidden, its old series is closed, and the new row opens when the tab is shown (E9)"* (`watchlist-analysis-plan.md:58`), while stating *"`WatchlistChart` itself doesn't change"* (`:181`, `0025:35`).

- In `src/ui/watchlist_chart.cpp:151–178`, `WatchlistChart` closes its series only in `set_on(false)` or `show_row({}, {})`. When `on_ == true`, calling `show_row(row, target)` immediately calls `reopen()`, even if the widget is hidden.
- If `WatchlistDetails` works around this by calling `chart_->set_on(false)` on a background row change and `chart_->set_on(true)` when switching back to Chart, `set_on(true)` calls `read_default_setup()` (`watchlist_chart.cpp:155, 261–264`), which queries SQLite and increments `setup_reads_`, breaking 0022's *"never read on a row change"* rule (0021 finding 11, pinned in `test_watchlist_chart.cpp`).
- **Fix:** Give `WatchlistChart` a small series-lifecycle method (e.g. `clear_series()` or `set_active(bool)` that closes `feed_` and detaches `studies_` without discarding `setup_` or re-reading SQLite), and soften line 181 / `0025:35` from *"doesn't change"* to *"keeps its widget, studies and no-trading boundary unchanged (one lifecycle helper to drop its series on a hidden row change without re-reading the default setup)"*.
- Also keep `WatchlistPanel::chart()` (`src/ui/panels.hpp:132`) forwarding to `details_->chart()` so `MainWindow` (`main_window.cpp:737`) and all existing `[watchlist][chart]` tests continue to compile cleanly.

Acceptance: WA2 adds a test that switching Chart → Analysis → different row → Chart closes the old chart series, opens the new one only on returning to Chart, and leaves `chart.setup_reads()` unchanged.

## P2 — Important design and edge-case gaps

### 6. Reconcile ATR 14 minimum bars, "Incomplete data", VWAP z-score tag, and Volume session skipping (WA1)

Four calculation details have edge cases that should be pinned before coding `swa_analysis`:

- **ATR 14 minimum bar count (14 vs. 15):** `framework/src/ta/ta.cpp:229–231` defines `TrueRangeNode` on bar `i == 0` as `h - l`, so `swa.atr` (RMA 14) produces its first value on the **14th** daily bar. The mockup (`docs/mockups/new-ui.html:1220`) says `"Needs 15 daily bars, has 4"`. Align the mockup and WA1's `"matches swa.atr"` test (either 14 closed daily bars before the session, matching `swa.atr`, or document why 15 is required and limit the indicator comparison test to bar 15+).
- **Definition of "Missing minutes in the session" (`watchlist-analysis-plan.md:144`):** `HistoryService::build` (`src/history/history.cpp:909–919`) treats gaps `< 15 minutes` on 1m data as a quiet market (no trades) and inserts `kBarMissing` placeholders only for missing runs `>= 15 minutes` within answered coverage. State explicitly that `"Incomplete data"` triggers on `kBarMissing` placeholders in the session (not on every absent 1-minute bar, which would flag almost every non-index stock).
- **Volume historical session skipping (`:107`):** apply the same `kBarMissing` rule (not "any absent 5m bar") when skipping historical sessions for the 20-session average, or thinly traded stocks will almost always report `"Needs 20 sessions, has 0"`. Also define what Volume, Pace, and Last 70 min show during the **first 5 minutes** after the open (09:30–09:35 ET, before any 5-minute bar has closed) and confirm that on an early-close half day, post-close Volume compares up to the half-day's elapsed minutes (210m) against the same 210m of the prior 20 full sessions.
- **VWAP `σ` and "moving away" / "coming back" (`:103`):** guard against `stdev == 0` (e.g. minute 1 or constant price: omit `σ` and direction tag rather than dividing by zero), omit the direction tag during the first 10 minutes of the session, and specify whether the 0.25σ delta is measured on `|z(now)| - |z(t - 10m)|` (and how a sign flip across VWAP, e.g. `-0.4σ` to `+0.4σ`, behaves).

### 7. Clarify "You" matching, order states, date bounds, and offline behavior (WA4)

- **Underlying matching for options:** `BrokerPortfolioService::rows()` (`src/portfolio/portfolio.hpp:78`) and `OrderService::orders()` (`src/trading/order_service.hpp:384`) may carry option contracts whose `underlying_id` is unset or whose symbol is compact OCC. Specify using the existing `market::symbology::root_underlying` / `OrderService::underlying_of` rule (`RUNTIME_MODEL.md:96`), never symbol-prefix matching.
- **Working orders scope (`:130`):** state whether "working orders" uses `TrackedOrder::working()` (`order_service.cpp:291`) or `still_open()` (`working() || (Unknown && !resolved)`, `:74`), and how a multi-leg bracket (entry + TP + SL = 3 `TrackedOrder`s) counts against the 3-row cap so WA4's comparison against `OrdersPanel` is unambiguous.
- **Position row cap & ordering (`:128`):** specify ordering (stock first, then options by expiry / strike / right) and whether Position is uncapped (scrolling) or capped like Working orders if a user holds many option strikes on one underlying.
- **Last 12 months (`:131–132`):** calling `trades::summarise(svc.trades().closed, sel)` directly (rather than `TradeHistoryService::results(sel)`) is the right call—it avoids computing unused curves/calendars and avoids bloating `TradeHistoryService::cache_` with one entry per browsed symbol. Pin the exact date bounds (`from = through.addMonths(-12)` or `addYears(-1).addDays(1)`, `to = svc.through()`, `month = 0`) so leap days and inclusive endpoints are deterministic.
- **Disconnected broker vs. local journal (`:253`):** clarify what `You` shows when no broker is connected at the moment (e.g. weekend/offline) *but* the local journal holds historical fills: Position and Working orders can say `"No broker connected"` while Last 12 months still shows the journal record, or the whole section can say no broker.

### 8. Worker lifetime, coalescing, and `MarketCalendar` thread-safety (WA1 / WA3)

The plan runs `swa_analysis` on the thread pool (`watchlist-analysis-plan.md:158–159`). Specify three concurrency rules matching `RUNTIME_MODEL.md:200`:

1. **Snapshot all inputs on the GUI thread:** pass `BarSeriesPtr` copies, `trading::time::SessionCalendar` values (copied once from `MarketCalendar` on the GUI thread—never a `MarketCalendar*`), `Millis now`, and a monotonic `quint64 request_id`.
2. **Safe teardown:** deliver results back via `QMetaObject::invokeMethod` guarded by `QPointer<WatchlistAnalysis>` and drop if `request_id != current_id_`.
3. **Coalesce at 1 in-flight + 1 Hz:** if a series updates while a calculation is already running on the pool, set a `dirty_` flag and launch at most one follow-up run after the active job completes (subject to the 1 s cap), rather than queuing overlapping jobs.

### 9. WA2 rollout contradiction and minimum-height impact on 0022 W3 (WA2)

- **Hidden tab vs. screenshot exit (`watchlist-analysis-plan.md:234–239`):** line 234 says *"The tab isn't offered in the app until WA3: it is hidden, and the tests switch it on"*, while line 235 adds `--watchlist-analysis` and line 239 says *"demo pictures of the Chart tab differ from `main`'s only by the tab bar and the button."* Showing a 1-tab bar containing only "Chart" between WA2 and WA3 looks unfinished; hiding the tab bar too until WA3 (unless `--watchlist-analysis` or a test enables it) is cleaner—and then WA2's default demo picture differs from `main`'s only by the `Details` button.
- **Minimum height with the tab bar:** `WatchlistChart` has a 120 px minimum height (`0022` W2/W3). Adding a ~24–28 px tab bar inside `WatchlistDetails` either raises the bottom pane's minimum to ~146 px (widening 0022 W3's known small-window clamp deficit) or shrinks `WatchlistChart` to ~94 px at 120 px. Decide which behavior WA2 uses and verify `test_watchlist_chart.cpp`'s layout tests against it.

## P3 — Documentation, governance, and mockup polish

### 10. Missing `orm.json`, `STATUS.md`, and `CLAUDE.md` updates

- **`docs/data-model/orm.json` is omitted from WA2, WA3, and WA5** (`watchlist-analysis-plan.md:190, 261`). Adding `tab` (WA2) and `levels_all` (WA3) to the workspace's `chart` JSON object updates fact type `F24` (`orm.json:592`), which per `CLAUDE.md` must be updated in the same change.
- Add `docs/STATUS.md` and `CLAUDE.md` updates once WA0 is accepted (and phase state updates as WA1–WA5 land).
- Note the **IB request budget** explicitly in the Risks table / `0025`: compared to a 1D watchlist chart, switching to Analysis on unseen symbols costs 2 `M1` requests (60 days ÷ 30-day IB cap, `src/ib/ib_history.cpp:201`) + 1 `D1` request = 3 requests per symbol (plus at most 1 daily split probe per symbol per day). Under IB's ~60 req / 10 min pacer, arrowing through ~20 unseen symbols will queue later symbols cleanly in `IbPacer` (showing `·` while waiting) rather than hitting pacing errors—good context for WA5's live check.

### 11. Decision 0025 completeness (`docs/decisions/0025-watchlist-analysis-tab.md`)

- `0025` is clear and well-scoped, but it omits an explicit **"Amends 0022"** subsection (listing D7 narrowed, D9 renamed to Details, and the "never shows trades or orders" guarantee scoped to `WatchlistChart`) and omits E7–E11 (notably E8 default tab + workspace persistence and E11 color accessibility). Adding a brief "Amends 0022" bullet list makes `0025` self-contained without cross-referencing the plan.

### 12. Mockup vs. plan discrepancies (`docs/mockups/new-ui.html`)

- **Heading time/date invariant (`watchlist-analysis-plan.md:147` vs. `new-ui.html:1217, 1220, 1227`):** the plan promises *"The heading always has the time or the session's date."* In the mockup, the top header shows `Live` / `Closed` / `Loading…` (no time/date), the time/date lives on the *Today* section heading (`13:42` / `Last session, Fri 4 Dec`), and in the `short` ("New listing") state (`:1217–1220`) neither has a time or date.
- **Narrow-mode omissions (`new-ui.html:1238, 1258`):**
  - `Pace` is folded into `Last 70 min` and dropped completely in narrow mode (`:1238`), whereas the plan table (`:104–105`) lists `Last 70 min` and `Pace` as two rows. Decide whether Pace is its own row or a suffix, and keep it visible in narrow mode.
  - The narrow-mode option position row (`:1258`) sets the contract label to `""`, leaving an unlabeled row. Use a compact label (e.g. `18 Dec 250C`) instead.
- **Exact-price level sign (`new-ui.html:1252`):** `d >= 0 ? '+' : '-'` formats a zero distance (`level == px`) as `+0.00` / `+0.00%`; format zero distance without a `+` sign through `swa::fmt`.

### 13. Notes for later phases (WA6 / WA7)

- **WA6 (Expected move):** define how 0DTE is handled late on expiration day (nearest expiry may have near-zero time value) and specify mid price (falling back or hiding when bid/ask is missing/wide) rather than stale option last-trade prints.
- **WA7 (Gamma levels):** the methodological corrections over `spy-scalp-sniper` (recomputing gamma across a price grid for flip, omitting missing IV instead of assuming 18%, labelling dealer positioning as an estimate with OI date) are sound. For the Alpaca free-plan check, note that `/v1beta1/options/snapshots/{underlying}` supports expiry/strike filters and pagination per underlying, which is worth testing against per-contract snapshot cost.
