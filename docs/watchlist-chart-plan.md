# Plan: a chart in the watchlist

Status: **Accepted by the owner, 2026-12-23** (decision 0022). D1 to D9 are answered; D5 was answered otherwise than
recommended, which brought two more questions (D5a, D5b). Amended the same day after a review against the DRY and
efficiency plan (0021): see [Order with the DRY plan](#order-with-the-dry-and-efficiency-plan-0021). Checked against `main`
at `d46c60f`. The mockup was approved on 2026-12-23, and DE1 and DE2 merged before W1 the same day (the owner's choice;
W1 is built on `a79a510`). W1 (#112) and W2 (#116) merged on 2026-12-23. Before W3 started, the rest of the plan was
checked again against `main` at `cfc0f3c` (W2, DE8 and the test transport's fix merged) on 2026-12-24, and
[W3](#w3-hardening-documents-and-the-owners-check) was amended. Phases are numbered
**W0 to W3**. Decisions go in `docs/decisions/0022-watchlist-chart.md`. When a phase starts, `STATUS.md` changes in the
same change.

## What it is

An optional chart at the bottom of the Watchlist panel, below the table. A splitter between the table and the chart sets
how much of the panel the chart takes. Selecting a row shows that row's symbol in the chart, with the indicators of the
default chart setup. There is one such chart, whatever the number of rows. It never shows trades or bracket orders, and
nothing can be traded from it.

## The owner's request (2026-12-23)

| | |
|---|---|
| Optional | The chart is shown only when switched on. |
| Place | Inside the Watchlist panel, below the tickers. |
| Size | Resizable within the watchlist: a splitter between the table and the chart. |
| Symbol | The selected ticker. Selecting another row changes the chart. |
| Never shown | Trades (the Trades layer's markers, lines, badges and cards) and bracket orders (order lines, the Bracket tool, the bracket ticket and its card). |
| Count | One chart. |

## Decisions (owner, 2026-12-23)

Recorded in 0022. "Not chosen" lists the other options the owner was offered.

| ID | Question | Decided | Not chosen |
|---|---|---|---|
| D1 | The chart window's data code | **Shared.** W1 moves it, and the indicator code (D5), out of `ChartWindow` with no visible change; the watchlist chart is built on it in W2. | Copy it into the watchlist chart. |
| D2 | What counts as "selected" | **The current row**, chosen by a click or the arrow keys, shown **250 ms after it stops changing**: arrowing down a list of 30 opens one series, not 30. A double-click still sends the row to the linked charts, unchanged. The symbol shown is saved with the workspace; on restore, or when the chart is switched on with no row selected, that symbol's row is selected, else the first row. | Every row change at once; a mouse click only. |
| D3 | Option rows | **The underlying**, as `chart_target` and `ChartWindow::set_instrument` already do. The header says so. When the underlying can't be found, the chart is empty and its hint says why. | Nothing, with a hint. |
| D4 | Interval, session and chart type | **Settings → Charts' default timeframe** (`ChartPrefs::default_interval`, 5 minutes unless changed), **regular hours.** An interval drop-down in the chart's header (the chart window's list) and the right-click menu change it; the chart type (Candles by default) is in the right-click menu. The interval stays when the symbol changes. The interval, the chart type and Volume on or off are saved with the workspace. No extended hours; the Pre/Post price tag still shows from the quote. | A regular / extended hours toggle too; fixed daily; fixed 5-minute. |
| D5 | Indicators, drawings and setups | **The default setup's indicators.** The chart takes the default setup's layers (`layout_template("")`, `orm.json` F26) **less its Trades, Trigger and Drawings layers**. A symbol's own setup is never loaded. With no default setup saved, the chart has the Chart and Volume layers only. *Changed from the recommendation (none).* | None (Chart and Volume only); the symbol's saved drawings, read-only. |
| D5a | The default setup's triggers | **Left out.** The watchlist chart fires no alerts; alerts stay with chart windows. | Run them on the symbol shown. |
| D5b | Editing those indicators | **Read-only.** The legend shows each indicator's name and values, with no eye, gear or ×, and a double-click on the legend or a plotted line does nothing. To change them, save a new default setup from a chart window; the watchlist chart follows it at once. | Editable, kept with the workspace; editable, saving the default setup. |
| D6 | Live priority | **Chart priority** (1, `hub.hpp:262`), with a chart window's channels (trades and the session bar, and finished minute bars on an intraday interval), only while the chart is on screen (D7). | Watchlist priority (3). |
| D7 | When it holds no demand | **Whenever it is off screen**, or the watchlist's Live is off. Off screen: Chart switched off; the watchlist's Hide, which hides the table and the chart; the dock closed or in a background tab; the Trade history view (the watchlist already releases its rows there; chart windows don't, because their triggers keep firing, and this chart has none). While hidden the series stays open, so showing it again is instant; the bars missed meanwhile are fetched then. Switching Chart off closes the series, detaches the indicators and releases the quote hold. A symbol switched off in Live symbols shows "Live off (Live symbols)". | Keep streaming in the Trade history view, as chart windows do. |
| D8 | The splitter | **The chart keeps its height** when the panel is resized; the table takes the change. Neither side collapses: the table keeps its header and two rows, the chart 120 px. To remove the chart, switch it off. The first time it is switched on it takes 40% of the panel. Its height is saved with the workspace and clamped to the panel on restore. | Both keep their ratio; the chart collapses when dragged to the bottom. |
| D9 | Switching it on; the chart's menu | **A checkable Chart button** on the watchlist's toolbar, beside Live and Hide, **off** in every workspace until switched on (a workspace saved before this reads as off). The chart's right-click menu: Open in active window and Open in new window (both through the watchlist's link colour, as the row menu does), Interval ▸, Chart type ▸, Volume, Reset axis. No Trade…, Buy, Sell or bracket items, no drawing tools, no indicator items. The row's own menu keeps its Trade… item, unchanged. | On by default in new workspaces; a checkbox in Watchlist settings. |

**Applying the default setup (from D4 and D5).** The setup's chart settings (`ChartConfig`: colours, candle style, the
Heikin Ashi indicator source and the rest) apply, except the chart type, which is the watchlist chart's own (D4). The
setup's Volume layer is shown or hidden by the menu's Volume item (D9).

## How it is built

- **A widget of its own, not a chart window.** `ui::WatchlistChart` (`src/ui/watchlist_chart.{hpp,cpp}`) is owned by
  `WatchlistPanel` and draws with a plain `chart::ChartView`. It is not a `ChartWindow`, so:
  - it is not in `MainWindow::charts_` and doesn't count toward `MainWindow::kMaxWindows`;
  - it is never the last-focused chart (`ChartWindow::focused` sets `MainWindow::active_`), so a "No link" send from the
    Portfolio or the Orders panel never lands in it;
  - it has no link colour, and receives no symbol from a link group;
  - it has no layers panel, no setups of its own, no triggers and no alerts.
- **Trades and bracket orders are left out by construction, not switched off.** The view draws trades only from a Trades
  layer and `ChartView::set_trade_overlay`, order lines only from `set_order_overlay`, and the Bracket tool only after
  `set_bracket_tool(true)`. `WatchlistChart`:
  - drops the Trades layer (and the Trigger and Drawings layers) from the default setup when it loads it, and never loads
    a symbol's own setup;
  - never calls those three functions;
  - takes no `TradeHistoryService` lease, and doesn't connect to `OrderService`, the portfolio or the order dialogs;
  - has its own right-click menu, with no trading item.
  A test pins all of it, including with a default setup whose Trades layer is on (W2).
- **Where it goes.** The table and the chart sit in a vertical `QSplitter`, in the place the table takes today
  (`panels.cpp:501`).
- **Its data and indicators come the way a chart window's do**, through the code W1 shares (D1): `HistoryService`,
  `QuoteService`, live demand on the hub, and `IndicatorHost`, with the same badges and empty-chart hints. Its studies
  have their own id prefix (`watchlist-chart:`), so they never meet a chart window's.
- **What is saved.** The chart's state goes in `WatchlistPanel::state()`, which is part of the workspace JSON (`orm.json`
  F24). The default setup is only read. No new `Setting` key and no schema change.

## What already exists

| Need | Already in the code |
|---|---|
| Bars, volume, axes, crosshair, pan and zoom, Reset axis | `chart::ChartView` |
| Opening a series, live bars, revised data, fetch errors | `HistoryService::open`, `close`, `snapshot`, and the signals `series_updated`, `series_live`, `fetch_failed`. Used by `ChartWindow::open_series` (`chart_window.cpp:1009`) and `on_series` (`:1214`). |
| The legend's day's change and the Pre/Post price tag | `ChartWindow::apply_quote` (`:979`), over a `QuoteService` hold |
| Badges: market closed, Live off, switched off in Live symbols, feed state | `ChartWindow::update_badges` (`:1120`) |
| Hints on an empty chart (demo mode, no provider, fetch error) | `ChartWindow::update_empty_hint` (`:996`) |
| Live demand only while on screen | `ChartWindow::update_live_demand` (`:1065`), `WatchlistPanel::update_demand` (`panels.cpp:621`) |
| The default setup | `UserStore::layout_template(QString())` (`orm.json` F26), saved by `ChartWindow::save_default_setup` (`chart_window.cpp:1526`) |
| Reading a setup's layers | `ChartWindow::load_layers_json` (`:1400`), `apply_setup` (`:1488`) |
| Flattening layers for the view (an item per render entry, fills in their centre line's pane) | `ChartWindow::apply_layers` (`:1326`) |
| Attaching and reading studies | `ChartWindow::attach_study` (`:1559`, with the Renko, Kagi and Heikin Ashi transforms), `detach_studies`, `study_view` (`:1544`), `scripts_reloaded` (`:1592`, called from `PluginManager::loaded_module`, `main_window.cpp:740`), and the repaint on `IndicatorHost::outputs_changed` (`chart_window.cpp:698`) |
| The chart symbol of an option row | `WatchlistPanel::chart_target` (`panels.cpp:603`): the underlying |
| Theme | `MainWindow::set_theme` sends it to every chart window (`main_window.cpp:297`) |
| Font | the application font (`apply_ui_font`). `ChartView` follows font changes. |
| The panel's state in the workspace | `WatchlistPanel::state` and `restore` (`panels.cpp:831`) |

No change to `HistoryService`, `QuoteService`, `IndicatorHost`, the hub, the live coordinator, `OrderService`, any broker
adapter or any SQLite schema is planned. The changes outside `swa_ui` are two small ones in W2: a read-only legend in
`ChartView` (D5b), and the `--watchlist-chart` option in `app/main.cpp`. If a phase turns out to need more, it stops and
comes back for review.

## Phases

Each phase is one PR, leaves `main` working, and passes `ctest -LE perf`.

| Phase | Area | Implementer | Extra reviewer |
|---|---|---|---|
| W0 | documents | — | — |
| W1 | `swa_ui` (`ChartWindow`, new `ChartFeed` and `ChartStudies`) | ui-dev | trading-safety-reviewer |
| W2 | `swa_ui` (`WatchlistPanel`, new `WatchlistChart`, `ChartWindow`, `MainWindow`), `swa_chart` (read-only legend), `app/main.cpp` (one option) | ui-dev | — |
| W3 | tests, documents | qa, ui-dev | — |

`code-reviewer` reviews every phase.

### Order with the DRY and efficiency plan (0021)

Both plans start from the same `main`, and three of their files are shared: `chart_window.cpp` (W1; DE1, DE2, DE8),
`panels.cpp` (W2; DE1, DE3, DE5) and `main_window.cpp` (W2; DE3). Nothing in 0021 changes a decision here. The order:

1. **W1 first, while no DE phase is open in `chart_window.cpp`.** W1's exit compares chart window screenshots with
   `main`'s. DE1 (number formatting) and DE2 (the order lines' "≈") change what chart windows show, so if one lands while
   W1 is in review, the screenshots are taken again against the new `main`. DE2 and W1 both need the trading-safety
   review and both work next to the order lines; they never run at the same time. DE3, DE4, DE6 and DE7 (the settings and
   store side) can run alongside W1.
2. **DE1, then DE2 and DE8**, after W1 merges. DE1's sweep then covers the moved code (`format_price` in the badges,
   `auto_decimals` in the series code) where it now lives, in `chart_feed.cpp`.

   *As it went (2026-12-23):* DE1 (#107) and DE2 (#109) were finished first, and the owner merged them before W1. Their
   overlap with W1 was small (DE1: the Renko box in the badges, which stays in `ChartWindow`; DE2: `rebuild_orders` and
   `start_bracket`, which W1 leaves alone), so W1 was rebased onto them and its screenshots were taken against `main`
   with both. DE8 waited for W1, then also for W2: it was built on `main` with W2 merged (#117).
3. **DE5 before W2.** DE5 replaces the watchlist's own column-width code (`panels.cpp:456-503`) with `ColumnChooser`, in
   the constructor where W2 puts its splitter (`panels.cpp:501`). W2 builds on the new code instead of the old.
4. **W2 after DE5**, and after DE1 if it can wait, so its new text uses `swa::fmt` from the start.

   *As it went (2026-12-23):* W2 was built on `main` with DE1 to DE6 merged (`10665f8`), then merged with DE7 (#115)
   before it merged itself (#116).
5. **W3 and DE9 in either order.** DE9, the last phase of 0021, changes only the order state (`swa_trading`, and
   `RUNTIME_MODEL.md` §2.1). W3 changes tests, `USER_JOURNEYS.md` and `GLOSSARY.md`, so the two share no code file;
   both add rows to `STATUS.md` and `requirements-traceability.md`.

What the watchlist chart takes from 0021's findings is in W2: the default setup kept in memory (finding 11), the row found
by symbol (finding 12), and the shared formatter (finding 4). It adds no `Setting` key (DE3, DE4), no table (DE5), no
migration (DE7, so no version number to share with AB3) and no trade history lease (so nothing to DE8's cost).

### W0. Documents

- This plan, decision record 0022, the `STATUS.md` rows, and the plan's line in `CLAUDE.md` and `README.md`.
- A mockup section in `docs/mockups/new-ui.html` (the ui-dev spec): the watchlist with the chart on, with an indicator
  on the price pane and one in a pane of its own, in the dark and light themes, at the default width of the side column.
- **Exit:** the owner's answers recorded in 0022 and in this plan, and the mockup (`new-ui.html`, "Watchlist chart":
  the chart on, an option row, no row, the right-click menu, a taller panel, a narrow side column, Chart off, Hide).
  Both done 2026-12-23; the owner approved the mockup the same day (#108).

### W1. Share the chart window's data and indicator code (D1)

A refactor with no visible change, as Q0 was for the order ticket. It is a partial split of `chart_window.cpp`: 0021
leaves splitting that file to "a separate decision", and D1 is that decision for the data and indicator code only. The
rest of the file stays as it is.

- **New `ui::ChartFeed`** (`src/ui/chart_feed.{hpp,cpp}`, a `QObject` in `swa_ui`, since it needs `AppContext`). Given an
  `AppContext` and a `chart::ChartView`, it holds what `ChartWindow` holds for its series today:
  - the instrument, interval and session (the `SeriesKey`), `series_open_` and `open_key_`;
  - the quote hold and its snapshot subscription (`apply_quote`);
  - the feed-status subscription and its text, and the muted names;
  - the live demand and its key;
  - the last fetch error and the empty hint;
  - the 30 Hz repaint timer;
  - the market-state badges.
- **Its owner tells it:**
  - what to open and close (`open(instrument, interval, session)`, `close(keep_quote)`), and the header's text;
  - whether to ask for live data, in one call: `update_demand(instrument, interval, wanted, extra channels)`, where
    `wanted` is the owner's Live on, not muted, and on screen (`shown_in_workspace` for a chart window), and the extra
    channels are the chart window's Quotes channel while `orders_need_quotes_`;
  - the name the Live symbols panel shows (`set_live_user`, the `swaLiveUser` property on the feed, which is the
    demand's context).
- **It tells its owner:**
  - that the series changed (`series_changed(revised, recovered)`; `recovered`: it loaded after a fetch error), and that
    it repainted. The chart window's triggers run on both;
  - that a fetch failed, that the feed status changed, and that the symbol was muted or unmuted (the window updates its
    demand and badges).
  - The price decimals stay the window's check: on `series_changed` it compares the view's decimals with its order
    lines' (`orders_decimals_`) and rebuilds them, as before.
- **New `ui::ChartStudies`** (`src/ui/chart_studies.{hpp,cpp}`), for D5. Given a study id prefix, an `IndicatorHost` and
  a `ChartView`:
  - reads a setup's layers (`load_layers_json`'s rules, with the earlier one-item format), and flattens them for the view
    (`apply_layers`' flattening, fills in their centre line's pane);
  - attaches, detaches and re-attaches the indicator items for an instrument, interval, session and chart type
    (`attach_study`, with its transforms), and re-attaches on a script reload;
  - gives the view its `StudyView` lookup (`study_view`) and repaints on `outputs_changed` for its own prefix.

  `ChartWindow` keeps the layer model, undo, the layers panel and the active layers, and calls it.
- **Stays in `ChartWindow`:**
  - setups (saving, loading, dirty, undo), the layers panel and triggers;
  - the Trades layer, the order lines, brackets and working orders;
  - the toolbar, and the badges that are its own (the synthetic chart types, ETH with the RTH/ETH button hidden, the
    company name).
- **Tests:**
  - the existing `[ui]`, `[chart]`, `[scripting]`, `[chart][trades]`, `[chart][orders]`, `[chart][bracket]`,
    `[chart][working]` and `[trades][ui]` tests pass **without being edited**;
  - new `[chart][feed]` tests drive a `ChartFeed` over a bare `ChartView`: open, a live bar, revised data, the fetch-error
    hint, demand on and off, muted, the Pre/Post tag;
  - new `[chart][studies]` tests drive a `ChartStudies`: a setup's indicators attach under its prefix, a fill lands in its
    centre line's pane, a Renko chart attaches with the transform, a script reload re-attaches, detach releases every
    study.
- **`RUNTIME_MODEL.md`:** the chart legend's row and the chart window's demand and studies name `ChartFeed` and
  `ChartStudies` as the holders.
- **Exit:**
  - suite green;
  - demo screenshots of a chart window with indicators, order lines and a bracket draft, unchanged from `main`'s (taken
    again if DE1 or DE2 lands during the review);
  - trading-safety review. The order lines' drag checks rely on the chart's Quotes demand, and that code moves.
  - *As it went (2026-12-23):* suite green; the chart screenshots byte-identical to `main`'s but for the bracket card's
    clock. The owner asked for a code review only and waived the trading-safety review for W1; the Quotes channel the
    drag checks need is still pinned by `test_chart_working.cpp` ("a chart drawing the app's orders asks for the bid and ask live, and stops once
    they're gone"). The code
    review found no change of behaviour; its findings were fixed in the PR: the window deletes its feed and studies
    before its view, `ChartFeed::open` closes a series still open, `ChartStudies` detaches what it attached (whatever
    the layers hold now), the muted flag is the window's again (for its own symbol, as before), and a window-level test
    covers the demand's name, an unchanged demand and muting.

This is first, and alone, because it moves code next to the order lines. It should be reviewable as "nothing changed".
It goes in before DE1, DE2 and DE8, never alongside them (see "Order with the DRY and efficiency plan").

### W2. The chart in the watchlist

- **`ui::WatchlistChart`**, over a `ChartView`, a `ChartFeed` and a `ChartStudies` (prefix `watchlist-chart:`):
  - the default setup's layers less Trades, Trigger and Drawings (D5, D5a); Chart and Volume when none is saved; the
    setup's chart settings except the chart type (D4);
  - a read-only legend (D5b);
  - a slim header: the symbol, the company name, the interval drop-down (D4). In a narrow dock the name goes first;
  - its own right-click menu (D9);
  - "Select a symbol in the watchlist" when no row is selected.
- **`chart::ChartView::set_legend_read_only(bool)`** (D5b): no eye, gear or × drawn or hit, and no settings request from a
  double-click on the legend or a plotted line. Chart windows never call it.
- **The feed status on a new row.** `ChartFeed::open` keeps the last symbol's feed state until the new symbol's first
  `FeedStatus` (as chart windows always have): with a row change on every arrow key, clear it on `open()` of another
  instrument (found in W1's code review; a visible change, so not in W1).
- **Following the default setup at once (D5b). `ChartWindow::save_default_setup` emits `default_setup_saved`;
  `MainWindow` passes it to the watchlist, whose chart reads the setup again and re-attaches. `MainWindow` also passes
  `PluginManager::loaded_module` to it, as it does to each chart window.
- **The default setup is kept in memory, never read on a row change.** The chart reads it when it is switched on and
  when `default_setup_saved` comes, and keeps it. A row change reuses it. Each read is a query and a JSON parse on the
  GUI thread under the store's lock (`UserStore::layout_template`, `stores.cpp:865`): the cost 0021's finding 11 names for
  settings, which DE4 doesn't cover for setups.
- **`WatchlistPanel`:**
  - the vertical splitter (D8) and the **Chart** button (D9). Hide hides the splitter, so the table and the chart
    together;
  - the current row drives the chart, 250 ms after it stops changing (D2). An option row shows its underlying (D3);
  - the chart's demand (D6, D7);
  - `state()` gains `chart`: `{on, height, interval, type, volume, symbol}`. `restore` clamps the height and selects the
    saved symbol's row. The symbol is saved as text and the row is found by its symbol, never by `WatchItem::instrument`:
    DE6 stops using `watch_item.instrument_id` and DE7 drops it;
  - removing the row shown moves the chart to the new current row; removing the last row leaves the empty hint.
    Move up and Move down keep the chart on its symbol.
- **`MainWindow`:** `set_theme` also themes the watchlist chart.
- **Number text** that W2 writes (the header, the menu) goes through `swa::fmt` (`src/base/format.hpp`) if DE1 has
  merged. If not, DE1's sweep covers it: its exit searches all of `src`.
- **`app/main.cpp`:** `--watchlist-chart` switches the chart on, as `--option-chain` opens the chain, so the
  `--screenshot` smoke test can show it. Like that option, it acts as a click does: the workspace saves the chart on (W2
  review).
- **Documents, in the same change:**
  - `RUNTIME_MODEL.md`: a row for the watchlist chart (owner `WatchlistPanel`, GUI thread, its `ChartFeed`'s series,
    quote hold and demand, its `ChartStudies`' studies, saved in the Workspace data, the default setup only read);
  - `orm.json` F24's note: the watchlist state's `chart` object. F26's note: the watchlist chart reads the default setup
    and drops its Trades, Trigger and Drawings layers. The `source` entry names the commit;
  - `requirements-traceability.md`: a row, with its tests;
  - `CLAUDE.md` "Running": `--watchlist-chart`.
- **Tests** (`tests/app/test_watchlist_chart.cpp`, `[watchlist][chart]`):
  - selecting a row shows its symbol; an option row shows its underlying;
  - ten row changes within 100 ms open one series and attach the indicators once, for the last row;
  - **the chart never shows trades or bracket orders.** On the demo broker, DEMO1 has fills and a working bracket, a chart
    window on DEMO1 shows both, and the default setup holds a Trades layer that is on. The watchlist chart on DEMO1:
    - has no Trades layer;
    - has an empty `trade_overlay()` and `order_overlay()`, and the Bracket tool off;
    - takes no `TradeHistoryService` lease;
    - has none of the chart window's trading items in its right-click menu.

    It stays so after a new fill and a new bracket;
  - **the default setup's indicators** (D5): an indicator on the price pane and one in its own pane are attached under
    the `watchlist-chart:` prefix and drawn; a symbol's own setup is not used; with no default setup, Chart and Volume
    only; the chart type stays the watchlist chart's own;
  - **no triggers** (D5a): a default setup with a trigger that would fire on DEMO1 adds nothing to Trigger events from
    the watchlist chart;
  - **read-only legend** (D5b): no eye, gear or × is hit, and a double-click opens no settings. A chart window's legend is
    unchanged;
  - saving a new default setup from a chart window changes the watchlist chart's indicators at once; a script reload
    re-attaches them;
  - the default setup is read once when the chart is switched on and once per save, and not at all on a row change (a
    counting `UserStore` seam or the store's query count);
  - a restored workspace selects the saved symbol's row by its symbol, also after the row's position changed;
  - switching Chart off detaches its studies;
  - the Chart button, the height, the interval, the type, Volume and the symbol are kept across a workspace save and
    restore. A workspace saved before W2 restores with the chart off;
  - resizing the panel changes the table's height and keeps the chart's. Neither side collapses;
  - demand: with the chart shown, Chart priority with D6's channels, and the Live symbols panel names "Watchlist chart".
    No demand under Hide, Chart off, Live off, the Trade history view, or a background tab. A symbol switched off in Live
    symbols gets the badge;
  - hidden for a while, then shown again: the bars missed meanwhile are fetched;
  - removing the row shown, and the last row; Move up and Move down;
  - the watchlist chart isn't a chart window: the count toward the window limit is unchanged, a "No link" send from the
    Portfolio goes to a chart window, and a link group's symbol never reaches it;
  - a theme change reaches the chart;
  - the existing `visibility drives demand…` test and the Trade history view's watchlist test pass with the chart on.
- **Exit:**
  - suite green;
  - `--demo --watchlist-chart --screenshot` in the dark and light themes, with a default setup holding two indicators,
    reviewed by the owner.
  - *As it went (2026-12-23):* suite green; code review done, and its findings fixed in the PR; merged (#116). The
    details settled while building it are in 0022, "As built in W2". The owner's look at the pictures is still open
    (`STATUS.md`).

### W3. Hardening, documents and the owner's check

*Amended 2026-12-24, after checking against `main` at `cfc0f3c`:* the load test is a new case, the timing check moved
out of the default run, the layout code is named by function, and the documents' places are given.

- **Load** (`tests/app/test_watchlist_chart.cpp`):
  - **A new hidden `[perf]` case**, with the chart on and a default setup of five indicators. The `[perf]` cases in
    `test_perf.cpp` drive the hub alone, with no window, so the chart can't be switched on in them. The new case follows
    the trade history page's (`test_trades_ui.cpp`, "keeps the GUI thread free under the load"):
    - the demo load generator sends its 5,000 messages a second;
    - the watchlist holds the generator's 200 stocks, and the chart streams the row shown while the list is arrowed
      through;
    - it checks that every trade arrives in order, that the GUI thread's longest stall stays under the other cases'
      bound (500 ms), and the 16 ms below. VWAP's "Hide VWAP on 1D or Above" is switched off in the setup, so all five
      indicators compute on the daily chart.

    The chart is on a daily interval: the history merges a daily chart's live bars at any hour, but drops an intraday
    chart's outside regular hours, so the case does the same work whenever it runs. `ctest -L perf` runs it for 60 s
    with the others; the `swa_perf` comment in `tests/app/CMakeLists.txt` counts it.
  - **A 200-row watchlist arrowed through at key-repeat speed** (a key every 30 ms) opens one series and attaches the
    indicators once, at the end. The count doesn't depend on the machine's speed, so this test is in the default run.
    It is skipped, not failed, when a pause between two keys reached the row delay (250 ms).
  - **The time the panel spends on each row change** (95% of keys under 16 ms, the slowest under 100 ms) is checked
    only in the `[perf]` case. CI runs that case too, on the same shared runners, so it bounds the 95th percentile, not
    the slowest key: one descheduling on a shared runner (a Windows time slice is about 15.6 ms) would fail a bound on
    the maximum. The default run checks counts only.
  - **The time from a row change to the indicators drawn**, with five indicators: the `[perf]` case prints it, and the
    PR records it.
- **Layouts** (a default-run test), with an indicator in a pane of its own: these keep the chart within its clamp (D8:
  at least 120 px, and the table at least its header and two rows):
  - every layout preset (`MainWindow::apply_layout_preset`, which sizes the side panels through `size_side_panels`);
  - the watchlist floated;
  - the side column at its narrowest.

  *As it went (2026-12-24):* the presets and the narrowest side column keep the clamp at 1400 x 900, and the test
  checks them. A short window with the side panels stacked, or a floating watchlist, can give the panel less than the
  chart and the table need, and then the chart's bottom is cut off: the docking library gives every panel a 60 x 40
  minimum. The owner chose to record it as a known limit rather than change the library (0022, "As built in W3").
- **Documents:**
  - `USER_JOURNEYS.md`: a new section, "Journey 10: the watchlist's chart", a step table as Journey 9's (no
    `user2.db` rows; the workspace on save). Like Journey 6 it trades nothing. The scope paragraph names it, and §6
    lists its tests;
  - `GLOSSARY.md`: "Watchlist chart", under "Charts and indicators";
  - `requirements-traceability.md`: the new tests in the watchlist chart's row.
- **The owner's check, on IB and on Alpaca:**
  - switch the chart on and arrow through the list in market hours: the chart follows, streams and shows the default
    setup's indicators;
  - save a new default setup from a chart window: the watchlist chart follows;
  - resize it, restart, and find it as it was;
  - switch to the Trade history view and back;
  - a symbol with trades and a working bracket shows neither in the watchlist chart, while a chart window on it shows
    both.
- **Exit:** the owner's sign-off.

## Risks

- **W1 moves code that the order lines rely on**: the Quotes demand that drag checks need, and the decimals the lines are
  written in. It is covered by the existing tests passing unedited, unchanged screenshots and the safety review.
- **Requests and indicator runs while browsing the list.** Each symbol shown opens a series and runs the default setup's
  indicators over its bars. Scripts compile once (decision 0005), so a new symbol costs a run, not a build. It is
  covered by the 250 ms wait (D2) and the history cache: a symbol seen before costs no request. Only one series is open
  at a time; the chart closes the last symbol's series and detaches its studies when it moves on. On IB, the history
  pacing (`RequestScheduler`) queues the rest. W3 measures the run time with five indicators.
- **Stream lines.** Chart priority can push a chart window's or the watchlist's symbol to snapshots when the lines are
  full (D6). The symbol shown is nearly always a watchlist row already, so it rarely takes a new line.
- **Small charts with indicator panes.** An oscillator in its own pane shares the chart's height: at the 120 px minimum
  each pane is thin. The panes keep their weights from the setup; the owner sizes the chart with the splitter.
- **Narrow docks.** The price axis takes about 72 px. In a side column 260 px wide the plot is about 190 px, enough for
  about 20 bars at the default spacing.
- **Merges with the DRY plan.** Three files are shared with 0021's phases (`chart_window.cpp`, `panels.cpp`,
  `main_window.cpp`), and both plans edit `RUNTIME_MODEL.md`, `orm.json`'s `source` entry and the watchlist's row in
  `requirements-traceability.md`. The order in "Order with the DRY and efficiency plan" keeps one plan's phase from
  rebasing over the other's while either is in review. Neither plan changes what the other decides.

## Not in this plan

- A symbol's own setup, drawings, or triggers and alerts on this chart (D5, D5a).
- Editing the indicators from this chart (D5b).
- More than one chart, or a small chart on every row.
- Charts of option contracts (D3).
- Trades, order lines, brackets, or trading of any kind from this chart.
- Sending symbols to this chart from other panels or link colours.
- Extended hours on this chart (D4).

## Verification for every phase

- `ctest --test-dir build --output-on-failure -LE perf` on Linux before the PR, then CI on Linux, macOS and Windows.
- The `--screenshot` smoke test for every phase that changes the UI.
- `code-reviewer` on every phase; `trading-safety-reviewer` on W1.
- `STATUS.md` updated in the same change as the phase's state.
