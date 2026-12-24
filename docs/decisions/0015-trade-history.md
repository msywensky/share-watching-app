# 0015: The trade history and performance page

Status: accepted (owner's decisions D1 to D9 of 2026-12-13, and D10 to D17 of 2026-12-14, after a review of the plan
against the mockup). The plan, its phases H0 to H8 and the test vectors are in
[`docs/trade-history-plan.md`](../trade-history-plan.md). The owner's mockup is
[`docs/mockups/trade-history.png`](../mockups/trade-history.png).

## Context

The app records every fill it sees in the order journal (`order_event` rows with `source = 'execution'`, commissions as
`source = 'commission'` rows with the same exec id). Nothing turns those fills into closed trades, daily P&L, win rates or
the charts in the owner's mockup. This page does that, read-only: it changes nothing in the order path.

The mockup sets the **layout**: the filter bar, the five KPI cards, the Monday-to-Friday calendar with weekly totals, the
day's trades, and three charts, with the changes in D10 to D14 (the month box filters the page, the fourth card shows
drawdown, a Fees column). It does **not** set the colours (the app's palette and themes apply), and its figures are
illustrative: several of them don't reconcile (132 W / 61 L is 68.4%, not 88.4%; the four trades listed for 15 October sum
to +$3,672, not +$3,680). Tests use hand-computed vectors, never the mockup's numbers.

## Decisions (owner, 2026-12-13)

- **D1, stocks and options.** Both are included. The filter bar has Options / Stocks / All, defaulting to All. The Calls vs
  puts chart and the Options volume card count options only (D13).
- **D2, one account at a time.** There is no "All accounts" view. The account box lists each account with its PAPER or LIVE
  badge, and every figure is that one account's. It starts on the account chosen last, else the first live account, else
  the first paper account. Demo accounts are listed only in `--demo`. (Paper, live and demo fills share `user2.db`.)
- **D3, expired options.** An option with no closing fill after its expiry date's regular session closes is closed at 0 on
  the expiry date (hold ends at the regular close: 16:00 New York, or 13:00 on an early-close day) and marked "Expired
  (estimated)". If the history cache shows the underlying closed in the money that day, it is also marked "Check: may have
  been exercised or assigned". No broker adapter publishes expirations, exercises or assignments. Cash-settled index
  options follow D17 instead.
- **D4, the day a trade lands on.** Its close date, for the whole trade, so a calendar cell equals the sum of the trades
  listed under it.
- **D5, fills the journal never saw.** The page shows what the journal holds and says so (empty state, tooltip), and shows
  a warning when the journal's open positions differ from the broker's complete position list. Backfill is a later plan.
- **D6, fees a broker doesn't report (Alpaca).** Estimated from rates the owner sets in Settings → Trading, per contract
  and per share, for each broker that doesn't report commissions. Stored as the `Setting` keys
  `trade_history_fee_per_contract.<broker>` and `trade_history_fee_per_share.<broker>`; used only by the trade history,
  never by orders. An estimated fee shows with "≈". With no rate set, fees show "—", are marked "fees not reported", and
  Net = Gross. A missing IB commission shows "pending" until it arrives.
- **D7, where the page lives.** A full-window view switch, not a dock: "Charts" and "Trade history" in the Workspace
  toolbar and the View menu, Ctrl+1 and Ctrl+2. The main window's central widget becomes a `QStackedWidget` holding the dock
  workspace and the page. **Charts keep streaming** while the Trade history view is shown: a chart's live demand follows
  "visible in its workspace" (`isVisibleTo` the dock manager) instead of `isVisible()`, so a chart in a front tab keeps its
  demand and a chart in a background tab still releases it. The Watchlist, Option chain and Portfolio panels pause as they
  do in a background tab. The app always starts on Charts. No pop-out window.
- **D8, the per-day denominator.** Avg day and Med day are over the days with at least one closed trade.
- **D9, hold time.** From the first opening fill to the fill that brings the position back to zero.
- **Year buttons.** YTD and the two years before it, computed from today's New York date: YTD, 2025, 2024 in 2026; YTD,
  2026, 2025 in 2027. A year with no trades shows the empty state. In 2028, decide whether older years need buttons. (The
  owner began trading with both brokers in 2026.)

## Decisions (owner, 2026-12-14)

- **D10, the month box filters the whole page.** It lists "Whole year" (the default) and the timeframe's months up to
  today; a chosen month narrows every card, chart and the calendar. With Whole year, the calendar opens on the latest month
  with trades and its Prev/Next move only the calendar; with a month chosen, Prev/Next change the box. Prev/Next never
  cross the year, and changing the timeframe sets the box back to Whole year.
- **D11, the curve over a month** covers that month only, from 0, with day ticks, so its last point is the month's Net.
- **D12, the fourth card is Drawdown**: max drawdown (closed trades by day, the peak starting at 0), largest win and
  largest loss. It replaces the Calls vs puts card, which repeated the Calls vs puts chart.
- **D13, Trades and Fees follow every filter** and sit on the Net P&L card. The Options volume card and the Calls vs puts
  chart count options only and show "No option trades" when the kind filter is Stocks.
- **D14, a Fees column** in the day's trades, before Net P&L: "≈" estimated, "pending" for a missing IB commission, "—"
  with no rate.
- **D15, US stocks and ETFs and options only.** The owner doesn't need crypto. A fill carries no kind or multiplier, so
  only an OCC option symbol or a symbol the instrument master knows as a US stock or ETF makes a fill. Other fills
  (futures, FX, bonds, crypto) are skipped, logged once and counted in the completeness tooltip, and the completeness
  check compares stocks and options only.
- **D16, fills on a non-trading day.** A fill keeps its New York calendar date unless that date is a weekend or holiday;
  then it moves to the next trading day. (IB's overnight session and Alpaca's 24/5 trading start Sunday 20:00 ET.)
- **D17, cash-settled index options at expiry.** For a root on the engine's cash-settled list (PM: SPXW, XSP, NDXP, RUTW;
  AM: SPX, NDX, RUT, VIX, VIXW, DJX; checked against Cboe's product pages in H2), the open part closes at intrinsic value
  from the index's close in the history cache, marked "Expired (estimated)", and also "approximate: AM-settled" for an
  AM root. With no close cached, it closes at 0 marked "Check: settled in cash, value unknown".

## Definitions

The full tables are in the plan ("Definitions"); these are the rules the tests hold to.

- **Fill:** an execution row that no other execution corrects, for an option or a known US stock or ETF (D15), with its
  commission (reported, or estimated per D6). Rows with the same broker, account, order, cumulative quantity, quantity
  and price are one fill (Alpaca's stream and its FILL activities may name one fill with two ids).
- **Trade:** per (broker, account, symbol), the fills from the position leaving zero to its return to zero. A fill through
  zero splits, and its commission splits by quantity. Long if it opens with a buy, short if with a sell. With a trade
  defined this way its P&L doesn't depend on the lot method; FIFO lots are kept only for an open trade's realised part.
- **Gross** = (Exit − Entry) × Qty × multiplier (negated for a short); **Net** = Gross − Fees. Win > +0.005, loss
  < −0.005, otherwise a scratch, which is left out of the win rate.
- **Dates** are New York calendar dates (`MarketCalendar::trading_date`), a weekend or holiday moved to the next trading
  day (D16). **0DTE**: the opening fill's date equals the expiry.
- **Calendar:** columns Monday to Friday plus a weekly total of that row's in-month days; 4 or 5 rows a month.

## Design decisions

- **Read path.** `OrderJournal::read_fills(after_id, limit)` in `swa_trading` reads execution and commission rows above an
  event-id watermark, in chunks, with the broker, paper flag and multiplier from the order's first op that isn't a cancel, by rowid (a replacement's
  first op is the replace) (or the
  broker from an outside order's `ext:<broker>:<id>` ref). It follows the store rule: `flush()`, then the store lock. Chunks
  stay short because `record_op` waits on the store writer before an order is sent. No migration; `user_version` stays 3.
  Not `OrderService::executions_of`: it holds the current year only, misses outside orders' earlier executions, and
  `show_earlier()` would change what the order service and the Orders panel hold.
- **A new module, `swa_trades` (L6, `DEPS swa_trading`),** holds the pure trade engine and `TradeHistoryService`. Only the
  SQL read goes into `swa_trading`, so the order path's review surface stays small and link dependencies keep the order
  path from ever reading the page's results.
- **Live updates** come from `OrderService::executions_changed` (already coalesced per event-loop turn), read only new rows,
  and wait while the page is hidden. The page loads on first show, not at start-up. (Amended by 0016: while no lease is
  held, and the first read is at the first lease; see below.)
- **No Qt Charts.** It is GPL-3 or commercial, not LGPL, which the dependency rule doesn't allow. The charts are `QPainter`
  widgets; the equity curve uses straight segments, not a spline.
- **Colours** come from the app's palette (dark and light) and its up and down colours (`chart::Theme`), not the mockup's
  hex values.
- **The demo** gets a synthetic fill source (`--demo --demo-trade-history`) for screenshots; it never writes to `user2.db`.

## Engine choices made in H2

- **Underlying.** An option's underlying is the instrument master's, else its OCC root with a trailing digit removed: an
  adjusted class (AAPL1) counts under its stock, as `InstrumentMaster::ensure` already treats it. Its multiplier is still
  flagged as assumed unless the order recorded one. A root ending in a digit that the master knows as a stock or ETF (the
  demo's DEMO1) is its own underlying, and isn't flagged (owner, 2026-12-14, for 0016's demo fills).
- **Cash-settled index.** The index a cash-settled root settles on is fixed per root (SPXW and SPX on SPX, NDXP on NDX,
  RUTW on RUT, VIXW on VIX, XSP and DJX on themselves); the history cache's close of that index is the settlement estimate.
- **Paper flag.** A fill's paper flag is its order's op, else another op's for the same account, else the broker's current
  login (`OrderService::paper_of`), else Unknown. An account with Unknown is listed last, with no badge.
- **Completeness** compares only accounts the broker's current login holds (`paper_of` is not Unknown): a complete list
  speaks for its own login's accounts, not for an account the journal knows from another login.
- **A selection without an account selects nothing** (D2): the engine has no "all accounts" path to misuse.
- **SPXW counts under SPX.** An option the master doesn't know counts under its cash-settled root's index (SPXW under SPX,
  NDXP under NDX, RUTW under RUT, VIXW under VIX), else under its root without the adjusted digit (H3 review).
- **An expired option the broker still lists** isn't a completeness difference: the journal closes it by the estimate at
  the regular close, and brokers keep listing it until their overnight expiry processing (over a weekend for a Friday
  expiry). A different quantity still is.
- **A fill on a weekend or holiday evening counts at once** (D16): YTD runs to the date such a fill lands on (the next
  trading day, within the year), not only to today, so a Sunday-evening trade isn't missing until midnight.
- **Commissions of a broker not connected this run.** Whether a broker reports commissions comes from its router when it
  has one, else from its registry entry (`BrokerEntry::reports_commission`: IB yes, Alpaca no, the demo yes), so earlier
  runs' Alpaca fills show "—" or an estimate, never "pending". The demo's accounts are known by `BrokerEntry::synthetic`,
  not by its id.

## Amended by 0016 (chart trade overlays, 2026-12-14)

The charts show the same trades, so three phases gain what they need:
- **H1:** `FillRow` also carries the underlying's price recorded with an option fill (`raw_json.underlying`, written from
  0016's C1): `underlying_px`, `underlying_basis` and `underlying_at`, empty when not recorded.
- **H2:** each `Trade` also carries `matches`, the (opening leg, closing leg, quantity, gross) pairs from FIFO lots, for
  closed and open trades. Their gross sums to the trade's gross. The chart lines follow them. Legs, not fills: an expiry
  close has a leg but no fill (as built).
- **H3:** the service is shared with the charts.
  - Leases replace `set_active(bool)`. The service reads while one is held: by the page while it is shown, and by each
    chart whose Trades layer is shown.
  - "Live updates … wait while the page is hidden" becomes "wait while no lease is held".
  - "The page loads on first show" becomes "the first read happens when the first lease is taken". With the Trades layer
    on by default, that is at start-up, in the same chunks.
  - The synthetic source also makes today's fills on the demo symbols.

As built in H3 (2026-12-14):
- `TradeHistoryService::lease()` returns a move-only RAII `Lease`; the service is active while `leases()` > 0. A lease may
  outlive the service (it holds a `QPointer`).
- The latest session with 15 minutes behind it (today's, else the last one) holds a fixed set on the demo's symbols in
  place of the random trades: a DEMO1 stock round trip, a 0DTE DEMO1 call sold in two fills, a short DEMO1 put bought back,
  an open DEMO2 stock position and an open DEMO2 call. The stock prices come from `DemoMarket::price_at`, so the markers
  sit on the demo's bars.
- An option root ending in a digit loses one digit, not all of them (DEMO21 is DEMO2's adjusted class), unless the master
  knows the root as a stock (H2's amendment). `InstrumentMaster::ensure` still drops every trailing digit when it makes an
  option's underlying; that is outside this plan.

## As built in H5 (2026-12-14)

- **Cards.** Net P&L's lines are Won and Lost, the win rate with "(3W / 2L)" and any scratches, the profit factor, Trades
  and Fees. Fees read "≈$2.60 (estimated)" when every known fee is an estimate, "$0.00" when every fee is reported as
  zero, "pending" when no fee has come yet and some is awaited (IB's commissions arrive after the fill), "— (not
  reported)" with no fee at all, and add "some not reported or pending" when a trade's fees aren't complete (D14).
  Options volume says "No option trades" for a selection without options, Stocks included (D13); its 0DTE line's
  tooltip gives the share by contracts. Largest win and Largest loss show the amount; the contract and the day it closed
  are in the tooltip. Max drawdown's tooltip names its peak and trough, or says there is none, "by closed trades per
  day" either way (D12). The card figures follow a change of the interface font.
- **Day table.** It starts on the latest day with trades in the calendar's month and keeps a day the calendar chose (H6)
  while the data changes; a new selection starts again on its latest day (a restored one too). A trade opened on an
  earlier day shows its open date in Time; a week's list shows each trade's weekday. A week lists only its days in the
  calendar's month, as its weekly total counts them, and its title then names the range ("Oct 1 – Oct 2, 2026").
  Times are New York's.
- **Completeness badge.** "⚠ Positions differ" when the broker's positions don't match what the recorded fills leave open,
  else "⚠ N fills skipped" for other instruments (D15); its tooltip lists the differences and says which fills the page
  holds. Hidden when neither applies. With `--demo-trade-history` the fills aren't the demo broker's, so its positions
  are never compared with them (the service neither watches nor reads them).
- **Fee estimates** (Settings → Trading) list each broker that doesn't report commissions: its router's capability when
  connected, else its registry entry (Alpaca today). They save without an order service. A value that isn't a number of
  zero or more is refused, and the field shows the stored value again.
- **Account box default** follows D2: the account chosen last (the page's saved state), else the first live account, else
  the first paper account.

## As built in H6 (2026-12-14)

- **Calendar.** A `QTableView` over a model, one row per week holding a weekday of the month, columns MON to FRI and
  WEEKLY TOTAL; a delegate paints the day number, the net and "N trades", tinted by sign (none for no trades or a scratch
  day), "Holiday" with the closure's name in the tooltip, and a 2 px Highlight ring on the day the day table lists (on
  the weekly total for a week). Days outside the month are blank and can't be chosen. A click, or Return, Enter or Space
  on the current cell (handled by the calendar: macOS's item views don't activate on Enter), chooses a day or a week;
  each cell has an accessible text ("Wednesday, October 14: +$200.00, 2 trades"). A week clamped to one day of the month
  is titled as that day.
- **Its month (D10).** The chosen month; with Whole year, the latest month with trades, or the timeframe's last when
  there are none. With a month chosen, Prev and Next move the month box (so the whole page follows); with Whole year
  they move only the calendar and the day table under it, and the cards keep the year; a new selection or a restore
  goes back to the latest month, and so does a selection the page changes itself when the service changes (an account
  gone). A new year for YTD needs no comparison: the chosen day is kept only while inside the selection, and the shown
  month only while one of the timeframe's months.
  A chosen month without trades keeps the page (the cards and the calendar show the empty month, so Prev and Next stay
  at hand); the full-page "No closed trades" message is for a timeframe, ticker or kind with none. Prev stops at January and Next at the timeframe's last month (for YTD, the month of the
  date a fill made now lands on). The header reads "P&L calendar — October 2026" with "‹ Prev month", the month, "Next
  month ›"; under the grid, "October 2026 summary: Net P&L +$852.45 | 2 green days / 1 red day | Win ratio 66.7%" ("—"
  without green or red days).

## As built in H7 (2026-12-14)

- **Axis.** Ticks of 1, 2 or 5 times a power of ten covering the range and zero (0 to 42,850 gives 0 to 50K by 10K;
  −3,000 to 8,000 gives −5K to 10K by 5K). Money labels are compact: "+$10K", "-$2.5K", "+$26.4K", "$0".
- **Cumulative P&L.** Straight segments from 0 at the range's start (the timeframe, or the chosen month through today:
  D11), tinted up above zero and down below, the line in the same colours, the zero line emphasised, dots while there
  are 40 points or fewer. Month ticks over a year, days 1, 5, 10, … over a month. The tooltip gives the date, the day's
  net and trades, and the running total.
- **Calls vs puts.** For each right a P&L bar from a zero line on one $ scale shared by calls and puts, and a win-rate
  bar on 0–100% in the Highlight colour over a faint track, each with its label ("+$435", "50% win"), and the caption
  "Calls · 2 trades · 13 contracts". "No option trades" for Stocks or a selection without options.
- **By ticker.** Rows ranked by net, bars from a zero line (losses left, in the down colour) with their value, and "72%
  win · 860 contracts" (or shares) on the right. At most 8 rows, then "+N more" with the rest in its tooltip. A chosen
  ticker is highlighted; ranked below the eighth row, it takes the eighth row's place.
- Each chart's accessible description is a text summary of what it shows.

## As built in H8 (2026-12-14)

- **The page's width.** The filters (timeframe, month, account, ticker, kind) are in a flow layout and wrap onto a
  second row when narrow; the badge and Refresh stay on the right. Without that the filter bar set the page's minimum
  width (896 px on macOS, about 1,550 on the Windows CI runner), and since a stacked widget's minimum size is its largest
  page's, shown or not, it held the main window that wide in the Charts view too. The page scrolls sideways when the
  window is narrower than the calendar.
- **Under load (measured, macOS, 60 s):** the 5,000 messages a second load with the page shown while the service
  re-reads and rebuilds 20,000 fills every two seconds and the filters change every second: every one of 149,900 trades
  reached its ordered consumer, in order; the GUI thread's longest gap between 10 ms ticks was 66 ms (76 ms in the
  review's run); the longest rebuild (on the worker) 17 ms. `[perf]`: "the trade history page keeps the GUI thread free
  under the load while the service rebuilds 20,000 fills". The test asserts 500 ms, as `test_perf` does for its p99.
- **What stands in for what in that case:** the page is shown on its own, not in a `MainWindow`; ordered `TradeTopic`
  subscribers stand in for the charts (no `ChartWindow` or `LiveBarBuilder`); the fills come from an in-memory source,
  so a read chunk there is a copy (about 1 ms), not `OrderJournal::read_fills` under the store lock (4 ms for 5,000 rows,
  measured in H3). The plan's "with charts streaming" is met by the hub load and the measured GUI-thread gaps, not by
  real chart windows.

## Amended: clearing a paper account's history (D18, 2026-12-18)

The owner asked for a way to clear a paper account's trade history after resetting the account at the broker (IB resets
a paper account only from its Client Portal, and no API resets it).

- **D18, Clear history hides, it doesn't delete.** The journal is append-only and the order path reads it: a restart
  rebuilds working orders from it, and deleting a working order's rows would bring that order back as an outside order.
  So Clear history records where the account's history starts, as the `Setting` key
  `trade_history_start.<broker>.<account>` (UTC milliseconds as text; `trades::history_start_key`,
  `parse_history_start`). The trade history then leaves out that account's fills from before that time, and so do the
  charts' Trades layers, which read the same service. The journal keeps every row, and nothing on the order path reads
  the key.
- **Paper only.** Clear history sits beside the account box and is enabled only for an account the page lists as PAPER.
  For any other account it stays visible but disabled, and its tooltip says why. It isn't shown for the synthetic fills
  of `--demo-trade-history`. The engine's `apply_history_start` checks this again: it leaves out a fill only when that
  fill is paper. A live fill, or one whose paper flag is unknown, always counts, whatever key is stored.
- **By execution time.** The start is a time, not a journal row id: an execution the broker reports again after the clear
  (IB's `reqExecutions` on each connect returns the day's executions) keeps its own time, so it stays hidden. A row id
  would let one the journal first stored after the clear show as a new trade.
- **The account stays listed.** `accounts()` runs before the start applies, so a cleared account stays in the account box
  with an empty page. The page's empty message gives the date it was cleared.
- **Open positions.** The question names the account's open positions in the journal: a position still open at the start
  loses its opening fills, so its closing fill later counts as a new trade. The owner closes positions first. The broker's
  position list still shows them, so the completeness warning (D5) flags the difference.
- **Restore** (the button's menu) writes an empty value, so the account's history goes back to its first fill. Clearing
  again moves the start to the new time.
- **Where it applies:** `TradeHistoryService::compute` calls `normalise`, then `accounts`, then `apply_history_start`,
  then `build_trades`. `rebuild_env` reads each account's start once on the GUI thread, as it reads the fee rates.
  Clear history and Restore write the key and call `reload_settings()`. That rebuilds from the rows already read, without
  reading the journal again.

## To be measured (recorded here as each phase measures it)

- **H1 (measured): the fill read's query plan.** With the bundled SQLite (3.54.1) and the user store's schema at
  `user_version` 3, `EXPLAIN QUERY PLAN` of `fill_read_sql()` gives:
  `SEARCH e USING INTEGER PRIMARY KEY (rowid>?)`; `SEARCH o USING INTEGER PRIMARY KEY (rowid=?) LEFT-JOIN`; a correlated
  scalar subquery `SEARCH p USING INDEX order_op_ref (order_ref=?)` (the index holds each order's ops in rowid order, so
  nothing is sorted). No new index. Written plainly (`e.source IN (...)`), the planner chose the `UNIQUE (source, exec_id)` index instead and
  then sorted every fill for each chunk, so the filter is written `+e.source IN (...)` to keep it off that index. A test
  (`[trades][journal]`, "chunks that cover every row once") checks the plan.
- **H2 (checked): the cash-settled list against Cboe's product pages** (2026-12-14, the specification pages and the SPX
  Weeklys comparison table). Confirmed: SPX AM-settled, SPXW PM-settled, XSP PM-settled (no AM XSP series found), RUT
  AM-settled (third Fridays), RUTW PM-settled ("End of Week and Months"; the page's settlement-value text describes opening
  prices, a conflict on Cboe's own page). Not confirmed, because the pages failed (404) or their specification cells were
  empty in the fetched text: NDX, NDXP, VIX, VIXW and DJX. They stay on the list as the owner set it (D17); the H8 paper
  check compares one settlement. Cboe also lists SPXO, an AM-settled weekly SPX root, which is not on the owner's list.
- **H3 (measured): the read and the rebuild over 50,000 fill rows** (the hidden `[perf][trades]` test: 12,500 option round
  trips on one IB account, two executions and two commissions each; Apple M-series, Release, the bundled SQLite; 2026-12-14).
  The longest chunk under the store lock was **4 ms** (5,000 rows, 11 reads), so `record_op` waits at most that long. The
  rebuild took **36 to 42 ms** (normalise 24 ms, `build_trades` 8 ms, the account list 1 ms), after `normalise` stopped
  asking the environment for every row (it memoises the instrument, the broker's fee terms, the paper flag, the OCC parse
  and the trading date by hour). One selection's results took 4 ms and a month grid under 1 ms; the first show, read and
  rebuild together, about 85 ms.
- **H3 decision: the rebuild moves to a worker from 5,000 rows.** Above the 30 ms threshold at 50,000 rows, so a rebuild of
  5,000 rows or more runs on the worker pool over a copy of the rows. Its `Env` has the GUI-thread functions (`paper_of`,
  `reports_commission`, `fee_rate`) resolved before it starts; the instrument lookups go through a cache shared under a
  mutex. The previous result stays shown until the new one lands, an older generation's result is dropped, and the
  service's destructor waits for a running rebuild. One worker runs at a time: rebuilds asked for while it runs become one,
  started when it lands (H3 review: a burst of fills no longer queues a rebuild per event-loop turn). The GUI thread's part of a rebuild over 50,000 rows was about 1 ms.
  Below 5,000 rows a rebuild runs at once (a few ms), so a test or a small journal sees it synchronously. The selection
  results stay on the GUI thread (4 ms), cached per selection until the next rebuild.
- **Amended by 0021 (DE8, 2026-12-23): a fill rebuilds only what it touches.** The rows of the brokers with new rows are
  normalised again, and only the contracts whose fills changed get new trades; the 5,000-row rule counts the rows normalised
  again. Everything is still rebuilt at the first read, Refresh, a settings or symbol master change, the clock, the first
  lease after a change nobody looked at, and the first fill after an expired option's missing close is cached. The GUI thread's time for one fill, before and after (0021 has the parts): 16 to
  30 ms against 10 to 16 ms over 5,000 rows with 1 to 9 charts, and 40 to 258 ms against 32 to 38 ms over 50,000. Exec ids are
  joined within a broker, and trades with the same opening and closing times are ordered by the fill that opened them.
