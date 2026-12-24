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
- **D1:** the chart window's data code is shared through `ui::ChartFeed` (W1, no visible change), not copied. This is
  the "separate decision" that 0021 ("Not in this plan") leaves for splitting `chart_window.cpp`, taken for the data and
  indicator code only; the rest of the file stays.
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

## With the DRY and efficiency plan (0021)

Reviewed against [`dry-efficiency-plan.md`](../dry-efficiency-plan.md) on 2026-12-23. No decision of either plan changes.
- **Order:** W1 before DE1, DE2 and DE8 (all in `chart_window.cpp`), never alongside them; DE5 before W2 (the watchlist's
  constructor); W2 after DE1 if it can wait. DE3, DE4, DE6 and DE7 can run alongside W1.
  As it went: DE1 and DE2 were finished first and the owner merged them before W1 (2026-12-23); W1 was rebased onto
  them, with its screenshots taken against that `main`. DE8 waited for W1, then also for W2: it was built on `main` with
  W2 merged (#117, 2026-12-23). DE9 shares no code file with W3 (both add rows to `STATUS.md` and `requirements-traceability.md`), so they can run
  in either order.
- **W2 takes three of 0021's points:** the default setup is kept in memory, never read on a row change (finding 11); the
  saved row is found by its symbol, not `WatchItem::instrument` (finding 12, DE6 and DE7); new number text goes through
  `swa::fmt` (finding 4, DE1).
- **Nothing for 0021 to absorb:** the watchlist chart adds no `Setting` key, no table layout, no migration and no trade
  history lease.

## As built in W2 (2026-12-23)

Details the plan left open, settled while building W2:
- **The in-chart header line.** The slim header above the chart names the symbol and the interval, so the chart's own first
  line starts with the values (the day's change, O H L C V) and repeats neither. `ChartView::set_header` with an empty
  title draws no "title · interval" head. A chart window passes a title once it has a symbol, so its header is
  unchanged; one that hasn't opened a symbol yet used to draw a bare "  ·  5m" and now draws nothing.
- **The kept height (D8).** The chart keeps its height while the panel has room. When the layout gives the panel less
  (a restored dock layout, another panel opened beside it), the chart has what is left above the table's minimum,
  never under 120 px. Once the room is back, it returns to its kept height. Only a drag of the handle changes that
  height. The first height (40%) is taken once the panel is shown and its dock layout has settled. Before the first
  show the splitter has Qt's default size, so a chart switched on before the window shows (`--watchlist-chart`, a
  workspace restored at start) waits for the show.
- **The legend's hit areas (D5b).** A read-only legend has empty button rectangles, and `legend_at` never pads an empty
  one into a hit. Without that check, a 4 px box at the view's corner would have answered as the eye.
- **Hide.** Hide hides the splitter, so the table and the chart go together, and the button reads Show.
- **The view's minimum.** A chart window's view is at least 320 × 220 px. The watchlist's chart sets its own view's minimum
  to 120 × 60 px, so the 120 px chart (D8) fits with its header and a narrow side column doesn't widen. The panes share
  the height as usual. In the default layout (Watchlist, Portfolio, Trigger events and Live symbols stacked in one
  column) 40% of the watchlist is under 120 px, so a first chart starts at 120 px and keeps it (D8) until the handle is
  dragged: more room later goes to the table.
- **`--watchlist-chart`** acts as a click on Chart does, as `--option-chain` opens the chain: the workspace then saves
  the chart on.
- **A workspace restored while the chart is on** gives the chart its interval, type and Volume together
  (`WatchlistChart::restore`), and the row shown next opens one series. Set one by one, the interval would first
  reopen the old symbol.
- **The menu** shows the current interval and chart type after the item, in the shortcut column (the mockup's dimmed
  "5m ▸").
- **Test seams.** `WatchlistChart::setup_reads()` counts the reads of the default setup, and `study_attaches()` counts
  the chart's own attaches. `IndicatorHost` also re-attaches a failed study by itself when its series updates, so the
  host's attach count can't answer "once per row change".

## As built in W3 (2026-12-24)

- **A known limit of D8: a panel given too little height cuts the chart's bottom off.** W3's layout test found it. The
  docking library gives every panel a 60 x 40 minimum, whatever its content, so a dock layout can give the watchlist
  less height than the table's header and two rows plus the chart's 120 px. The splitter then still gives both their
  minimum, and the chart's bottom (its time axis) is cut off. Measured with the chart on:
  - in a 1000 x 700 window with the four side panels stacked, 28 px short;
  - floated, 8 px short;
  - a floating window dragged small, up to 138 px short.

  The layout presets and the narrowest side column at 1400 x 900 keep the clamp, and the test checks those. A fix was
  tried: the watchlist's dock taking the panel's minimum height (`MinimumSizeHintFromContent`), with the vendored
  library's dock area reading that minimum when asked rather than caching it when a dock is added. The library asks a
  dock area for its minimum while destroying it, so reading the minimum live crashed; the library's own borders (1 px on
  each dock, 3 px on a floating window) would also have needed patches. The owner chose to record the limit and
  leave it (2026-12-24). To get the chart back, give the watchlist more height, or switch the chart off.
- **The load measured** (the hidden `[perf]` case, 60 s on the Linux build machine as CI runs it, five indicators on a
  daily chart, VWAP's daily hiding switched off, while the demo load generator sends 5,000 messages a second): a key on
  the table takes a median of 0.3 ms, 1.0 ms at the 95th percentile and at most 1.6 ms; from a row change to the five
  indicators drawn takes a median of 268 ms, 301 ms at the 95th percentile and at most 315 ms, the 250 ms row delay (D2)
  included; the GUI thread's longest stall is 65 ms; all 150,250 trades arrive, in order.
