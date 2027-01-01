# Plan: Chart and Analysis tabs in the watchlist

Status: **approved with its mockup (owner, 2026-12-31).** WP1 (#137), WP2 (#139), WA1 (#140) and WA2 (#141) are merged, and WA3 is built. The owner
answered E1 to E6 on 2026-12-31. Checked against `main` at `7986efc`. Phases are **WP1 and WP2** (existing code made ready), **WA0 to WA5** for the
first version and **WA6 to WA8** for later. Updated on 2026-12-31 from [another model's review](watchlist-analysis-plan-review.md) and from
[a performance and DRY review](watchlist-analysis-perf-dry-review.md), which has the measurements. Decisions go in
[`decisions/0025-watchlist-analysis-tab.md`](decisions/0025-watchlist-analysis-tab.md). The mockup is
[`mockups/new-ui.html`](mockups/new-ui.html), "Watchlist Analysis tab". It builds on
[`watchlist-chart-plan.md`](watchlist-chart-plan.md) (W0 to W3, built) and amends [0022](decisions/0022-watchlist-chart.md).

## What it is

The area below the watchlist's table gets two tabs. **Chart** is the watchlist chart as it is today. **Analysis** is new: a
short page of readings for the selected row's symbol, in four sections.

| Section | Answers |
|---|---|
| Trend | Which way is it going, and do the timeframes agree? |
| Today | How far has it moved, and is that a lot for this symbol? |
| Key levels | Which prices are near, and how far away? |
| You | What do I hold, what is working, and how have I done on it? |

It only reads. It has no order buttons, gives no buy or sell advice and shows no combined score.

**It must not slow down trading** (owner, 2026-12-31). "Trading comes first" below says what that means and how it is tested.

## The owner's request (2026-12-31)

Make the watchlist's chart a tab, with a second tab for analysis. Review the watchlist of spy-scalp-sniper for what to bring
over, and add other ideas. The owner then asked for this plan and a mockup: the first version in detail, options and gamma
levels as later phases.

## Decisions

### The owner's answers (2026-12-31)

All six follow the recommendation.

| ID | Question | Decided | Not chosen |
|---|---|---|---|
| E1 | The **Chart** button now shows or hides both tabs. What is it called? | **Details** | Keep "Chart"; no button, the tabs always shown |
| E2 | May the Analysis tab show your position, working orders and record? 0022 keeps trades and orders off the watchlist *chart*. | **Yes, as text on the Analysis tab only.** The Chart tab still never shows them. | Leave the section out |
| E3 | How long is the opening range? | **15 minutes** | 5 or 30 minutes; a setting |
| E4 | How many key levels at first? | **The three nearest above and below the price,** with "Show all" | Always all (up to 14) |
| E5 | What does your record cover? | **The last 12 months.** "Year to date" would be empty every January. | Year to date; everything |
| E6 | When do trend arrows change? | **When a bar closes,** so they don't flicker | Live, with the bar still forming |

### Taken here

| ID | Decision | Why |
|---|---|---|
| E7 | Both tabs share one area, one splitter and one kept height (0022 D8). The Analysis tab scrolls. | Switching tabs doesn't move the table. |
| E8 | The Chart tab is shown until Analysis is chosen. The tab and "Show all" are saved with the workspace. | Existing workspaces look as they do now. |
| E9 | Only the tab on screen loads a new row or asks for live data. | One symbol, one demand, whichever tab is shown. |
| E10 | No settings page. The lengths below are fixed in the first version. | They can become settings once the tab has been used. |
| E11 | Colour means up or down, and always comes with an arrow or a sign. | Readable without colour, and never taken for advice. |
| E12 | The readings are worked out once a minute, when a 1-minute bar closes, not on every trade. Only the price and the distances to it follow the live price. | Everything but the price comes from closed bars or moves slowly. |
| E13 | A chart always comes before the tab: its history requests go first, and on IB part of the request allowance is kept for charts. | Browsing the list must not make a chart you open to trade from wait. |
| E14 | The record is refreshed two seconds after the last fill, not with each fill. | A burst of fills is when the app must be quickest. |
| E15 | The kept height is the page's. The tab bar is added to it, so the chart keeps its size and the table loses the bar's height (about 24 px). The area's minimum is 120 px plus the bar. | The chart is not squeezed below the minimum of 0022's W3. |

### What it changes in 0022

| 0022 | Now |
|---|---|
| D7: the series stays open while the chart is hidden | Still so for the same row. When the row changes while the Chart tab is hidden, its old series is closed, and the new row opens when the tab is shown (E9). |
| D9: a Chart button | The same button, shows both tabs, named as in E1 |
| W3: the area is at least 120 px high | 120 px plus the tab bar (E15) |
| "Never shows trades or bracket orders" | Unchanged for the Chart tab, and still true by construction: `WatchlistChart` gains no link to orders, portfolio or trade history. The Analysis tab is a separate widget (E2). |

Everything else in 0022 stands, including the 250 ms row delay (D2) and an option row standing for its underlying (D3).

## What comes over from spy-scalp-sniper

Read on 2026-12-31 (`_watchlist_signals.py`, `_whip_zone.py`'s plan and the watchlist screens). The rules are written again
here; no code is copied.

| There | Here |
|---|---|
| Timeframe alignment, EMA 8 against 21 on 1m to 1D | Kept. Its score, "4/6", doesn't say which way; here it is "4 of 6 up". Its 4-hour bars are groups of four hourly bars counted from the oldest; here they are the app's own, which start at the open. |
| VWAP distance and z-score | Kept, corrected. It takes the last 390 regular one-minute bars, so for most of the day its "session" VWAP includes yesterday. Here it starts at today's open. |
| Daily and hourly trend, EMA 50 against 200 | Daily kept. Hourly uses EMA 20 against 50 (see "Trend"). |
| Momentum, up or down beyond a fixed 0.1% | Kept as a share of the symbol's ATR, with no label. |
| Velocity: recent bar range against usual | Kept as "pace". |
| Whip zone | Kept, as two key levels. |
| EMA cycle, 8 phases | Left out. It largely repeats alignment and VWAP. |
| "SHORT: High-conviction…" and similar | Left out. Nothing there shows the rules were tested. |
| Gamma walls, flip and regime | WA7, with a different method. |

## The readings

**Bars.** Regular-session bars unless a row says otherwise. Moving averages, ATR and pace use closed bars only (E6). Prices and
distances use the live price.

- **A bar is closed when its end is in the past** (`t_end <= now`). `kBarProvisional` doesn't mean "still forming":
  `HistoryService` sets it on every bar of the last 30 minutes and on every live bar. A derived bar is closed when its own end
  has passed, not when its last 5-minute bar has.
- **Bars are read through `BarSeries::count()` and `at()`,** which put the live bars after the history. `kBarMissing`
  placeholders are left out before any calculation.
- **5-minute bars are cut to the regular session before 15m, 1H and 4H are derived.** Extended hours start at 04:00, and 09:30
  isn't a whole number of hours after that, so hourly bars built from uncut bars would start at 09:00.
- **Today's daily bar** counts for the 52-week levels at once, and for the 1D arrow, the daily trend and ATR only once the
  session has closed.
- **Coarser bars are never passed off as finer ones.** When a provider has no 1-minute bars for a symbol, `HistoryService` uses
  5-minute, hourly or daily ones. `BarSeries::source` says which. A reading that needs finer bars says "Not available for this
  symbol".

**The session shown.** The trading day's, once its regular session has opened. Before the open, the Today rows say "After the
open", and the day before is "Previous". When the market is closed, the heading names the session ("Last session, Fri 4 Dec")
and the levels say "Session high" instead of "Today's high". The session's length is always its own, so an early close counts as
a full session of 210 minutes.

### Trend

| Reading | Rule |
|---|---|
| Six arrows: 1m, 5m, 15m, 1H, 4H, 1D | ▲ EMA 8 above EMA 21, ▼ below. "—" with fewer than 21 closed bars. |
| "5 of 6 up" | The larger count and its direction, out of the arrows that have one. A tie reads "3 up, 3 down". |
| Hourly | EMA 20 against EMA 50. Not 200: the 60 days loaded give about 290 hourly bars, and an EMA 200 that short still depends heavily on where it started, so it would disagree with a chart. |
| Daily | EMA 50 against EMA 200 |

### Today

| Reading | Rule |
|---|---|
| VWAP | Volume-weighted from the regular open. The 5-minute bars already carry their 1-minute prices and variance (`BarRec::vw`, `vvar`, [0023](decisions/0023-vwap-from-1-minute-bars.md)), so it is the chart's VWAP, forming bar included, as of the last minute. Distance in %, and in standard deviations by the built-in VWAP indicator's rule, so +1σ is on its first band. No σ while the deviation is 0. |
| VWAP's direction | The size of the σ distance now against 10 minutes ago: "moving away" when it grew by more than 0.25, "coming back" when it shrank by more than 0.25, "crossed" when the price is on the other side. Nothing in the first 10 minutes. |
| Last 70 min | The change over fourteen 5-minute bars, in % and as a share of the daily ATR. In the first 70 minutes it is "Since the open", so it never includes the overnight gap. In the first 5 minutes, before a bar has closed: "After the first 5 minutes", as for Pace and Volume. |
| Pace | Average range of the last five 5-minute bars against the last twenty: fast from 1.5×, slow to 0.7×, else normal. Its own row, in the narrow layout too. |
| Day's range | True range, which counts a gap from the previous close, as a share of ATR 14 (Wilder, daily bars before the session; 14 are enough, as for the built-in `swa.atr`). |
| Volume | Volume to the last closed 5-minute bar, against the average to the same time after the open over the last 20 sessions. A session that closed before that time or has missing bars is skipped, and the next older one is used. After an early close, its 210 minutes are compared with the first 210 of the others. |

### Key levels

Sorted by price, with the current price among them. Distance is the level less the price, in points and %, with no sign when it
is 0. Levels that show as the same price share a row.

| Level | From |
|---|---|
| Today's open, high and low | The session's regular bars |
| Previous high, low and close | The trading day before the session |
| Pre-market high and low | The session's bars before the open |
| Opening range high and low | The first 15 minutes (E3), shown once they are over |
| VWAP | As above |
| Whip zone top and bottom | The highest and lowest of five values at the previous day's close, from regular 2-minute bars: SMA 20, SMA 200, the close, and the high and low of the last 60 minutes before that session's own close. A session has only 195 such bars, so SMA 200 runs on from the sessions before it. |
| 52-week high and low | Daily bars, and the session so far |

### You (E2)

- **Account:** the one chosen in the charts' Trades layer (`chart_trades_account`) when it is listed. Otherwise
  `trades::default_account`'s rule over the connected accounts, then over those in the journal. The trade history alone isn't
  enough: it only knows accounts with fills, so a new account's position would be missing or another account's shown. Named with
  its PAPER or LIVE badge.
- **What belongs to the symbol:** the stock, and options whose underlying it is by the shared rule
  (`InstrumentMaster::underlying_of_root`), never by the start of a symbol.
- **Position:** the stock first, then its options by expiry, strike and right; up to five rows, then "and 2 more". Quantity,
  average cost and unrealised P&L. The figures are `BrokerPortfolioService`'s own. The tab doesn't switch on live marks for
  the whole portfolio, which would take data lines.
- **Working orders:** the newest three, then "and 2 more", from `OrderService::orders()`: those the Orders panel counts as
  working, and those whose state is unknown and unresolved, marked "unknown". A bracket is one line: its entry, or its exits
  once the entry has filled.
- **Last 12 months (E5):** closed trades, share won, net, average win and average loss, from the trade history's own
  `select` and `summarise` over `trades().closed`. From one year ago plus a day to today, both included, by the exchange's date.
- **No broker connected:** Position and Working orders say so. The record comes from the journal and still shows.
- Nothing here can be clicked to trade.

### When a reading can't be shown

| Case | Shown |
|---|---|
| Still loading | "·" for that row; the others appear as their data arrives |
| Too little history | What it needs and has: "Needs 20 sessions, has 3" |
| No volume (an index) | "No volume for this symbol" |
| A failed request | The chart's own message for it, and the readings that the bars already stored allow |
| Live off, or switched off in Live symbols | The readings, with "Live off" and the time of the last price |
| Missing bars in the session: `kBarMissing` placeholders for 15 minutes or more in a row. A shorter gap is a quiet market. | VWAP, volume and the session's levels say "Incomplete data" |
| An option whose underlying isn't known | The chart's hint for the same case |

**A number is never shown as current when it isn't.** The Today heading always has the time of the last calculation or the
session's date, in every state.

## Trading comes first

What it means here: with the tab open, an order, a cancel, a fill, a quote or a chart takes no longer than with the Chart tab.
"Measured" is from the [performance and DRY review](watchlist-analysis-perf-dry-review.md), on the owner's PC.

| Where the tab could get in the way | Limit | Measured or known today | How it is kept |
|---|---|---|---|
| Every trade of the selected symbol, on the GUI thread | At most 10 µs added per trade, 400 minutes into the session | More than **500 µs** before WP1 (merged, #137); 8 µs with WP1 and the daily series closed | WP1; two live series, not three |
| Working out the readings | Never on the GUI thread; one run at a time; one a minute | About 5 ms on a worker | E12 |
| Showing them | 2 ms per calculation, 0.2 ms per price change, at most four a second | Not built | Texts are set only when they change |
| Sending, changing and cancelling an order | No work at all in the call | `order_changed` and `orders_changed` run their listeners inside the order's own call | The tab's slots only start a timer |
| A fill | No work until 2 s after the last one | The trade history's rebuild is 7 to 11 ms per fill below 5,000 rows (0021, DE8) | E14 |
| Opening a chart, on IB | Never waits for the tab's requests | All history requests, and each start of a live minute stream, share 60 per 10 minutes, first come first served | WP2 (E13) |
| Data lines | None beyond the Chart tab's | One demand | E9 |
| Memory | Bounded, however many symbols are visited | About 3 MB a symbol, never let go | WP2 |
| The tab hidden, or Details off | Nothing: no series, timer, demand, lease or calculation | | E9 |

- **The order journal isn't touched.** It is in another database, with its own lock and writer. The tab's loads lock only the
  market store, for up to about 20 ms a read and 30 ms a first write, as any chart's do.
- **If a limit can't be met, the phase stops** and comes back to the owner with the numbers.

## How it is built

### The calculations: a new module, `swa_analysis`

- Pure functions with no widgets, network or store: bars, session times and a price in, a `Readings` value out. Each reading is
  either a value or a reason why not.
- L5, linking `swa_history` only (for `aggregate_intraday`, `filter_session` and the bar types). `swa_ui` links it.
- It doesn't use the indicator plugins. They compile and attach per chart, and most of these readings aren't plots. Where a
  reading has a built-in twin (EMA, ATR, VWAP and its bands), a test compares the two.
- **It runs on the thread pool, below the priority of loads and parsing.** The GUI thread takes the inputs: the shared
  `BarSeriesPtr`s (no copy of the bars), the `SessionCalendar`s, the time and a request number. The worker gets no pointer to a
  service, a calendar or a widget. It reads the bars through `const`, or Qt copies them.
- **One run at a time.** It starts when a series has loaded or been revised, and when a minute has closed (E12). What arrives
  during a run sets a flag, and one more run follows. `series_live` comes with every trade and only sets the flag.
- **The result** comes back by a queued call through a `QPointer`, and is dropped when its request number is old.
- The price and the distances refresh on the GUI thread, at most four times a second.

### The data: three series, and no more requests than a chart

| Series | For |
|---|---|
| 5m, extended hours, live | 5m, 15m, 1H and 4H arrows, hourly trend, VWAP, last 70 min, pace, volume, pre-market and opening range |
| 1m, extended hours, live | 1m arrow, whip zone |
| 1D, loaded and then closed | 1D arrow, daily trend, ATR, previous day, 52-week levels |

- **1H and 4H are never opened as series.** `HistoryService` builds them from a year of 1-minute bars (`choose_source`,
  `default_lookback_days`), and on IB one request covers at most 30 days. They are derived from the 5m series instead.
- **5m and 1m share stored 1-minute bars.** The 1m series opens after the 5m one has loaded, so it finds its bars in the store.
  Opened together, both would ask for the same missing days. "Loaded" is a snapshot with nothing pending, and it is checked when
  the series is opened too: a series a chart already holds open sends no signal. While the 5m series has a failed request, the
  1m one stays closed.
- **The 1D series is closed once loaded,** and its bars kept. Left open, `HistoryService` adds up all of the day's minutes
  again on every trade, for a bar the tab doesn't use. Today's part comes from the 5m bars. It is opened again on a new day.
- So a new symbol costs what the default 5-minute watchlist chart costs, plus daily bars: on IB two requests for 1-minute bars
  and one for daily ones. A symbol seen before costs only its missing days.
- On IB a symbol's very first load also asks for the date its history starts, once ever.
- **Its requests wait behind the charts'** (E13, WP2). On IB about 10 new symbols in 10 minutes use up the tab's share, and
  later ones show "·" until there is room.
- **The live minutes wait 5 seconds.** On IB, starting a symbol's stream of finished minute bars counts toward the same 60
  requests, for a symbol seen before too. The tab asks for it once its row has been shown for 5 seconds, so arrowing past costs
  nothing. Until then the minutes are built from trades.
- **Live:** one demand, the chart's (Chart priority, same channels but for that wait), only while the tab is on screen and the
  watchlist's Live is on. It takes no data line that the Chart tab wouldn't.

### The widgets

- `ui::WatchlistDetails` holds a tab bar and the two pages. It takes `WatchlistChart`'s place in the splitter.
  `WatchlistPanel::chart()` still answers with the chart.
- `ui::WatchlistChart` gets no new method. `show_row({}, {})` already closes its series and studies and keeps its setup.
  `set_on(false)` and `set_on(true)` won't do for a row change behind the other tab: switching on reads the default setup from
  the database, which 0022 rules out on a row change.
- `ui::WatchlistAnalysis` is the new page: the four sections and its series.
- **The trade history lease** is taken to read the record and given back: when the tab is shown, when the row or account
  changes, and 2 s after the last fill (E14). Held all the time, it would rebuild the history with every fill.
- `WatchlistPanel` keeps the row delay, the kept height and the button. It passes the row to `WatchlistDetails`, which loads it
  in the tab on screen (E9).
- Numbers go through `swa::fmt`.

### One copy of each rule

| Rule | Today | Here |
|---|---|---|
| A symbol's live demand, "muted", feed state, badges and quote hold | `ChartFeed`, which needs a `ChartView` | The part without a view becomes `ui::SymbolFeed`. `ChartFeed` is built on it, and the Analysis page uses it (WA2) |
| The heading: symbol, shortened name, "underlying of …", why it is empty | Inside `WatchlistChart` | A small `SymbolHeader` widget for both tabs (WA2) |
| Which account | `ChartWindow::trades_account()` | One function for the account list and the default, used by both (WA4) |
| Which options belong to a stock | `WatchlistPanel::chart_target`, `InstrumentMaster::underlying_of_root` | Called, not written again |
| Bars: cut to a session, aggregate, trading time between | `history::filter_session`, `aggregate_intraday`, `trading_time_between` | Called |
| VWAP and its deviation | The VWAP script, over `BarRec::vw` and `vvar` | `history::PriceMoments`, the sum `HistoryService` already used for its bars, now shared; held to the script (which can't be linked) by a test |
| EMA, SMA, ATR | `trading::ta`, which needs a study's runtime; ATR also in `history::atr_of` | Short EMA and SMA functions; `history::atr_of` is called. A test holds the EMA and the ATR to the built-in indicators |
| Statistics, P&L, badges, numbers | `trades::select` and `summarise`, `PositionRow::unrealised()`, `ui::paper_badge`, `swa::fmt` | Called |

### What is saved

Two new keys in the workspace's `chart` object (`orm.json` F24): `tab` (`chart` or `analysis`) and `levels_all`. `on` now means
the area is shown. An older build ignores the new keys and shows the chart. No new table, migration or `Setting` key.

### What doesn't change

`QuoteService`, the hub, the live coordinator, the order path and the stores' schema. `HistoryService` and the request queue
change only as WP1 and WP2 say. If a phase turns out to need more, it stops and comes back for review.

## Phases

One PR each. Each leaves `main` working and passes `ctest -LE perf`. `code-reviewer` reviews every phase.

| Phase | What | Area |
|---|---|---|
| WA0 | This plan, 0025, the mockup | documents |
| WP1 | A live trade no longer copies a chart's whole history (**merged, #137**) | `swa_history` |
| WP2 | Closed series are let go; charts' requests go first (**merged, #139**) | `swa_history`, `swa_market`, `swa_ib` |
| WA1 | The calculations (**merged, #140**) | `swa_analysis`, tests |
| WA2 | The two tabs, with an empty Analysis page (**merged, #141**) | `swa_ui` |
| WA3 | Trend, Today and Key levels (**built**) | `swa_ui` |
| WA4 | You | `swa_ui` |
| WA5 | Hardening, documents, the owner's check | tests, documents |
| WA6 | Options: expected move, implied volatility | later |
| WA7 | Gamma levels | later |
| WA8 | Analysis columns in the table | later |

### WA0. Documents

- **Exit:** the owner's answers to E1 to E6 are in 0025 and here (done 2026-12-31), and the owner has approved this plan and the
  mockup.

### WP1. No copy of the history on every trade

**Merged on 2026-12-31 (#137).** A fault in the app, found while measuring for this plan. It helps every chart, so it went
first, on its own.

- `HistoryService::on_live_bar` looked at the last history bar through `s->bars.back()`. On a shared, non-`const` `QVector` that
  call copies the whole vector, on the GUI thread, for each open series and each trade. It now reads with `constLast()`.
- **Tests:** after a live trade the new snapshot's `bars` still share the old one's memory (`constData()` is the same), and
  placeholders are still replaced by live bars. A `[.bench]` test prints the time per trade for a chart's series and the tab's.
- **Exit:** suite green; the times before and after are written here (done). With 30 days of synthetic all-day bars, Release, MSVC,
  one live trade took about 1,000 µs on a 1m chart (43,200 bars) and 40 to 90 µs on a 5m chart (8,640 bars). Both now take about
  2 µs. Not yet checked against a live feed.

### WP2. Closed series and request order

**Merged on 2026-12-31 (#139).**

- **Let go of closed series.** `HistoryService` keeps the 24 closed most recently and drops the older ones. Their bars stay in
  the store. Before, it kept every series opened since the app started. A chart that had scrolled back past its first range
  starts from that range again when its series was dropped.
- **A priority for a load.** `HistoryService::open` takes one; charts keep today's (`Interactive`), and the tab uses
  `PanelRefresh`. When a chart opens a series the tab is already loading, the waiting requests for that symbol move up
  (`IHistoryProvider::raise_priority`). Only IB does this: Alpaca's queue empties within seconds. A request the chart shares
  with the tab, such as the date a symbol's history starts, moves up too. Later loads of a series that only the tab has open
  keep the tab's priority.
- **A share of IB's allowance for charts.** `IbPacer` sends requests of `PanelRefresh` priority and lower only while fewer
  than 40 of the 60 in 10 minutes are used. Of today's requests that holds back only the daily split check. Alpaca's queue
  already keeps a fifth of its burst for charts.
- **Tests:** the 25th closed series drops the oldest, never one that is open or loading; one opened again shows the same bars
  with no request; with the tab's share used up, a chart's request still goes at once; a queued request moves up when a chart
  needs it; a chart's own requests are sent as before.
- **Exit:** suite green. `RUNTIME_MODEL.md` updated.
- **Found in review, and fixed:** a held background request could set the queue's timer for up to 10 minutes. The rest of a
  chart's requests, waiting only for IB's 2-second limit per symbol, could then wait that long too.

### WA1. The calculations

- `src/analysis/analysis.{hpp,cpp}`: the readings above, over synthetic bars.
- **Tests** (`test_analysis.cpp`, `[analysis]`):
  - each reading against values worked out by hand, and its "too little data" case;
  - EMA, ATR, VWAP and its bands equal the built-in indicators' on the same bars;
  - derived 15m, 1H and 4H bars equal `HistoryService`'s;
  - VWAP at 10:00 uses no bar from the day before;
  - a half day (volume, whip zone), a holiday, the change to and from summer time, a gap at the open, no volume;
  - a placeholder says "Incomplete data", and a quiet stock with single minutes missing doesn't;
  - live bars after the history, one that replaces the last history bar, and closed bars marked provisional are all used;
  - no arrow changes while a bar is forming, nor does today's daily bar move the daily readings before the close;
  - extended-hours 5-minute bars give hourly bars that start at 09:30;
  - 1-minute bars unavailable: no 1m arrow and no whip zone from coarser bars;
  - before the open, in the first 5, 10, 15 and 70 minutes, after the close, on a weekend;
  - a flat price (deviation 0) and a price that crosses VWAP;
  - the calculation leaves the input bars' memory shared (no copy).
- **Exit:** suite green. The time for one symbol's full calculation is measured and written here.

**Built on 2026-12-31.** One symbol's calculation takes about 3.5 ms (4.5 ms at the 95th percentile): 60 days of 5-minute bars,
30 days of 1-minute bars, extended hours, and ten years of daily ones (Release, MSVC, one thread, `[analysis][.bench]`). What the
rules above left open:

- **"10 minutes ago"** is taken from the 1-minute bars. Until those are there, it is the last 5-minute bar closed by then.
- **A daily bar that isn't final yet is made from the regular 5-minute bars instead,** and so is a day the daily series doesn't
  have yet. The series may have been loaded while that session was open and hold only part of it, and a chart that keeps it open
  adds the after-hours trades. When the 5-minute bars can't give one of the last two sessions, the readings that need it say
  "Incomplete data".
- **The day before must be that very day,** never an older one under the same name.
- **"Before the open" starts with the pre-market.** At night the last session is still the one shown.
- **52-week levels** need a year of daily bars. A newer listing says so.
- **Missing bars after the first 15 minutes** leave the opening range as it is: its own bars are all there. The pre-market high
  and low never say "Incomplete data": quiet stretches are usual there.
- **The 15 minutes hold for 5-minute sources too.** `HistoryService` marks a single quiet 5-minute slot there, which is ignored.
- **A session without a trade yet** says "No trades" in every Today row, Pace and Volume included.
- The labels, the "of 6 up" text and the reasons' wording come with WA3. The module gives values and reasons only.

**Found in review:**

- **Fixed here:** quiet nights no longer make the whip zone incomplete, and a part of yesterday's daily bar is no longer taken
  for the whole day.
- **An older fault, fixed on its own (#141):** a daily bar first fetched while its session was open wasn't fetched again, so
  ordinary 1D charts kept the part-day bar. `HistoryService` marks the time up to 30 minutes before the fetch as final, and the
  next request then started after the bar's own time. Alpaca was affected too. Still to check against IB and Alpaca.
- **For WA3:** a closed series that is opened again first answers with its old snapshot, which has nothing pending although a
  load has just been scheduled. "Loaded" must wait for that load.

### WA2. The two tabs

- First, with nothing changed on screen: `SymbolFeed` out of `ChartFeed`, and `SymbolHeader` out of `WatchlistChart`. The
  `[chart_feed]` and `[watchlist][chart]` tests pass untouched.
- `WatchlistDetails`, the button's new name, `tab` in the workspace, and the deferred row (E9). The Analysis page shows only its
  header. Until WA3 the app shows neither the tab nor the tab bar. The tests and `--watchlist-analysis` switch them on.
- `--watchlist-analysis` opens the area on the Analysis tab, for screenshots. `--watchlist-chart` keeps working.
- `orm.json` F24 and `RUNTIME_MODEL.md` in the same change.
- **Tests:** the existing `[watchlist][chart]` tests pass with no change beyond the button's name. A row change opens only the
  visible tab's series. Demand moves with the tab, and there is never more than one. Chart, Analysis, another row, Chart: the
  old series is closed, the new one opens only at the end, and `setup_reads()` hasn't moved. The heights follow E15, in a
  small window too. An old workspace opens as before. Hide, a closed dock and the Trade history view release the demand from
  either tab.
- **Exit:** suite green; the default demo picture differs from `main`'s only by the button's name.

**As built (2026-12-31):**

- **The Analysis tab can hold a symbol before the chart is ever used.** Opened on that tab, the chart reads no setup and opens
  no series until its own tab is shown.
- **The heading** also has the latest price and the feed's state ("Live", "Market closed", "Live off"), as in the mockup. The
  company name is dropped first when narrow, then the state is shortened.
- **Leaving the Analysis tab empties it,** so the hidden page holds no quote or live demand and runs no timer.
- **A workspace saved on the Analysis tab** opens on the chart while the app doesn't show the tab (until WA3).
- **The Analysis tab's demand** has the chart's channels while the chart keeps an intraday series of the same symbol, finished
  minute bars included. Found by the code review: without them each change of tab restarted IB's minute stream, one of the 60
  paced requests, and the chart missed the finished bars in between. For any other symbol they come with the series and their
  5-second wait (WA3), which must keep this rule.
- **Changing tab right after choosing a row** loads that row at once, not the one before it first.
- `ElidedLabel` moved out of the order ticket, unchanged, for the state's text.

### WA3. Trend, Today and Key levels

- The page as in the mockup, dark and light, wide and narrow, with its loading, closed and missing-data states. Needs WP1 and
  WP2.
- `levels_all` in the workspace, with `orm.json` F24.
- **Tests:** the request count for a new symbol is at most the 5-minute chart's plus the daily bars'. The 1m series opens when a
  chart already holds the 5m one, and isn't opened after a failed 5m request. A late result for the previous symbol is dropped,
  and closing the panel during a run is safe. A thousand trades in a minute start no calculation; the minute's end starts one.
  A row left within 5 seconds never asks for finished minute bars. Hidden, the tab holds no series, timer or demand. An option
  row shows its underlying. "Show all" is saved. The text changes for each case in "When a reading can't be shown".
- **Exit:** suite green; demo pictures match the mockup; the limits in "Trading comes first" are measured and written here;
  the tab is offered in the app.

**As built (2026-12-31):**

| Limit ("Trading comes first") | Measured |
|---|---|
| At most 10 µs more per trade than with the Chart tab, 400 minutes into the session | **5 to 6 µs** more: about 11 µs against 5 µs, painting included (3.7 µs with Details off) |
| 2 ms to show a calculation | 0.06 ms for the texts, and 1.2 ms to paint the whole page (slowest 5%: 1.7 ms) |
| 0.2 ms for a price change, at most four a second | 0.05 ms |

On the owner's PC, with `swa_tests "[.analysis-measure]"`, which prints them again.

- **Three small additions to `HistoryService`,** beyond WP1 and WP2. `loading(key)` and `load_error(key)` say whether a load is
  still running and how it ended, because a reopened series first answers with its old bars. `instrument_reloaded(id)` says that a split cleared a symbol's bars, because
  the daily bars the tab keeps would otherwise still have the old prices. Neither changes what it loads or when.
- **The readings are for the time their bars reach, not the clock's** (found by the code review). With Live off, the symbol
  switched off in Live symbols, delayed data or a lost stream, the time in the heading stands still, and nothing is worked out
  again. After a failed request it is the end of the last stored bar. Otherwise volume up to 13:05 would be compared with the
  usual volume up to 15:00. Readings left from another day say that day, never "Today".
- **Failed requests are made again after 5 minutes.** Until then the rows that need them say "—", with the chart's message above
  them. "·" always means that something is still on its way. The daily series is closed after a failure too.
- **With the 5-minute and 1-minute series open, `HistoryService` asks twice for minutes it fetches again** (after a lost stream,
  at the session's end), once for each. The Chart tab causes one such request. They wait behind the charts' requests.
- **Levels that can't be shown** are named with the reason in a dimmed line under the list. Levels that are only waiting for
  their time, and a pre-market without trades, are left out without a word.
- **When the market is closed** VWAP has no direction ("moving away").
- **A link colour for the dark theme:** "Show all" was dark blue on black. The palette now has a link colour,
  which Quick Trade's link uses too.
- The narrow forms start below about 48 average characters, near 290 px with the default font.

### WA4. You

- The section as above, with the account rule shared with `ChartWindow`. `MainWindow` passes `trades_account_chosen` on to the
  watchlist as well as to the charts.
- **Tests:**
  - the figures equal the Portfolio panel's, the Orders panel's and the Trade history page's for the same account and symbol;
  - a connected account with a position, a working order and no fills shows both, and "No closed trades";
  - a fill, a cancel and an account chosen in a chart's Trades menu show up; with no broker, the record still does;
  - options with only a root (SPXW, AAPL1) are found, and another stock that starts with the same letters isn't;
  - a bracket is one line; an unknown order is shown as unknown;
  - **placing, changing and cancelling an order runs no work of the tab's inside the call.** Twenty fills in a second cause one
    refresh, two seconds after the last, and the lease is given back;
  - the Chart tab's test for "no trades or orders" passes unchanged.
- **Exit:** suite green. `trading-safety-reviewer` checks one thing: that the section only reads and adds nothing to the order's
  own call. The refresh of the record is measured with 5,000 and 50,000 fills; over 5 ms, it moves to a worker.

### WA5. Hardening, documents and the owner's check

- Arrow through a 200-row list with the tab open. Run the `[perf]` load with it open, against the same run with the Chart tab:
  - no key press slower;
  - trades arrive as fast (p50 and p99), and none are lost;
  - an order placed on the demo broker during the load reaches the router, and its fill the Orders panel, as fast. Medians of
    several runs, tab against chart in the same run, because one machine's times vary.
- `USER_JOURNEYS.md`, `GLOSSARY.md`, `RUNTIME_MODEL.md` (its rows land with WA2 to WA4), `requirements-traceability.md`.
- **Owner, on IB in market hours,** for SPY and one other stock:
  - VWAP and its bands, EMAs and ATR match a chart window's;
  - previous high, low and close, and pre-market high and low, match TWS;
  - the volume figure looks right soon after the open and near the close;
  - arrowing through 25 symbols not seen before leaves no IB pacing error in `bin/logs/swa.log`, and a chart opened right after
    loads at once;
  - placing and cancelling a paper order feels the same with the tab open and closed.

## Later phases

Outlines only. Each gets its own detail and the owner's go-ahead before it starts.

### WA6. Options

- **Expected move:** the price of the at-the-money call plus put for the nearest expiry, in points and %, with both prices added
  to the key levels. It takes two data lines on IB, so it would use snapshots, not streams. Mid prices only, never a last trade,
  and hidden when a bid or an ask is missing. On an expiry day the nearest expiry has little time left, so the next one is used.
- **Implied volatility** now, its place in the past year's range, and the stock's actual volatility over 20 days.
- **Data:** IB offers daily implied volatility history for stocks, ETFs and indexes
  ([its documentation](https://www.interactivebrokers.com/docs/tws-api/doc/market-data-historical/historical-bar-what-to-show/option-implied-volatility)).
  The app doesn't request it yet. That means work in `swa_ib`, `HistoryService` and perhaps the store. For Alpaca no such
  history was found, so on Alpaca the past-year row would be missing.

### WA7. Gamma levels

- Call wall, put wall, the price where total gamma changes sign, and which side of it the price is on.
- **A check comes first,** because the data is the risk:
  - IB sends open interest per streamed contract, one data line each. SPY within 10% of its price, over a week of expiries, is
    more than a thousand contracts against a limit of about 100 lines.
  - Alpaca's contract list has open interest, and the app already reads and stores it. Alpaca's free plan includes its
    "indicative" option prices ([its plans](https://docs.alpaca.markets/us/docs/about-market-data-api)). To check with the
    owner's keys: that this is enough for volatility, how many requests one symbol takes (its chain request covers a whole
    underlying, in pages), and how long.
- **Method, unlike spy-scalp-sniper's:**
  - the flip is found by recalculating every contract's gamma across a range of prices. There, gamma at today's price is added
    up strike by strike, which gives a different level;
  - a contract with no volatility is left out and counted. There it is assumed to be 18%;
  - it is always labelled an estimate, with the open interest's date. It assumes dealers hold the calls long and the puts
    short, which nobody outside can verify, and open interest changes once a day.

### WA8. Columns

- Alignment, VWAP distance and relative volume as optional watchlist columns, to sort and compare symbols.
- Every row then needs history and a calculation, so it needs its own request budget, above all on IB.

### Not planned

- **News and earnings dates:** the app has no source for them.
- **Marking a level on the chart by clicking it:** a good next step once the tab has been used.
- **Alerts on readings:** alerts stay with chart windows (0022 D5a).

## Risks

| Risk | What limits it |
|---|---|
| A reading differs from the chart beside it | The same bars and rules, and tests against the built-in indicators |
| The tab slows an order, a fill or a chart | "Trading comes first": a limit for each, WP1 and WP2 before the tab is offered, and tests in WA3 to WA5 |
| Browsing the list uses up IB's request allowance | Three requests a symbol, the 250 ms delay, the 1m-after-5m order, a share kept for charts (WP2), and WA3's request-count test |
| Live 1-minute volume is lower than the final history's, so relative volume reads low until bars are corrected | Compared only at closed 5-minute bars; the owner's check in WA5 |
| The readings are taken for advice | No score, no advice, colour only for direction |
| The panel gets crowded | Three nearest levels first, scrolling, and the narrow layout in the mockup |
