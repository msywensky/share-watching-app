# 0025: Chart and Analysis tabs in the watchlist

Status: **accepted; E1 to E6 answered, and the plan and mockup approved (owner, 2026-12-31).** WP1 (#137) and
WP2 (#139), WA1 (#140) and WA2 (#141) are merged, and WA3 is built. The plan and its phases WP1, WP2 and WA0 to WA8 are in
[`docs/watchlist-analysis-plan.md`](../watchlist-analysis-plan.md). The mockup is [`docs/mockups/new-ui.html`](../mockups/new-ui.html), "Watchlist Analysis tab". It amends [0022](0022-watchlist-chart.md).
Reviewed twice on 2026-12-31: [by another model](../watchlist-analysis-plan-review.md), and
[for performance and repeated code](../watchlist-analysis-perf-dry-review.md).

## Context

The watchlist has one optional chart below its table (0022). The owner wants that chart to be a tab, with a second tab for
analysis, and asked what spy-scalp-sniper's watchlist and other ideas could add to it (2026-12-31).

## The request (owner, 2026-12-31)

- The watchlist's chart becomes a tab, and a second tab is for analysis.
- A plan and a mockup, with the first version in detail, and options and gamma levels as later phases.
- **The Analysis tab must not slow down the trading flow.** The plan's "Trading comes first" turns this into limits and tests.

## Answers (owner, 2026-12-31)

All six follow the recommendation. The plan's decisions table has the options not chosen.
- **E1:** the Chart button is renamed **Details**.
- **E2:** the Analysis tab shows the position, working orders and record as text. The Chart tab still never does.
- **E3:** the opening range is 15 minutes.
- **E4:** the three nearest key levels each way at first, with "Show all".
- **E5:** the record covers the last 12 months.
- **E6:** trend arrows change when a bar closes.

## Taken in the plan

- **E7:** both tabs share one area, one splitter and one kept height. The Analysis tab scrolls.
- **E8:** the Chart tab is shown until Analysis is chosen. The tab and "Show all" are saved with the workspace.
- **E9:** only the tab on screen loads a new row or asks for live data.
- **E10:** no settings page in the first version.
- **E11:** colour means up or down only, and always comes with an arrow or a sign.
- **E12:** readings are worked out once a minute, not on every trade. The price and distances follow the live price.
- **E13:** a chart's history requests go before the tab's, and on IB a third of the allowance is kept for charts.
- **E14:** the record is refreshed two seconds after the last fill.
- **E15:** the kept height is the page's, and the tab bar is added to it.

## What it amends in 0022

- **D7:** a row change while the Chart tab is hidden closes its series. The new row opens when the tab is shown.
- **D9:** the Chart button is now Details and shows both tabs.
- **W3's 120 px minimum** is now 120 px plus the tab bar.
- **"Never shows trades or bracket orders"** holds for `WatchlistChart`, as before. The Analysis tab is another widget.

## How

- **Four sections:** Trend, Today, Key levels and You. They only read: no order buttons, no advice, no combined score.
- **The calculations are a new module, `swa_analysis`,** of pure functions tested against the built-in indicators. They run on
  the thread pool, one run at a time, from shared bars that aren't copied. WA1 is this module (`src/analysis/`): each reading is
  a value or the reason why there is none.
- **Three series per symbol: 5m, 1m and 1D.** 15m, 1H and 4H are derived from 5m, because opening 1H or 4H would load a year of
  1-minute bars. The 1m series opens after the 5m one, so the same days aren't requested twice. The 1D series is closed
  again once loaded, so it costs nothing on a live trade.
- **Only the tab on screen loads a new row or asks for live data.** This narrows 0022's D7.
- **The Chart tab is `WatchlistChart`,** unchanged: showing no row closes its series and keeps its setup. It still has no link to
  orders, the portfolio or the trade history.
- **Code both tabs or both charts need is moved, not copied:** `SymbolFeed` out of `ChartFeed`, the heading out of
  `WatchlistChart`, the account rule out of `ChartWindow`.
- **Its state is saved with the workspace** (`orm.json` F24): two new keys, no migration.

## Consequences

- **Two changes to existing code come first.** WP1 (merged, #137): `HistoryService` copied a chart's whole history on the GUI
  thread with every live trade, which slowed every chart. WP2 (merged, #139): closed series are let go, and charts' requests go first.
- The Analysis tab takes a trade history lease for a moment to read the record, which 0022 ruled out for the chart. The two are
  separate widgets.
- Gamma levels wait for a data check: IB's data lines can't cover a whole chain, and Alpaca's free plan hasn't been tried for it.
