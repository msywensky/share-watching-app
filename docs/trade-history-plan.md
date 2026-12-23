# Plan: Trade history and performance page

Status: **H0 done; H1 to H8 merged (#70, 2026-12-15), and D18's Clear history (#91, 2026-12-18); the owner's paper check (H8
item 3) is outstanding.** Written 2026-12-13 and checked against `main` at `60c7a96`. On 2026-12-13 the owner
answered D1 to D9 and set the year buttons. On 2026-12-14 the plan was reviewed against the mockup and re-checked against
`main` at `9d9e726` (code references updated), and the owner answered D10 to D17. The same day the chart trade overlays
(0016, [`chart-trade-overlays-plan.md`](chart-trade-overlays-plan.md)) amended H1, H2 and H3, marked "(0016)" below. It
is based on the owner's
mockup (a dark dashboard with filters, five KPI cards, a Monday-to-Friday P&L calendar with a day's trades below it, and
three charts) and on a prompt written by another model. That prompt is **not** the spec: where it disagrees with the code,
this plan follows the code (see "Corrections to the earlier prompt"). Phases are numbered **H0 to H8** so they don't collide
with the IB plan's 1 to 9 or the Alpaca plan's A0 to A5. Decisions go in `docs/decisions/0015-trade-history.md` (H0). When
a phase starts, its row in [`STATUS.md`](STATUS.md) changes in the same change.

## Context

The app records every fill it sees in the order journal (`user2.db`: `order_op`, `order_event`). The Portfolio panel's
Transactions tab lists this year's executions. Nothing turns fills into closed trades, P&L by day, win rates, or
anything else the mockup shows. This plan adds a read-only page that does: it reads the journal, pairs fills into round
trips, and shows statistics, a calendar and charts. It changes nothing in the order path.

## What the code does today (verified at `60c7a96`, line references updated at `9d9e726`)

| Fact | Where | What it means for this page |
|---|---|---|
| Executions are `order_event` rows with `source = 'execution'` (exec id, qty, price, `at` in UTC ms, account, `perm_ref`, `broker_order_id`, `corrects`; symbol, side and `cum_qty` in `raw_json`). A commission is a separate row with `source = 'commission'` and the same `exec_id`. `UNIQUE (source, exec_id)`. | `OrderJournal::append_execution`, `src/trading/journal.cpp:250`; schema in `src/store/stores.cpp` (user v1 to v3) | Everything the page needs is already stored. No migration. |
| The broker and paper flag of an app order are on `order_op` (`broker`, `paper`). The request (with `instrument.multiplier`) is in `payload_json`. | `journal.cpp:79` (`request_to_json`) | Join to `order_op` for the broker, paper flag and multiplier. |
| Executions of orders placed outside the app (TWS, Alpaca's site) are journaled under `order_ref = "ext:<broker>:<id>"`, with no `order_op` row and no paper flag. | `OrderService::on_execution`, `src/trading/order_service.cpp:1528-1600` | They are real trades and belong on the page. The broker comes from the ref. |
| `OrderJournal::load` never reads events of orders without an `order_op` row, so outside orders' executions from earlier sessions are not in memory after a restart. | `journal.cpp:354` | `OrderService::executions_of` misses them. |
| A restart reads every order of the current year and every unfinished one (DEF-03, fixed in #54). Earlier years come in only through `OrderService::show_earlier()`, the Orders panel's "Show earlier orders" switch. | `OrderService::load_journal`, `order_service.cpp:1665-1672`; `src/ui/orders_panel.cpp:238-246` | Prior years (the mockup's 2025 and 2024 buttons) need a journal read. |
| `OrderService::executions_changed` is emitted once per event-loop turn however many executions arrive (PERF-03). `main.cpp` relays it to the portfolio. | `order_service.cpp:1213`; `src/app/main.cpp:317-318` | Connect to it directly. No extra debounce. |
| Option executions carry the app's symbol: compact OCC (`SPY261016C00582000`). `symbology::parse_occ` gives root, expiry, right and strike. | `IbAccount::symbol_of` (`src/ib/ib_account.cpp:319`); `src/market/symbology.hpp:38` | Parse the symbol. `broker_contract` isn't needed. The OCC root isn't always the underlying (SPXW → SPX). |
| IB and the demo report commissions; Alpaca doesn't (`reports_commission = false`). The demo charges 0.65 per contract. | `src/ib/ib_orders.cpp:130`; `src/alpaca/alpaca_trading.cpp:762`; `src/demo/demo_broker.cpp:66`, `:106` | Fees are sometimes unknown. That is not the same as zero. |
| Alpaca's stream execution id and its FILL activity id are not known to match. Since A4 the router publishes a fill once per session by cumulative quantity (`AlpacaOrderRouter::new_fill`), but that memory starts empty after a restart. `on_execution` drops a repeat by cumulative quantity only for orders in memory. | `alpaca_trading.cpp:904` (`new_fill`), `:1328` (the FILL activities read); `order_service.cpp:1528-1600`; Alpaca plan, Still open 3 | An outside Alpaca order reconciled after a restart may be journaled twice under two ids. The page needs a duplicate guard. |
| No adapter publishes option expirations, exercises or assignments. | search of `src/ib`, `src/alpaca`, `src/demo` | An option that expires has no closing fill (decision D3). |
| An IB execution time with no zone becomes the time it arrived. | `ib_account.cpp:418` | A fill first seen in a later reconcile can land on the wrong day (Risks). |
| IB's commission report has `realized_pnl`, but `market::Execution` doesn't carry it. | `src/ibproto/ib_messages.hpp:492` | A future cross-check (Later). |
| Paper, live and demo use one `user2.db`. | `src/app/main.cpp:124` | Never add paper and live together. Show demo fills only in `--demo` (D2). |
| Trading dates: `MarketCalendar::trading_date(exchange, t)` gives the plain New York calendar date, with the bundled tzdata. `UsCalendar::holiday(date)` names closures, and `UsCalendar::early_close(date)` gives 13:00 on early-close days. | `src/market/market.hpp:77`, `:83`, `:100`; `src/market/market.cpp:266` | Every day bucket and the 0DTE test use New York dates. IB's overnight session and Alpaca's 24/5 trading start Sunday 20:00 ET, so a fill can fall on a weekend date (D16). |
| A fill carries no instrument kind or multiplier. For a contract that is neither a stock nor an option, IB journals its own local symbol (a future as `ESZ6`). | `market::Execution`, `src/market/broker.hpp:106`; `ib_account.cpp:344-349` | The engine can't tell a future from a stock by the fill alone, so it keeps only options and known US stocks (D15). |
| There is no navigation bar. Panels are ADS docks, and the View menu reopens them. Orders and Option chain are registered closed. | `MainWindow::build_panels`, `src/ui/main_window.cpp:248`; `build_menus`, `:346` (View at `:390`) | The page gets its own full-window view instead (D7). |
| Theme: a `QPalette` with dark and light schemes. Gains are `(38,166,154)` and losses `(239,83,80)`. | `MainWindow::set_theme`, `main_window.cpp:194`; `chart::Theme`, `src/chart/chart_types.hpp:27`; `src/ui/portfolio_panel.cpp:35` | Use these colours, not the mockup's hex values, and support the light theme too. |
| Qt modules: Core, Gui, Widgets, Network, WebSockets, Concurrent. Qt Charts isn't linked. | `CMakeLists.txt:34` | Qt Charts is GPL-3 or commercial, not LGPL, so CLAUDE.md's licence rule rules it out. Draw the charts with `QPainter`. |

## Corrections to the earlier prompt

| The prompt said | What is true | What this plan does |
|---|---|---|
| Avoid "the 3-day window trap": `OrderService::orders_` drops finished orders older than 3 days (DEF-03, PERF-04) | Fixed in #54: memory holds the current year. | Still reads the journal, for other reasons: earlier years, outside orders, and keeping the order service's memory unchanged. |
| Listen to `BrokerPortfolioService::executions_changed` and debounce with a 0 ms `QTimer::singleShot` | The portfolio only relays the order service's signal, which is already coalesced. | Connects to `OrderService::executions_changed`, reads only new rows, and waits while the page is hidden. |
| `OrderJournal::query_trade_history(since, until, account, ticker)` | The journal is small, so filtering in SQL saves nothing, and it would mean a new read for every filter change. | One incremental read of every fill (`order_event.id` above a watermark). Filters run in memory. |
| Use `broker_contract` to parse ticker, expiry, strike and right | The symbol is OCC, and `parse_occ` exists. | Parses OCC. The multiplier comes from the order's request, then the instrument master, then 100 (flagged as assumed). |
| FIFO lot matching gives each round trip's P&L | A trade that goes from flat back to flat has the same P&L under any lot method. | A trade is a position episode (D4, "Definitions"). FIFO lots are kept only for the realised part of an open trade. |
| Dark slate palette `#12161C` / `#1C2128` / `#2D333B`, green `#16A34A`, red `#DC2626` | The app has its own palette and a light theme. | Uses palette roles plus the app's up and down colours. The mockup sets the layout, not the colours. |
| QtCharts or QPainter | QtCharts isn't allowed (licence). | QPainter only. |
| "Wired into the main navigation" | There is no navigation bar. | A full-window Charts / Trade history switch (D7). |
| 0DTE = "trade date == expiration" | `order_event.at` is UTC. | 0DTE means the opening fill's New York trading date equals the expiry. |
| Not covered: paper/live, demo fills, expired options, fills the app never saw, Alpaca duplicates, fees not reported | See the table above. | Owner decisions D2, D3, D5 and D6, the duplicate guard, and a completeness check. |
| Test (d): "historical queries return trades older than 3 days" | DEF-03's own tests already cover this. | Tests for earlier years, outside orders, corrections, late commissions, duplicate ids, and paper/live separation. |

**The mockup's numbers don't add up, so don't use them as test values.** 132 W / 61 L is 68.4%, not 88.4%. October shows
+$42,360 against +$42,850 for the year, yet the curve climbs from January. The four trades listed for Oct 15 sum to
+$3,672, not +$3,680. The curve's y-axis puts +$35K above +$40K. "114 Contracts" and "79 Contracts" under the Calls/Puts
chart add up to 193, which is the trade count. These figures are consistent: Won − Lost = Net (71,228.15 − 28,377.75 =
42,850.40); profit factor 71,228.15 / 28,377.75 = 2.51; the first calendar row (+2,140 − 820 = +1,320); and 18 green /
5 red days = 78.3%. Tests use the hand-computed values in the appendix.

## Scope

In scope:
- Fills from the journal: app orders and outside orders, every year, every broker. US stocks and ETFs and options only
  (D15).
- Round trips per contract and account, with their statistics, the Monday-to-Friday calendar with weekly totals, the
  list of one day's trades, and three charts. Filters: timeframe, month (D10), account, underlying (and instrument kind,
  per D1).
- Live updates when a fill or a commission arrives.
- A completeness check: compare the journal's open positions with the broker's complete position list.

Out of scope (see "Later"): importing or backfilling fills the journal never saw; exercise and assignment events;
multi-leg strategies (Phase 8 is single-leg); futures, FX, bonds and crypto (D15; the owner doesn't need crypto); tags,
notes and screenshots per trade; MAE/MFE; CSV export; tax lots.

## Definitions (the numbers)

These go into 0015, and the tests use exactly these definitions.

**Fill.** One `order_event` row with `source = 'execution'` that no other execution corrects, for an option (an OCC
symbol) or a symbol the instrument master knows as a US stock or ETF. Other rows are skipped and counted (D15). Its
commission comes from the `source = 'commission'` row with the same `exec_id`. Fields: broker, account, paper flag, symbol,
kind, side, quantity (> 0), price, time (UTC), date, commission (optional), order key (`perm_ref`, else `broker_order_id`,
else `order_ref`), `cum_qty` (optional), multiplier.

**Date.** A fill's New York calendar date (`MarketCalendar::trading_date`), moved to the next trading day when it is a
Saturday, a Sunday or a holiday (D16). Every day bucket, close date and 0DTE test uses this date.

**Contract key.** (broker, account, symbol). The same contract at two accounts gives two separate trades.

**Trade (round trip).** Take one contract key's fills in time order (ties broken by event id) and keep a running signed
position. A trade opens when the position leaves 0 and closes when it returns to 0. A fill that crosses 0 splits in two:
the part that reaches 0 closes the trade, the rest opens a new one, and its commission splits by quantity. A trade is
**long** if it opens with a buy and **short** if it opens with a sell. "Side" shows the opening side and the right:
BUY CALL, SELL PUT, and so on.

| Field | Definition |
|---|---|
| Qty | Total quantity opened |
| Entry / Exit | Quantity-weighted average opening price / closing price |
| Gross | Long: (Exit − Entry) × Qty × multiplier. Short: (Entry − Exit) × Qty × multiplier. This equals the sum of the FIFO matches. |
| Fees | Sum of the commissions of its fills, split parts included. For a broker that doesn't report commissions, the estimate from the owner's rate instead, and the trade is marked `fees_estimated` (D6). `fees_complete` is false if a fill has neither: an IB commission not in yet, or no rate set. |
| Net | Gross − Fees |
| Open / close time | The first opening fill / the fill that brings the position back to 0 |
| Hold | Close time − open time (D9) |
| Close date | The date (above) of the closing fill. The whole Net lands on this date (D4). |
| Win / Loss / Scratch | Net > +0.005 / Net < −0.005 / anything between |
| 0DTE | Option only: the opening fill's date equals the expiry |
| Underlying | The option's underlying, from the instrument master, else the OCC root. A stock's own symbol. |
| Open trade | Not back to 0 when the data ends. It isn't counted in any statistic. It is listed with the realised part of its FIFO lots. |
| Expired | See D3, and D17 for cash-settled index options |

**Statistics over a selection.** A selection is the closed trades whose close date falls in the timeframe (and in the
month, when one is chosen: D10) and that match the account, underlying and kind filters.

| Figure | Definition |
|---|---|
| Net P&L | Sum of Net |
| Won / Lost | Sum of Net over wins / over losses (Lost is negative) |
| Win rate | W / (W + L). Scratches are left out, and shown when there are any. |
| Profit factor | Won / \|Lost\|; "—" when there are no losses |
| Trading days | Distinct close dates in the selection (D8) |
| Avg day / Med day | Net / trading days; the median of the daily nets |
| Avg / Med trade | Net / Trades; the median of Net over every closed trade, scratches included |
| Avg / Med win, loss | Mean and median of Net over wins, and over losses. The median of an even count is the mean of the two middle values. |
| Avg / Med hold | Over every closed trade |
| Max drawdown | The largest fall of the cumulative curve below its running peak, the peak starting at 0 (D12). "$0.00" when the curve never falls. It is measured on closed trades by day, not intraday equity, and the tooltip says so and gives the peak and trough dates. |
| Largest win / loss | The highest Net among wins / the lowest among losses; "—" when there are none. The tooltip gives the date and contract. |
| Calls / Puts | Net and win rate over the option trades with right C / P |
| Contracts | Sum of Qty over option trades |
| 0DTE % | 0DTE option trades / option trades. The tooltip also gives the share by contracts. |
| Fees | Sum of Fees, with the estimated part shown separately (D6). "—" when no fill in the selection has a fee, reported or estimated. Follows every filter (D13). |
| Trades | Count of closed trades. Follows every filter (D13). |
| Day cell | Sum of Net of the trades closing that date, with their count |
| Weekly total | Sum of that row's days that fall in the month |
| Month summary | Net = sum of the cells. Green / red days = cells > 0 / < 0. Win ratio = green / (green + red). |
| Cumulative curve | One point per date with closes in the selection (the timeframe, or the chosen month: D11): the running sum of the day cells, starting from 0 |
| By ticker | Per underlying: Net, win rate, contracts. Ranked by Net, highest first. |

**Timeframe.** YTD is 1 January of the current New York year to today. A year button covers 1 January to 31 December of
that year. The buttons are fixed (owner, 2026-12-13): YTD and the two years before it, computed from today's New York date.
In 2026 they read YTD, 2025, 2024; in 2027 they read YTD, 2026, 2025, with no code change. A year with no trades shows the
empty state. In 2028, decide whether older years need buttons. The month box narrows the selection to one month of the
timeframe (D10).

**Invariants the tests check.** The weekly totals sum to the month's Net. The day cells sum to the month's Net. The
curve's last point equals the selection's Net. Won + Lost = Net − scratches (to the cent). Fees + Net = Gross. The fees of
a split fill sum to its commission. Max drawdown is ≤ 0. Every invariant holds with a month chosen too.

## Owner decisions (D1 to D9 answered 2026-12-13; D10 to D17 on 2026-12-14)

| # | Question | Recommendation | Why |
|---|---|---|---|
| D1 | Stocks too? | **Answered: yes, both.** The engine handles stocks and options from H2 (stocks with multiplier 1). The filter bar gets Options / Stocks / All, defaulting to All. The Calls vs puts chart and the Options volume card always count options only (D13). | Phase 8 trades stocks as well as options. |
| D2 | Paper, live and demo | **Answered: no "All accounts" view.** The account box lists each account with its PAPER / LIVE badge (as in the Portfolio panel), and every figure is that one account's. It starts on the account chosen last (saved with the page), else the first live account, else the first paper account. Demo accounts are listed only in `--demo`. | One `user2.db` holds every mode. Showing one account at a time can't mix them. |
| D3 | An option with no closing fill once its expiry has passed | **Answered: agreed** (amended by D17 for cash-settled index options). After the expiry date's regular session closes, the open part closes at 0 on the expiry date (hold ends at the regular close: 16:00 New York, or 13:00 on an early-close day, from `UsCalendar::early_close`) and is marked "Expired (estimated)". If the history cache has the underlying's close for that date and the option was in the money, it is also marked "Check: may have been exercised or assigned". | Losing 0DTE trades usually expire. Leaving them open would inflate the win rate. Without exercise events, an estimate that says it's an estimate is the honest choice. |
| D4 | Which day a trade's P&L lands on | **Answered: agreed.** Its close date, for the whole trade. | The mockup's day header equals its cell total, which only holds if trades land whole. The alternative (each closing fill's realised P&L on its own day) matches a broker's daily realised P&L, but then a cell no longer equals the trades listed under it. |
| D5 | Fills the journal never saw (before the app was used, or while it was closed longer than the broker's lookback) | **Answered: agreed.** Show what the journal holds and say so: in the empty state, in a tooltip on the timeframe, and with a warning badge when the journal's open positions differ from the broker's complete list. Backfill is a later plan. | Backfill needs its own decision on where imported fills are stored. |
| D6 | Fees the broker doesn't report (Alpaca) | **Answered: estimate from a rate.** Settings → Trading holds a per-contract and a per-share fee rate for each broker that doesn't report commissions (Alpaca today). Each fill's fee is the rate × its quantity, marked estimated and shown with "≈". With no rate set, fees show "—", marked "fees not reported", and Net = Gross. A missing IB commission shows "pending" until it arrives. The rates are used only by the trade history, never by orders. | Alpaca charges regulatory fees it doesn't report on fills; a rate the owner sets gets Net close without pretending to be exact. |
| D7 | Where the page lives | **Answered: a full-window view switch** (see "The view switch"). Charts / Trade history in the Workspace toolbar and the View menu, with Ctrl+1 / Ctrl+2. Charts keep streaming while the Trade history view is shown. No pop-out window. The page's content scrolls vertically, and below about 1,100 px wide the chart column moves under the calendar. | A dock shares the chart area: tabbed, it fills only one area of a split layout, and floating isn't available on Wayland. |
| D8 | Avg / Med day denominator | **Answered: agreed.** Days with at least one closed trade | It matches the mockup: 42,850.40 / 931.50 = 46 days. The alternative is every session in the timeframe. |
| D9 | Hold time | **Answered: agreed.** First opening fill to the closing fill | Simple, and it's what trade journals show. The alternative is a quantity-weighted FIFO hold (29.5 min instead of 40 min in vector V1). |
| D10 | The month box | **Answered: it filters the whole page.** It lists "Whole year" (the default) and the timeframe's months up to today. A chosen month narrows every card, chart and the calendar to it. With Whole year, the calendar opens on the latest month with trades and its Prev/Next move only the calendar. With a month chosen, Prev/Next change the box, so the whole page follows. Prev/Next never cross the year. Changing the timeframe sets the box back to Whole year. | In the mockup the box looked like a filter but moved only the calendar, and Prev from January switched the year button, changing the cards as a side effect. |
| D11 | The cumulative curve with a month chosen | **Answered: that month only, from 0**, with day ticks. Its last point is the month's Net, like every other figure. | The alternative (the year's curve with the month shaded) wouldn't follow the filter. |
| D12 | The Calls vs puts card repeats the Calls vs puts chart | **Answered: the card becomes Drawdown**: max drawdown, largest win and largest loss. The chart stays. | The mockup's card and chart showed the same figures. |
| D13 | Option figures with the kind filter on Stocks | **Answered: Trades and Fees move to the Net P&L card** and follow every filter. The Options volume card and the Calls vs puts chart count options only, and show "No option trades" when the filter is Stocks. | In the mockup the Options volume card also carried Trades and Fees, which would have ignored the filter. |
| D14 | Fees in the day's trades | **Answered: a Fees column** before Net P&L: "≈" for an estimate, "pending" for an IB commission not in yet, "—" with no rate. | Net = Gross − Fees has to be checkable per trade, and H8 compares fees with IB's commission reports. |
| D15 | Fills of instruments other than US stocks and options | **Answered: skipped and counted.** The owner doesn't need crypto. Only an OCC option symbol, or a symbol the instrument master knows as a US stock or ETF, makes a fill. Other fills (futures, FX, bonds, crypto) are skipped, logged once, and counted in the completeness tooltip. The completeness check compares stocks and options only. | A fill carries no kind or multiplier, so a fallback of "a stock, multiplier 1" would book a future at the wrong size. |
| D16 | Fills dated on a weekend or holiday | **Answered: the next trading day.** A fill keeps its New York calendar date unless that date is a Saturday, a Sunday or a holiday; then it moves to the next trading day. A Tuesday 21:00 fill stays on Tuesday. | IB's overnight session and Alpaca's 24/5 trading start Sunday 20:00 ET. The calendar has no weekend columns, and its cells must sum to the month. |
| D17 | Cash-settled index options at expiry (amends D3) | **Answered: intrinsic value, estimated.** For a root on the engine's cash-settled list (PM-settled: SPXW, XSP, NDXP, RUTW; AM-settled: SPX, NDX, RUT, VIX, VIXW, DJX; H2 checks the list against Cboe's product pages), the open part closes at max(0, close − strike) for a call or max(0, strike − close) for a put, from the index's close in the history cache (`close_on`). It is marked "Expired (estimated)", and an AM-settled one also "approximate: AM-settled", because it settles on the expiry morning's opening prints. With no close in the cache, it closes at 0 marked "Check: settled in cash, value unknown". | These options settle in cash at intrinsic value, with no fill and no shares, so closing them at 0 is wrong when they finish in the money. |

## Design

### Where each part lives

| Part | Module (layer) | Files | Agent |
|---|---|---|---|
| Fill read (SQL, read-only) | `swa_trading` (L6) | `trading/journal.{hpp,cpp}`: `FillRow`, `OrderJournal::read_fills` | infra-dev |
| Trade engine (pure functions, Qt Core only) | **new** `swa_trades` (L6, `DEPS swa_trading`) | `trades/round_trips.{hpp,cpp}` | infra-dev |
| Service (state, live updates) | `swa_trades` | `trades/trade_history.{hpp,cpp}`: `TradeHistoryService` | infra-dev |
| Context entry | `swa_ui` | `ui/app_context.hpp`: `trades::TradeHistoryService* trade_history` | infra-dev (owns `AppContext`) |
| Page | `swa_ui` (L7, add `swa_trades` to its DEPS) | `ui/trade_history_panel.{hpp,cpp}` | ui-dev |
| Calendar | `swa_ui` | `ui/pnl_calendar.{hpp,cpp}` | ui-dev |
| Charts | `swa_ui` | `ui/pnl_charts.{hpp,cpp}` | ui-dev |
| Colours, money format, digit font | `swa_ui` | `ui/pnl_style.{hpp,cpp}` | ui-dev |
| View switch, chart demand rule | `swa_ui` | `ui/main_window.{hpp,cpp}`, `ui/chart_window.{hpp,cpp}` | ui-dev |
| Wiring, CLI | L8 | `src/app/main.cpp` | infra-dev |

**Why a new module.** `swa_trading` is the order path, and the trading-safety reviewer reads every change to it. Only the
SQL read goes there, so all `order_op` / `order_event` SQL stays in `journal.cpp`. The analytics go in a module above
it. Link dependencies then guarantee the order path can never read the page's results. `swa_portfolio` doesn't link
`swa_trading`, and it shouldn't start to.

**Dependencies are injected.** Like `OrderService::Env`, the engine and the service take a struct of functions built in
`main.cpp`: `trading_date(Millis)` (`MarketCalendar::trading_date("US", t)`), `instrument(symbol)` (kind, multiplier and
underlying code from `InstrumentMaster`, or none; D15), `paper_of(broker, account)` (`OrderService::paper_of`), `reports_commission(broker)`, `fee_rate(broker)` (D6: the
per-contract and per-share rates from `Setting` rows, or none),
`holiday(QDate)` (`UsCalendar::holiday`), `early_close(QDate)` (`UsCalendar::early_close`, D3),
`close_on(underlying, QDate)` (D3 and D17, from the history cache, optional),
`positions(broker)` (`hub_.last(PositionsTopic)`), and `now()`. `swa_trades` then needs no dependency beyond
`swa_trading`, and tests need no calendar files.

### Read path (H1)

`QVector<FillRow> OrderJournal::read_fills(qint64 after_id, int limit)`:
- Follows the rule for reading a store (RUNTIME_MODEL §3): `flush()`, then take `user_.mutex()`, never the other way round.
- Reads `order_event` rows with `id > after_id AND source IN ('execution', 'commission')`, `ORDER BY id LIMIT limit`. For
  each order it takes `broker`, `paper` and the request's `instrument.multiplier` from the order's first op that isn't a
  cancel, by rowid (a replacement's first op is the replace, an amend; correlated lookups on the `order_op_ref` index). The range scan on `id` is the rowid, so no new index is expected.
  Check this once with `EXPLAIN QUERY PLAN` and record the result in 0015.
- Sets `FillRow::broker` from the op, or else from an `ext:<broker>:<id>` ref. A row with neither is returned with an
  empty broker, and the engine logs and skips it.
- Changes no write path and adds no migration. `user_version` stays 3.
- Reads in **chunks** (the service asks for at most N rows a call, at first 5,000). Each chunk holds the store lock only
  briefly. This matters because `record_op` waits on the store writer before an order is sent (`journal.cpp:181`), and
  the writer can't run while a read holds the lock. Measure the longest chunk in H3 and record the bound in 0015.

**Why not `OrderService::executions_of`.** It holds only the current year, unless `show_earlier()` has run. That is the
Orders panel's switch, and it loads every earlier order into the order service. It also lacks outside orders' earlier
executions. The page must not change what the order service or the Orders panel holds.

### Trade engine (H2)

All functions are pure, run on value copies, and are safe to call on a worker thread:
- `normalise(rows, env) → fills`: drops corrected executions (`corrects`, across all rows read so far), attaches each
  commission by exec id (a commission that arrives first waits for its execution), estimates the fee of a fill
  whose broker doesn't report commissions from `env.fee_rate` (rate × quantity: per contract for options, per share for
  stocks; marked estimated), sets broker and paper (from the op,
  else `env.paper_of`, else Unknown), parses OCC, and dates each fill (D16). It skips a row that is neither an OCC option
  nor a US stock or ETF in `env.instrument`, logs it once, and counts it (D15). It applies the **duplicate guard**: rows with the same (broker,
  account, order key, `cum_qty` > 0, qty, price) are one fill; it keeps the lowest id and logs the ids it dropped, once.
  Multiplier: from the op, else `env.instrument`, else 100 for an OCC option (flagged `multiplier_assumed`; roots ending
  in a digit, which are adjusted classes, are flagged as well), else 1 for a stock. (0016) A root ending in a digit that
  `env.instrument` knows as a stock or ETF (the demo's DEMO1) is not an adjusted class: it is its own underlying and isn't
  flagged.
- `build_trades(fills, env) → {closed, open}`: episodes, splits at a crossing, FIFO lots, hold, 0DTE, D3 and D17 expiry
  closes. (0016) Each trade also carries `matches`: the (opening leg, closing leg, quantity, gross) pairs from its FIFO
  lots, for closed and open trades, whose gross sums to the trade's gross (an open trade's realised gross). The chart lines
  follow them. A match names its legs by their index in `Trade::legs`, which carry the fill ids: an expiry close has a
  leg (fill id 0) but no fill, and a fill through zero is a leg in each of its two trades.
- `summarise(trades, selection)` (with average and median trade, max drawdown, largest win and loss), `month_grid(trades,
  selection, year, month)`, `cumulative(...)`, `by_ticker(...)`, `calls_puts(...)`, `timeframes(today)`,
  `months(timeframe, today)`, `accounts(fills)`, `underlyings(trades, selection)`. A selection carries an optional month
  (D10).
- `completeness(open trades, positions, skipped)`: compares each (broker, account, symbol) open quantity of a stock or
  option with the broker's **complete** position list (`PositionList::complete`), ignoring the list's other instruments,
  and reports the differences and the count of skipped fills (D15).
- `month_grid` rows are the weeks (starting Monday) that contain a weekday of the month: always 4 or 5 rows. There are 5
  day columns, Mon to Fri, plus the weekly total. Days outside the month are blank. A holiday cell carries the holiday's
  name.

### Service and live updates (H3)

`trades::TradeHistoryService` (QObject, GUI thread):
- State: `rows_` (all `FillRow`s read), `watermark_` (the highest event id read), `fills_` and `trades_` (derived),
  `generation_`, `leases_` (how many readers hold the service), `dirty_`, and a per-selection results cache cleared on
  every rebuild.
- (0016) `lease()` returns an RAII lease; the service is active while one is held. The page holds one while it is shown,
  and each chart window holds one while its Trades layer is shown and the window is visible. Nothing is read before the
  first lease. With the charts' Trades layer on by default, the first read is at start-up, in the same chunks.
- `on_executions_changed()` (connected in `main.cpp`): sets `dirty_`. If active, it schedules one incremental read on
  the next event-loop turn. A burst gives one read, because the signal is already coalesced and the service merges its
  own schedule too.
- `refresh()`: the Refresh button. Sets the watermark to 0 and reads everything again.
- The first read goes in chunks across event-loop turns, with a "Reading fills…" state the page shows.
- Rebuild: `normalise` + `build_trades` run on all rows (the data is small). If the H3 measurement shows a rebuild over
  ~30 ms, it moves to `QtConcurrent::run` on a value copy, returns by a queued call, and a result from an older
  `generation_` is dropped. The previous result stays shown in the meantime.
- Settings: `reload_settings()`, called after the Settings dialog closes (as `OrderTicket::reload_settings` is), rebuilds
  with the new fee rates.
- Day rollover: a timer at the next New York midnight rebuilds, because YTD and D3 expiries depend on the date.
- Positions: subscribes to `PositionsTopic` while active, for the completeness check.
- `changed()` signal. Const accessors for the page.
- **Fill source** is an interface: the journal in normal runs, or a deterministic synthetic generator for
  `--demo --demo-trade-history` (the screenshot smoke test and owner review). Synthetic fills are never written to
  `user2.db`. (0016) The synthetic source also makes today's fills on the demo symbols, so the chart smoke test shows
  trades: the latest session with 15 minutes behind it gets a fixed set on DEMO1 and DEMO2 (closed and open, stock and
  option), at `DemoMarket::price_at`'s prices.

### Runtime state (goes into `RUNTIME_MODEL.md`)

- §1: `FillRow` (`journal.hpp`) is a read copy of `OrderEvent`/`Execution` plus its commission row, not persisted.
  `trades::Fill` and `trades::Trade` are derived and transient.
- §2, new row "Trade history": owned by `TradeHistoryService` (`rows_`, `watermark_`, `fills_`, `trades_`, cache). Sole
  writer: the GUI thread (a worker computes only on a copy). Read through const accessors by the page. Derived from
  `order_event` and `order_op`, rebuilt on change, reset on restart. Never read by `OrderService` or any order check.
- §3: add `TradeHistoryService` to the GUI thread's objects, and `read_fills` (flush, then lock, chunked) to the blocking
  calls, with the measured chunk bound.
- §5, new row D11 "Executions (history copy)", P3, allowed: a read-only copy of `order_event` rows for statistics.
  `TrackedOrder::executions` stays the one copy the order path and the Transactions tab use.

### The view switch (D7)

The owner wants to go back and forth between the charts and the P&L page, with the page using the whole window
(2026-12-13).

- **Structure.** `MainWindow`'s central widget becomes a `QStackedWidget` with two pages: the dock workspace and
  `TradeHistoryPanel`. Today the dock manager is built with the main window as its parent (`main_window.cpp:85`), and ADS
  then makes itself the central widget. Built with the stack as its parent, it doesn't, and the stack holds it. Charts,
  panels, docking and saved layouts are otherwise unchanged.
- **The switch.** Two exclusive, checkable actions, "Charts" and "Trade history". They sit at the start of the Workspace
  toolbar (`main_window.cpp:77`) and in the View menu, with Ctrl+1 and Ctrl+2 (⌘ on macOS); no other action uses those
  keys today. The menus, the toolbar and the status bar (broker status, the Unknown-orders count) stay in both views. A
  chart floated into its own window stays on screen in both views.
- **Start-up.** The app always starts on Charts; the view isn't saved. The reason: a chart opens its series only when it
  is first shown (`defer_load_`, `ChartWindow::showEvent`, `chart_window.cpp:893`), so starting on the Trade history
  view would leave the charts unloaded and not streaming. `--trade-history` starts on the Trade history view for the
  screenshot smoke test.
- **Charts keep streaming (owner, 2026-12-13).** `ChartWindow::update_live_demand` drops a chart's demand when
  `!isVisible()` (`chart_window.cpp:882`). The test becomes "visible in its workspace": `isVisibleTo(workspace)`, where
  the workspace is the dock manager, which `MainWindow` passes to each chart. A null workspace keeps today's
  `isVisible()`, for tests and charts outside the workspace. Qt's check walks up from the chart and stops below the
  workspace, so:
  - a chart in its area's front tab keeps its demand while the stack shows the Trade history view;
  - a chart in a background tab still releases it, as today, because its dock widget is hidden;
  - a chart in a floating window keeps it while the window is shown.

  `update_live_demand` also keeps the existing subscription when nothing changed, rather than replacing it, so a switch
  doesn't drop and re-add the demand. Chart alerts and triggers keep running because the charts keep receiving bars.
- **Other panels pause.** The Watchlist, Option chain and Portfolio panels keep their own show/hide rules
  (`panels.cpp:509-522`, `option_chain.cpp:461-469`, `portfolio_panel.cpp:512-520`). They release their demand while the
  Trade history view is up and take it back on return, as they do in a background tab. Only charts are exempt, which
  also leaves the lines for the charts (IB allows 100).
- **The page holds a service lease** only while the Trade history view is shown: it takes it in its show event and drops it
  in its hide event (0016: the charts hold their own).
- **ADS checks (H4).** With a parent that isn't a `QMainWindow`, ADS 4.5.0 must still handle floating windows, the drop
  overlays while dragging, `saveState`/`restoreState`, focus highlighting, and the new-chart button added on
  `dockAreaCreated` (`main_window.cpp:86`).

### The page

```
TradeHistoryPanel
├─ filter bar: [YTD][2025][2024]  [Whole year ▾]  [Account ▾]  [Ticker ▾]  [Options|Stocks|All]  … [⚠ completeness] [⟳ Refresh]
└─ QScrollArea
   ├─ KPI row: Net P&L · Avg day/trade · Med day/trade · Drawdown · Options volume   (5 × KpiCard, QFrame)
   └─ QSplitter (horizontal)
      ├─ left:  P&L calendar (title · ‹ Prev month · month · Next month ›; 6-column grid; summary line)
      │         Day's trades (collapsible header "Trades for Thursday, Oct 15, 2026 (4 trades · +$3,680.00)"; table)
      └─ right: Cumulative P&L curve · Calls vs puts P&L and win rate · Win rate and P&L by ticker
```

- **Page state:** created when `ctx_.trade_history` is set. `state()`/`restore()` save the timeframe, month, account,
  ticker, kind, splitter sizes and whether the day table is collapsed, in the workspace with the other panels' states. A
  saved month outside the restored timeframe restores as Whole year.
- **Filters:** the timeframe is a `QButtonGroup` of checkable `QToolButton`s. The month box (D10) lists "Whole year",
  the default, then the timeframe year's months up to today; changing the timeframe sets it back to Whole year. The
  account box follows D2, with `base::mask_account` and badges. The ticker box lists the underlyings in the timeframe.
  All filters apply to everything on the page.
- **KPI cards:**
  - Net P&L: Net; Won and Lost; win rate (W / L, and scratches when there are any); profit factor; Trades; Fees, with
    the estimated part marked "≈" (D13).
  - Avg day / trade: Avg day (large) and Avg trade; Avg win and Avg loss; Avg hold.
  - Med day / trade: Med day (large) and Med trade; Med win and Med loss; Med hold.
  - Drawdown (D12): Max drawdown (large); Largest win; Largest loss.
  - Options volume: Contracts (large); 0DTE %. Options only, and "No option trades" when the kind filter is Stocks
    (D13).
- **Calendar:** a `QTableView` with a model (rows are weeks; columns MON, TUE, WED, THU, FRI, WEEKLY TOTAL) and a
  delegate that paints the day number, the net, "N trades", a tint (an up or down colour at low alpha; neutral for no
  trades or a scratch day), "Holiday" for closures, and a 2 px Highlight ring on the selected cell. The view gives
  keyboard navigation and accessibility. It shows the chosen month, or with Whole year the latest month with trades.
  Prev/Next follow D10: with Whole year they move only the calendar, with a month chosen they change the month box; they
  are disabled at January and at the timeframe's last month (the current month for YTD). Clicking a day fills the day
  table, which defaults to the latest day with trades in the calendar's month. Clicking a weekly total lists that week's
  trades.
- **Day table:** a `QTableView` with a static model (not `LiveTableModel`, which is for tick-driven tables). Columns:
  Time (open, New York, with the date, "14 Oct 15:50", when the trade opened before the day it closed), Contract
  ("SPY 582C 0DTE"; a non-0DTE contract adds the expiry, "TSLA 250C 16 Oct 26", and the tooltip gives the OCC symbol),
  Side, Qty, Entry / Exit, Hold ("40m", "3h 05m", "2d 3h"), Fees (D14: "≈0.20" estimated, "pending", or "—"), Net P&L.
  Expired and "check" trades carry a tag. The Net P&L tooltip gives Gross and Fees.
- **Charts** (QPainter, `pnl_charts`), sharing one axis helper (1-2-5 nice ticks, labels like "+$10K"):
  - Cumulative P&L: straight line segments, not a spline (a smoothed curve shows values that never existed). The area
    to zero is tinted up above zero and down below. The zero line is emphasised. Month ticks over a year; over a chosen
    month, that month only from 0 with day ticks (D11). Hover shows the date, the day's net and the running total.
  - Calls vs puts: for each right, a P&L bar ($ scale, labelled "+$26.4K") and a win-rate bar (0–100% scale, Highlight
    colour, labelled "71% win"). Below: "Calls · 114 trades · 1,420 contracts". The two scales are separate and every
    bar carries its value. "No option trades" when the kind filter is Stocks (D13).
  - By ticker: rows ranked by net. Bars grow from a zero line; negative bars go left in the down colour. On the right:
    "72% win · 860 contracts". At most 8 rows, plus "+N more" with a tooltip. A selected ticker is highlighted rather
    than shown alone.
- **Style:** palette roles for surfaces (`Base`, `AlternateBase`, `Window`), text and muted text (`PlaceholderText`).
  Up and down colours come from one helper, `pnl_style`, which takes `chart::Theme`'s values and alpha tints per theme.
  Money is shown as "+$1,234.56" / "-$1,234.56" in the en_US format (the app is US-only). The sign is always there, so
  colour isn't the only cue. Numbers use tabular digits: `QFont::setFeature("tnum")` needs Qt 6.7 (CMake allows 6.5; CI
  uses 6.8.3), so guard it with `QT_VERSION_CHECK(6, 7, 0)` and fall back to the fixed-pitch system font for numeric
  columns.
- **States:** "Reading fills…"; empty ("No closed trades in 2025. This page shows the fills this app recorded, live or
  in a broker's reconcile; fills from before you used it, or from while it was closed longer than the broker keeps them,
  aren't included."); and a completeness warning that lists the differences in a tooltip.
- **Accessibility:** accessible names on the cards and charts. Each chart gives a text summary in its accessible
  description.

## Phases

One PR per phase, to `msywensky/share-watching-app` `main`, with Conventional Commit prefixes. Each implementer
hands off with the `implementer-handoff` skill. `code-reviewer` reviews every phase, and `trading-safety-reviewer` also
reviews H1 (it touches `journal.cpp`). `qa` runs the suites before a phase is accepted.

### H0: Decisions and documents (docs only)

1. The owner answers D1 to D9.
2. Write `docs/decisions/0015-trade-history.md`: the definitions, the answers, the read path and lock rule, the ban on
   Qt Charts, and the mockup's role (layout only).
3. Add the owner's mockup as the ui-dev spec: [`docs/mockups/trade-history.png`](mockups/trade-history.png). 0015 notes
   that its numbers are illustrative.
4. `STATUS.md`: rows for H1 to H8, "Not started".

Commit: `docs: plan the trade history page`. **Exit:** the decisions are recorded.

### H1: Journal fill read (`swa_trading`)

Agent: infra-dev. Reviews: code-reviewer and trading-safety-reviewer.

1. `struct FillRow` in `journal.hpp`: event id, source, order ref, exec id, qty, price, commission (optional), time,
   account, perm ref, broker order id, corrects, symbol, side, `cum_qty` (optional), broker, paper, multiplier (0 = none).
   (0016) Also `underlying_px`, `underlying_basis` and `underlying_at` (optional), from `raw_json.underlying`.
2. `OrderJournal::read_fills(after_id, limit)` as in "Read path".
3. Tests (`tests/app/test_trades.cpp`, `[trades][journal]`, added to `tests/app/CMakeLists.txt`):
   - "the fill read returns the executions and commissions of app and outside orders, oldest first"
   - "the fill read takes the broker and paper flag from the order's op, and an outside order's broker from its ref"
   - "the fill read takes the multiplier from the order's request"
   - "the fill read returns only rows after the watermark, in chunks that cover every row once"
   - "the fill read sees an execution posted just before it" (the flush rule)
   - "the fill read finds earlier years' fills and leaves the order service's orders unchanged"
   - "a commission written after its execution arrives in a later read"
   - "the fill read returns an option fill's recorded underlying price, and none for a fill without one" (0016; the test
     writes `raw_json.underlying` itself in SQL, since nothing writes it before C1)
4. Documents: `orm.json` (add to the `OrderEvent` and `Execution` notes that they are read by `read_fills`. Amend the
   observation "Outside orders are runtime-only, by design": their execution and commission rows are now read, for the
   trade history only, never for order state. Update `source.checked_against_commit`). `RUNTIME_MODEL.md` §1 and §3.
   `requirements-traceability.md`.

Commit: `feat: read the journal's fills for the trade history`. **Exit:** CI green on all three OSes; review findings applied.

### H2: Trade engine (`swa_trades`, pure)

Agent: infra-dev.

1. `swa_module(swa_trades SOURCES trades/round_trips.cpp trades/round_trips.hpp DEPS swa_trading)` at L6. Update the
   layer table in `CLAUDE.md`.
2. `Env`, `normalise`, `build_trades`, `summarise`, `month_grid`, `cumulative`, `by_ticker`, `calls_puts`,
   `timeframes`, `accounts`, `underlyings`, `completeness`, as in "Trade engine".
3. Tests (`[trades][engine]`), using the appendix vectors:
   - "a long call scaled in and out is one trade with its fees" (V1), and "an open trade is left out of the statistics
     and shows its realised part" (V1 cut after F3)
   - "a short put's P&L and 0DTE flag" (V2)
   - "a fill through zero closes one trade and opens the next, and splits its commission" (V3)
   - "a trade's FIFO matches pair each opening fill with the fills that closed it, and sum to its gross" (V1, V3; 0016)
   - "a corrected execution counts once, at its corrected price" (V4)
   - "a broker that doesn't report commissions gets estimated fees from its rate, and none without a rate" (V11)
   - "the same fill under two execution ids counts once" (V7)
   - "an option still open after its expiry closes at zero, marked expired" (V6), and "before the session's close it
     stays open"
   - "on an early-close day an expiring option closes at 13:00" (V6, early-close case)
   - "an in-the-money cash-settled index option expires at its intrinsic value, and at zero marked Check with no close"
     (V14)
   - "a fill on a weekend or holiday counts on the next trading day" (V12)
   - "a fill that is neither an option nor a known US stock is skipped and counted" (V13)
   - "a trade lands on its close date, also across a year end"
   - "statistics over a selection" (V10: net, won, lost, win rate, profit factor, average and median day, trade, win,
     loss and hold, max drawdown, largest win and loss)
   - "a month narrows the selection, and its curve starts at 0" (V10, month case)
   - "calls and puts, contracts and the 0DTE share count options only"
   - "by ticker ranks underlyings by net and maps an OCC root to its underlying"
   - "a selection covers one account only" (V8)
   - "a month's grid has Monday-to-Friday columns and 4 or 5 rows" (October and August 2026, February 2027), "the weekly
     totals and the day cells each sum to the month's net", "a holiday cell is named" (26 Nov 2026)
   - "the year buttons are YTD and the two years before it, from today's date" (a 2027 clock gives YTD, 2026, 2025)
   - "completeness reports a contract the journal holds open and the broker's complete list doesn't", "an
     incomplete list is not compared", and "a position in another instrument is not a difference"

Commit: `feat: pair fills into round trips and compute trade statistics`. **Exit:** every vector passes; `swa_trades`
links no Qt Widgets.

### H3: Trade history service and wiring

Agent: infra-dev.

1. `trades/trade_history.{hpp,cpp}`: `TradeHistoryService` and the fill source interface (journal, synthetic).
2. `AppContext::trade_history`. In `main.cpp`: build the service after `OrderService` (`main.cpp:313`), connect
   `OrderService::executions_changed`, and fill `Env`. Add the CLI options `--trade-history` (start on the Trade history view) and
   `--demo-trade-history` (the synthetic source; refused without `--demo`). `fee_rate` reads the `Setting` keys
   `trade_history_fee_per_contract.<broker>` and `trade_history_fee_per_share.<broker>`; an absent or empty key means no rate.
3. Measure: a hidden `[perf][trades]` test with 50,000 synthetic fill rows measures the longest chunk under the store
   lock and the rebuild time. Record both in 0015, then decide whether the rebuild moves to a worker (~30 ms threshold).
4. Tests (`[trades][service]`):
   - "a new execution is read on the next turn while the page is shown"
   - "while no lease is held nothing is read; the first lease reads once" (0016)
   - "the service stays active while a chart holds a lease after the page is hidden" (0016)
   - "a burst of executions gives one read"
   - "a commission arriving later updates the trade's fees"
   - "Refresh reads everything again"
   - "the day rollover moves YTD and closes expired options" (test clock)
   - "the synthetic source writes nothing to the user store"
   - "changing a fee rate re-prices that broker's trades"
5. Documents: `RUNTIME_MODEL.md` §1 (the fee-rate `Setting` keys, read only by the trade history), §2, §3 and §5 (D11).
   `orm.json` F22 (the same keys). `CLAUDE.md` (module table, CLI options, test files).
   `requirements-traceability.md`.

Commit: `feat: the trade history service`. **Exit:** tests pass; the measurements are recorded.

### H4: View switch and page frame

Agent: ui-dev. Review: code-reviewer. This phase changes how the main window holds the dock workspace, so it ships alone.

1. The stack, the two actions, the shortcuts, and `--trade-history` at start-up, as in "The view switch".
2. The chart demand rule: `isVisibleTo` the workspace, and keep an unchanged subscription.
3. The `TradeHistoryPanel` frame: the filter bar layout, the scroll area, the splitter, `state()`/`restore()`, and
   a service lease held from show to hide (0016).
4. The ADS checks listed in "The view switch".
5. Tests (`tests/app/test_trades_ui.cpp`, `[trades][ui]`, offscreen):
   - "the Charts and Trade history switch shows one view at a time, from the toolbar, the View menu and the shortcuts"
   - "a chart keeps its live demand while the Trade history view is shown"
   - "a chart in a background tab still releases its live demand"
   - "switching views keeps the chart layout and doesn't reload a chart's series"
   - "the watchlist releases its demand while the Trade history view is shown and takes it back on return"
   - "the app starts on Charts, and on Trade history with --trade-history"
   - "the page holds a service lease only while its view is shown"
   - "the page's state survives a save and restore"
6. Owner check: switch back and forth while charts stream (IB or Alpaca). The charts should be current on return, and
   their alerts should have kept firing.

Commit: `feat: switch between the charts and the trade history`. **Exit:** tests pass; the owner has tried the switch.

### H5: Filters, KPI cards and day table

Agent: ui-dev.

1. The filter bar (D1, D2, the fixed year buttons), the five KPI cards, the day table with its collapsible header, the
   reading, empty and completeness states, `pnl_style`, and the tabular-digit font.
2. Settings → Trading: a "Fee estimates (trade history only; orders don't use them)" group with a per-contract and a
   per-share rate for each broker that doesn't report commissions (Alpaca today). An empty field means no rate. Closing
   Settings calls the service's `reload_settings()`.
3. Tests (`[trades][ui]`):
   - "the KPI cards show a selection's statistics" (seeded service; the exact strings, e.g. "+$852.45", "60.0% (3W / 2L)",
     "Profit factor 4.38", "-$151.95" max drawdown, "+$587.00" largest win)
   - "the account box lists each account with its PAPER or LIVE badge, and has no All entry"
   - "the year buttons read YTD, 2025, 2024 in 2026" (test clock)
   - "changing the timeframe, month, account, ticker or kind changes the cards"
   - "the month box starts on Whole year, and changing the timeframe sets it back"
   - "with the kind filter on Stocks the option figures say No option trades, and Trades and Fees follow the filter"
   - "the day table lists a day's trades under its title, with the open date of a trade opened on an earlier day"
   - "with no fills the page explains what it shows"
   - "the fee estimate fields save their rates, and the page re-prices Alpaca trades"
   - "the Fees column shows ≈ for an estimate, pending for a missing IB commission, and — with no rate"
4. Smoke: `--demo --demo-trade-history --trade-history --screenshot`, in the dark and light themes, sent to the owner.

Commit: `feat: the trade history page with its filters and statistics`. **Exit:** tests pass; the owner has reviewed the
screenshots.

### H6: P&L calendar

Agent: ui-dev.

1. `pnl_calendar`: model, delegate, header with Prev/Next, summary line; kept in step with the month box and the
   timeframe (D10); a click fills the day table; a weekly-total click lists the week.
2. Tests:
   - "the calendar has MON to FRI and WEEKLY TOTAL, and no weekend"
   - "October 2026 starts in Thursday's column and ends on Friday the 30th"
   - "a day cell shows its net and trade count, tinted by sign"
   - "the summary line counts green and red days and their ratio"
   - "with Whole year, Prev and Next move only the calendar; with a month chosen they change the month box"
   - "Prev and Next stop at January and at the timeframe's last month"
   - "clicking a day selects it and lists its trades"
   - "Thanksgiving shows as a holiday"

Commit: `feat: the trade history calendar`. **Exit:** tests pass; the owner has reviewed a screenshot.

### H7: Charts

Agent: ui-dev.

1. `pnl_charts`: the axis helper, the three widgets, hover tooltips, theme colours, and the right column. Each widget
   exposes its bar and point geometry for tests.
2. Tests:
   - "nice ticks cover the range and include zero" (0 to 42,850 → 0, 10K, 20K, 30K, 40K, 50K; −3,000 to 8,000)
   - "money axis labels are compact" (+$10K, -$2.5K, $0)
   - "the curve's points are the service's cumulative series"
   - "over a chosen month the curve starts at 0 and has day ticks"
   - "the ticker chart follows the ranking, and a loss's bar lies left of zero"
   - "each chart paints at several sizes and with no data" (`grab()` under offscreen)

Commit: `feat: the trade history charts`. **Exit:** tests pass; the owner has reviewed a screenshot.

### H8: Hardening, documents and the owner's check

Agents: qa (suites, `[perf]`, screenshot), with the dev agents fixing what qa finds; code-reviewer does a final pass.

1. CI green on Linux, macOS and Windows. The `[perf]` run with charts streaming and the Trade history view shown. The
   smoke screenshots.
2. Documents: `USER_JOURNEYS.md` (a "Review trade history" journey: switch to Trade history, choose a year and an
   account, click a day, read a trade, switch back to the charts), `RUNTIME_MODEL.md` status line, `orm.json`
   `checked_against_commit`, `requirements-traceability.md`, `STATUS.md` (H1 to H8 "Built"), and the test areas and CLI
   options in `CLAUDE.md`.
3. Owner check on paper: on IB paper, a few option round trips, including a partial fill, a fill that crosses zero and
   a 0DTE option left to expire. Compare each day's Net with the realised P&L TWS or the account summary shows, and the
   fees with the commission reports. If the owner trades index options, let an in-the-money SPXW expire and compare
   its estimate (D17) with the cash settlement. Repeat on Alpaca paper (A4's option orders are merged, #63).

**Exit:** the owner signs off.

## Risks

| Risk | Effect | Mitigation |
|---|---|---|
| The journal lacks fills | Statistics look complete but aren't | Empty-state text, a tooltip, the completeness check (D5) |
| Alpaca's two ids for one fill | The trade's P&L is counted twice | Duplicate guard and test (V7). Measure on paper (Alpaca plan, Still open 3) |
| IB time with no zone becomes the arrival time (`ib_account.cpp:411`) | A replayed fill lands on the wrong day | Check IB's format in the paper message check. Later: journal a marker on such fills |
| IB links a correction to the execution it corrects only within one session (`exec_latest_` in `IbAccount::on_execution`, in memory) | A correction that arrives in a later session, without its original in that session's replay, is journaled with no `corrects` link, and the page counts both fills | Found while building this plan; outside it. Later: link corrections by the execution id's prefix when the journal reads them |
| The expiry estimate (D3) | Wrong P&L for an option that was exercised or assigned | Marked "Expired (estimated)" or "Check" |
| The cash-settled estimate (D17) | An AM-settled option's value differs from its closing-price estimate; with no index close cached, an in-the-money option shows 0 | Marked "approximate: AM-settled" or "Check: settled in cash, value unknown"; the H8 check compares one with the settlement |
| Skipped instruments (D15) | A future or FX trade isn't in the totals | Counted in the completeness tooltip, and logged once |
| Paper and live mixed | Misleading totals | D2 |
| The read holds the store lock | An order's journal commit waits (`record_op`) | Chunked reads with a measured bound; trading-safety review in H1 |
| A large journal | Slow first open | Lazy load, chunks, worker rebuild, perf test |
| Unknown multiplier on an outside option | P&L off by the multiplier on adjusted options | Master lookup; flagged assumption; adjusted roots flagged |
| The mockup's numbers become test values | The tests encode wrong arithmetic | Hand-computed vectors only (appendix) |
| The view switch changes how the main window holds the dock workspace | Docking, floating or layout restore break | Its own phase (H4), with the ADS checks and tests |
| Estimated fees differ from what Alpaca charged | Net is slightly off | Shown with "≈" and marked estimated; the rate is the owner's |
| Charts stream while hidden by the switch | Their lines stay held while the P&L view is up | Charts only, as the owner asked; the other panels release theirs |

## Later (not in this plan)

- Backfill: Alpaca's FILL activities paged back to the account's start, and an IB statement import (public
  documentation only, under the clean-room rule). Needs a decision on where imported fills are stored.
- Carry IB's `realized_pnl` from the commission report onto `market::Execution` and into `raw_json`, as a per-trade
  cross-check.
- Exercise and assignment events; multi-leg trades.
- CSV export; per-trade notes and tags; R-multiples; MAE/MFE (needs intraday option history); open a chart or the
  Orders panel from a trade.

## Appendix: test vectors

Multiplier 100. Times are New York (EDT, UTC−4) on 2026-10-15 unless stated; November dates are EST (UTC−5).

**V1: long call, scaled in and out.** `SPY261016C00582000`, paper account A.
F1 BUY 5 @ 2.00 09:30 (comm 3.25); F2 BUY 5 @ 2.20 09:35 (3.25); F3 SELL 4 @ 3.00 09:50 (2.60); F4 SELL 6 @ 2.50 10:10 (3.90).
→ One trade: long, Qty 10, Entry 2.10, Exit 2.70, Gross +600.00 (FIFO matches: 4 × 1.00 + 1 × 0.50 + 5 × 0.30 = 6.00 × 100),
Fees 13.00, Net +587.00, Hold 40 m (FIFO-weighted, D9's alternative: 29.5 m), close date 2026-10-15, not 0DTE (expires
10-16), Side BUY CALL, Contract "SPY 582C 16 Oct 26". If the data stops after F3: an open trade with 6 open and a realised
FIFO gross of +400.00, counted in no statistic.

**V2: short put, 0DTE.** `QQQ261015P00495000`. F1 SELL 2 @ 1.50 10:18 (1.30); F2 BUY 2 @ 0.40 10:30 (1.30).
→ Short, Qty 2, Gross +220.00, Fees 2.60, Net +217.40, Hold 12 m, 0DTE, Side SELL PUT.

**V3: through zero.** `TSLA261016C00250000`. F1 BUY 3 @ 4.00 (1.95); F2 SELL 5 @ 4.50 (3.25); F3 BUY 2 @ 4.20 (1.30).
→ Trade 1: long 3, Gross +150.00, Fees 1.95 + 1.95 (3/5 of 3.25) = 3.90, Net +146.10.
→ Trade 2: short 2, Gross +60.00, Fees 1.30 (2/5 of 3.25) + 1.30 = 2.60, Net +57.40. The fees sum to 6.50.

**V4: correction.** E1 BUY 5 @ 2.00 (exec `0001.01`); E1′ BUY 5 @ 2.05 (exec `0001.02`, corrects `0001.01`); SELL 5 @ 2.50.
→ Gross +225.00 (not +250.00).

**V6: expired worthless.** `AAPL261016C00260000`. BUY 3 @ 0.50 on 2026-10-16 15:00 (1.95), no close.
→ Today 2026-10-19: closed at 0 on 2026-10-16, marked Expired, Gross −150.00, Net −151.95, Hold 60 m (to 16:00), 0DTE.
→ Today 2026-10-16 15:30: still open.
Early-close case: `AAPL261127C00260000` (Friday 27 Nov 2026 closes at 13:00), BUY 3 @ 0.50 on 2026-11-27 12:00 (1.95).
→ Today 2026-11-27 13:30: closed at 0 on 2026-11-27, Hold 60 m (to 13:00), Net −151.95. At 12:30 it is still open.

**V7: one fill under two ids.** `ext:alpaca:ord-1`: exec `stream-1` BUY 1 @ 1.00 `cum_qty` 1; exec `act-1` BUY 1 @ 1.00
`cum_qty` 1. → One fill.

**V8: one account at a time.** The V2 fills in paper account P and in live account L. → Account P: Net +217.40.
Account L: Net +217.40. No selection gives +434.80.

**V10: statistics.** Closed trades (Net, close date): +300.00 (10-14), −100.00 (10-14), +587.00 (10-15, V1),
+217.40 (10-15, V2), 0.00 (10-15, scratch), −151.95 (10-16, V6).
→ Net +852.45; Won +1,104.40 (3 W); Lost −251.95 (2 L); 1 scratch; win rate 60.0%; profit factor 4.38 (4.3834).
→ Days: 10-14 +200.00, 10-15 +804.40, 10-16 −151.95. Avg day +284.15; Med day +200.00; green 2, red 1, ratio 66.7%.
→ Avg win +368.13 (368.1333); Med win +300.00; Avg loss −125.98 (−125.975); Med loss −125.975.
→ Avg trade +142.08 (142.075); Med trade +108.70 (the mean of 0.00 and +217.40, the scratch included).
→ Cumulative: 200.00, 1,004.40, 852.45 (the last equals Net).
→ Max drawdown −151.95 (peak 10-15, trough 10-16); Largest win +587.00 (V1); Largest loss −151.95 (V6).
Month case: add a +50.00 trade closing 2026-09-30. With the month box on October 2026, every figure above is unchanged.
With Whole year: Net +902.45; cumulative 50.00, 250.00, 1,054.40, 902.45; max drawdown still −151.95.

**V11: estimated fees (D6).** The V2 fills at Alpaca, which doesn't report commissions. With a rate of 0.05 per
contract: Fees ≈0.20 (2 × 0.05 + 2 × 0.05), marked estimated, Net +219.80. With no rate: Fees "—", marked not
reported, Net +220.00. A stock round trip, BUY 100 @ 10.00 then SELL 100 @ 10.50 at 0.001 per share: Gross +50.00,
Fees ≈0.20, Net +49.80.

**V12: a fill on a non-trading day (D16).** `AAPL` (a US stock in the master): BUY 100 @ 200.00 on Friday 2026-10-16
15:00; SELL 100 @ 201.00 on Sunday 2026-10-18 21:00 (overnight session). → Close date Monday 2026-10-19, Gross +100.00,
Hold 2d 6h. The same SELL at 20:30 on Thursday 2026-11-26 (Thanksgiving) closes on Friday 2026-11-27; at 21:00 on
Tuesday 2026-10-20 it closes on 2026-10-20.

**V13: another instrument (D15).** The V2 fills, plus IB fills for `ESZ6` (not OCC, not in the master): BUY 1 @ 6,000.00
and SELL 1 @ 6,010.00. → V2's trade only; 2 fills skipped and counted.

**V14: cash-settled index option (D17).** `SPXW261016C05800000`, BUY 1 @ 4.00 on 2026-10-16 15:00 (1.00), no close.
Today 2026-10-19.
→ Index close 5,812.50 on 10-16: closed at 12.50 (intrinsic), Gross +850.00, Net +849.00, Hold 60 m, 0DTE, marked
"Expired (estimated)".
→ Index close 5,790.00: closed at 0 (out of the money), Gross −400.00, Net −401.00, no Check mark.
→ No index close cached: closed at 0, Net −401.00, marked "Check: settled in cash, value unknown".

**Calendar layouts.** October 2026: 1 Oct is a Thursday (row 0, THU); rows start 28 Sep, 5, 12, 19 and 26 Oct; 31 Oct is
a Saturday and has no cell. August 2026: 1 Aug is a Saturday, so row 0 starts on Monday 3 Aug, and there are 5 rows.
February 2027: 1 Feb is a Monday, so there are exactly 4 rows. November 2026: Thursday 26 Nov is Thanksgiving.
