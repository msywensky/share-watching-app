# 0022: A chart in the watchlist

Status: **accepted (owner, 2026-12-23).** The plan and its phases W0 to W3 are in
[`docs/watchlist-chart-plan.md`](../watchlist-chart-plan.md). Its decisions table gives each question with the option
the owner chose and the ones not chosen.

## Context

The owner asked for an optional chart inside the Watchlist panel, below the tickers, that can be resized within the
panel. Selecting a ticker shows that symbol in the chart. Trades and bracket orders are never shown on it, and there is
only one such chart.

Chart windows already show a symbol's history, live bars, indicators, the day's change and the Pre/Post tag. They also
carry the Trades layer (0016), order lines and brackets (0018), setups, drawings and triggers. Most of that must not
reach this chart.

## The request (owner, 2026-12-23)

- **Optional.** The chart is shown only when switched on.
- **In the watchlist, below the tickers,** in a splitter, so it can be resized within the panel.
- **Follows the selection.** Selecting a row shows its symbol.
- **Never shows trades or bracket orders.** No Trades layer, no order lines, no Bracket tool, ticket or card.
- **One chart.**

## How

- **A widget of its own, `ui::WatchlistChart`, over a plain `chart::ChartView`; not a `ChartWindow`.** It is not in the
  chart window list, has no link colour, and is never the last-focused chart.
- **Trades and bracket orders are left out by construction.** The widget drops the Trades layer from the setup it loads,
  never hands the view a trade or order overlay or the Bracket tool, and takes no trade history lease. A test pins it.
- **Its state is saved with the workspace** (`WatchlistPanel::state`, `orm.json` F24). The default setup (F26) is only
  read. No new `Setting` key, no schema change, and no change to the history, quote, indicator host, live, order or
  broker code.

## Answers (owner, 2026-12-23)

The owner chose otherwise than recommended on one:
- **D5, the default setup's indicators.** The recommendation was none (Chart and Volume only).
  - The chart takes the default setup's layers less its Trades, Trigger and Drawings layers. A symbol's own setup is
    never loaded. With no default setup, Chart and Volume only.
  - It brought two questions. **D5a:** the default setup's triggers are left out, so the chart fires no alerts.
    **D5b:** the indicators are read-only (no eye, gear or ×); the chart follows a new default setup at once.
  - So W1 shares the indicator code (`ui::ChartStudies`) as well as the data code, and W2 adds a read-only legend to
    `ChartView`.

The others follow the recommendations:
- **D1:** the chart window's data code is shared through `ui::ChartFeed` (W1, no visible change), not copied.
- **D2:** the chart shows the current row, by click or arrow keys, 250 ms after it stops changing. Double-click is
  unchanged.
- **D3:** an option row shows its underlying.
- **D4:** Settings → Charts' default timeframe, regular hours, an interval drop-down in the header, the chart type in the
  right-click menu; all saved with the workspace. The default setup's chart settings apply, except the chart type.
- **D6:** Chart priority for its live demand.
- **D7:** no demand whenever it is off screen (Chart off, Hide, the dock closed or in a background tab, the Trade history
  view) or the watchlist's Live is off. The series stays open while hidden; the missed bars are fetched when it is shown.
- **D8:** the chart keeps its height when the panel is resized, the table takes the change, and neither side collapses.
- **D9:** a Chart button on the watchlist's toolbar, off by default; the chart's right-click menu has no trading items.
