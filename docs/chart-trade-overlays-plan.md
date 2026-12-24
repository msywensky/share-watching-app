# Plan: Trade entry and exit overlays on charts

Status: **C0 done; C1 merged (#71); C2 merged (#73); C3 merged (#74); C4 closed by the owner's
sign-off on 2026-12-24, without its measurements or scripted paper check (0016, "C4 closed").** Written 2026-12-14 and checked against `main` at `262ca7d`; brought
up to date with the merged trade history (H1 to H8, #70, `fc200dc`) on 2026-12-15. The owner answered O1 to
O4 on 2026-12-14, then O5 to O10 the same day after reviewing the mockup
([`docs/mockups/chart-trade-overlays.html`](mockups/chart-trade-overlays.html)); O5 and O8 changed the proposal. The plan is
based on a prompt written by another model. That prompt is **not** the spec: where it disagrees with the code, this plan
follows the code (see "Corrections to the earlier prompt"). The phases are numbered **C0 to C4**, so they don't collide with
the IB plan's 1 to 9, the Alpaca plan's A0 to A5 or the trade history plan's H0 to H8. Decisions go in
`docs/decisions/0016-chart-trade-overlays.md` (C0). When a phase starts, its row in [`STATUS.md`](STATUS.md) changes in
the same change.

## Context

The journal records every fill the app sees. The trade history plan ([`trade-history-plan.md`](trade-history-plan.md),
decision 0015) turns those fills into round trips for a full-window page. This plan puts the same trades on the charts:
a marker for each fill, a line from each opening fill to the fills that closed it, the trade's net P&L and hold time, a
line for a position still open, and a card with the details when the pointer is over a trade. It is read-only. One part
(C1) adds a value to the journal's execution rows: the underlying's price when an option fills.

## What the code does today (verified at `262ca7d`; line numbers refreshed at `fc200dc` with C1)

| Fact | Where | What it means for this plan |
|---|---|---|
| Charts don't open option contracts. `set_instrument` replaces an option with its underlying. Option contract charts are deferred by the owner (IB plan, Future phases) | `ChartWindow::set_instrument`, `src/ui/chart_window.cpp:913`; `docs/ib-alpaca-trading-plan.md:1050` | Every chart is a stock or ETF chart. Option fills are always shown on their underlying's chart, never on a chart of the contract (O2). |
| The trade history is built (H1 to H8, merged 2026-12-15, #70): the fill read with the recorded underlying (H1), the engine with each trade's FIFO matches (`swa_trades`, H2), and `TradeHistoryService` with its leases (H3) | `OrderJournal::read_fills`, `src/trading/journal.cpp`; `src/trades/round_trips.hpp`; `src/trades/trade_history.hpp` | The overlays reuse H1 to H3 (O1). |
| `swa_chart` links only `swa_history` and Qt Widgets. `swa_ui` links `swa_trading` | `src/CMakeLists.txt:116-123` | `ChartView` can't see trades. It gets a plain overlay struct, built in `swa_ui`. |
| The chart paints its content into a cached image (`render`) and draws the legend and crosshair on top on every paint (`render_overlay`) | `ChartView::paintEvent`, `src/chart/chart_view.cpp:606-619`; `render`, `:621`; `render_overlay`, `:1640` | Markers and lines go in the cached pass, so moving the pointer doesn't redraw them. The hover highlight and the card go in the overlay pass. |
| Trigger layers already draw markers above or below bars | `render_trigger_layer`, `chart_view.cpp:1371`; `draw_marker`, `:55` | Reuse `draw_marker` and its above or below offset. Add hollow shapes. |
| `index_of_time` interpolates between bar times and extrapolates past both ends. Each bar has `t` and `t_end` | `chart_view.cpp:429`; `BarRec`, `src/base/types.hpp:76-78` | A fill belongs to the bar with `t ≤ time < t_end`. Interpolation is only used for marks outside the loaded bars, which the plot then clips. |
| Renko and Kagi bars aren't on a time axis | `time_aligned()`, `src/chart/chart_types.hpp:23` | No trades on those chart types (the menu says why). |
| Legend hit areas are recorded while painting and tested with `legend_at` | `legend_rows_`, `src/chart/chart_view.hpp:233`; `chart_view.cpp:1875` | Trade hit areas follow the same pattern. |
| Tests assert on a render log, not on pixels | `set_render_log`, `chart_view.hpp:117-119` | Overlay tests use the log and the hit geometry. |
| `OrderService::executions_changed` fires once per event-loop turn, however many fills arrived. `BrokerPortfolioService` only passes it on | `src/trading/order_service.hpp:242`; `src/app/main.cpp:328-329` | No extra 0 ms timer. The charts follow `TradeHistoryService::changed()`, which H3 drives from this signal. |
| An option fill is journaled by `OrderService::on_execution`. `Execution::received` is the local receipt time of a live fill, and 0 for a replay | `src/trading/order_service.cpp:1541`, journal write at `:1589` (with C1); `src/market/broker.hpp:116-119` | C1 records the underlying's price here, for live fills only. |
| `QuoteSnapshot` has bid, ask, last, their times, `quote_delayed` and `stale` | `src/hub/hub.hpp:95-109` | C1's freshness rule uses these fields. |
| The portfolio computes each position's unrealised P&L from live marks | `Position`, `src/market/broker.hpp:72`; `src/portfolio/portfolio.hpp:85` | An open trade's card shows the Portfolio panel's figure, not a third calculation. |
| The chart toolbar's buttons can be hidden in Settings → Charts | `chart_toolbar_buttons()`, `src/ui/chart_prefs.cpp:8-16` | The new Trades button gets a key there. |
| A window's layers are saved in the workspace (`state()` / `restore()`) and in setups (`layout_template.data`, per symbol and a default). The Chart and Volume layers are fixed: they can be hidden but not deleted or duplicated, and a load adds a Chart layer when the saved layers lack one. App preferences are `Setting` rows; QSettings is used only for `trading.ini` | `chart_window.cpp:1925`; `factory_setup`, `:1194`; `load_layers_json`, `:1150`; layer menu, `:308`; `remove_layer`, `:1360`; `src/app/main.cpp:352` | The Trades layer is a third fixed layer, and its settings are its `config` (O5). The account is a `Setting` (O3). |

## Corrections to the earlier prompt

| The prompt said | What is true | What this plan does |
|---|---|---|
| Option contract charts (S = an OCC symbol): anchor fills at their own prices | Charts don't open option contracts (deferred). | Option fills are shown only on their underlying's chart (O2). |
| Query `user2.db` through `OrderJournal` for each chart's visible range | The store lock blocks `record_op`, which an order waits on. Up to eight charts would each read again on every pan and backfill. | One shared read (H3's service). Each chart filters it in memory. |
| Subscribe to `BrokerPortfolioService::executions_changed` with a 0 ms `QTimer::singleShot` | The portfolio only passes on `OrderService`'s signal, which is already merged per turn (PERF-03). | Follows `TradeHistoryService::changed()`. |
| A FIFO matcher in `src/trading/trade_matcher.{hpp,cpp}` | `swa_trading` is the order path. The trade history plan puts the engine in `swa_trades`, above it, so the order path can never read its results. | Reuses H2's engine. H2 also returns each trade's FIFO matches (amendment). |
| FIFO matching defines each round trip and its P&L | A trade is a position episode, flat to flat (H2, 0015). The FIFO matches sum to its gross. | Lines follow the FIFO matches. The badge shows the episode's net, the same figure as the trade history page. |
| Colours `#22C55E`, `#EF4444`, `#10B981`, `#A855F7`, `#F59E0B`; card `#1C2128` / `#2D333B` | The app has its own palette and a light theme (0015 rejected fixed hex colours for the same reason). Green buys and red sells look like the candles and like the P&L colours. | Theme colours. Blue buys and magenta sells. Green and red are kept for P&L only (O6). The mockup can switch to the prompt's colours for comparison. |
| An open position draws an amber line to the right edge, with an "Open: +$540.00" pill | That works for a stock. An option's price is on another scale than its underlying's chart, so a horizontal line would read as an underlying price. | A stock gets the line; an option gets an amber ring on its opening marker instead. No pill: the hover card gives the figures (O8). |
| Persist the Trades menu's choices in QSettings | The app saves a chart's content as layers, in the workspace and in setups. | A Trades layer holds them (O5). |
| "Option Exit (Sell to Close)" | Short options close with a buy. | Markers are opening or closing, whatever the side. |
| Calls below the bar, puts above | A short put is bullish and a short call bearish. | A bullish trade (long call, short put) goes below the bars. A bearish one (long put, short call) goes above. |
| Underlying price at entry and exit in the card | The journal doesn't store it. | C1 records it at fill time (O4). |

## Decisions

| # | Question | Answer | Why |
|---|---|---|---|
| O1 | When the overlays are built | **Answered (owner, 2026-12-14): right after H3.** C2 to C4 follow H1 to H3 and can run beside H4 to H7. C1 doesn't depend on H1 to H3, and is best landed early. | The overlays reuse the trade history's read, engine and service, so the two show the same numbers. |
| O2 | Option contract charts | **Answered: they stay deferred.** Option fills are shown on their underlying's chart. | Contract charts need option history from both brokers and their own phase. |
| O3 | Which account | **Answered: one account, shared by every chart.** The Trades menu lists each account with its PAPER or LIVE badge. The choice is the `Setting` `chart_trades_account` (`<broker>/<account>`, the form of `Trade::account_key()`). The default follows D2: the last one chosen, else the first live account, else the first paper account. Demo accounts are listed only in `--demo`. | Paper, live and demo fills share `user2.db`. Showing one account at a time can't mix them. |
| O4 | The underlying's price in the card | **Answered: record it at fill time** (C1). Fills recorded before C1, and fills without a fresh quote, show "—" with the reason. | Exact for new fills. It changes the journal's write path, so C1 gets the trading-safety review. |
| O5 | Default, configuration and saving | **Answered (owner, 2026-12-14): on by default, configurable, saved with the layer data.** The trades are a **Trades layer**, one per window: fixed like the Chart and Volume layers (hidden, never deleted or duplicated). It is shown by default, showing All, with every switch on. Its settings are the layer's `config`, so they are saved wherever the layers are: the workspace, the symbol's setup and the default setup. Changes are undo points. The layer's eye is Off. A **Text** setting (owner): Always, or Only on mouseover. | A layer is how a chart's content is configured and saved already, so the trades follow the same rules as indicators and drawings. |
| O6 | Colours | **Answered: agreed.** The colour shows the side: buy blue, sell magenta. P&L uses the chart's up and down colours, on lines and badges only. Open trades are amber. The theme sets the exact values (dark and light). | Candles are green and red already, and the P&L uses green and red too. A third use of them would make a buy and a winning trade look the same. |
| O7 | Where the P&L badge goes | **Answered: agreed.** Just outside the marks of the trade's last closing fill, further from the bar. | The midpoint of a line usually lies over candles. |
| O8 | Open trades | **Answered: no pill; the hover card is enough** (owner). An open stock trade gets an amber dashed line at its average price, with an amber tag on the price axis. An open option trade gets an amber ring on its opening marker and no line. The open quantity, average price and the Portfolio panel's unrealised P&L are in the card. | Pills covered the latest candles. An option's price isn't on the chart's scale. |
| O9 | A fill outside the chart's bars (an extended-hours fill on an RTH chart, a fill in a data gap) | **Answered: agreed.** It goes on the nearest bar in time, and the card says "Filled 17:42 ET, outside this chart's session". | It is still shown, and the card says where it really was. |
| O10 | Hover | **Answered: agreed.** Within 8 px of a marker or 5 px of a line, the whole trade is drawn on top with a halo and a thicker line, and the card opens. The other trades stay as they are. | No dimming means no full redraw of the chart on hover. |

## Definitions (what a chart shows)

**Account and window.** The chart shows the chosen account's trades (O3) that touch the chart's symbol S:
- stock trades whose symbol is S;
- option trades whose underlying is S. The underlying comes from H2's rule: the instrument master's underlying, else the
  OCC root, with the cash-settled roots mapped to their index (SPXW → SPX). An adjusted root (`AAPL1`) goes through the
  master, else counts under its stock (AAPL); a root that the master knows as a stock (the demo's `DEMO1`) is its own
  underlying (owner, 2026-12-14). In code this is `Trade::underlying`, set by H2's `normalise`. Before C2,
  `InstrumentMaster::ensure` dropped every trailing digit when it stored an option's underlying (DEMO1's options under a
  stock "DEMO"), and `normalise` takes the master's underlying first, so those trades would have left DEMO1's chart. C2
  gave both one rule and repairs the rows already stored (0016, "As built in C2").

**The Trades layer (O5).** Every window has exactly one. It is drawn in pane 0, in z-order with the other layers (new
ones get z 110, above the Drawings layer's 100), at the layer's opacity. Its `config`:

```json
{ "mode": "all", "stocks": true, "options": true, "lines": true, "text": "always" }
```

- **Off** is the layer's eye (hidden). The menu's Off hides the layer.
- **Today:** trades with a fill dated from the last trading date through the date a fill made now lands on
  (`TradeHistoryService::through()`), plus every open trade. Dates are H2's (D16). On a trading day both are today. On a
  weekend or holiday, Today starts on the last trading date, and also holds fills made since its close, which D16 dates
  on the next trading day (IB's Sunday-evening session) (owner, 2026-12-14).
- **All** (the default): every trade. Only the parts inside the loaded bars are drawn, so scrolling back (and backfill)
  shows older trades.
- **Switches:** Stock trades; Option trades (on the underlying); Lines.
- **Text:** `always` (the default) draws the marks' labels and the P&L badges. `hover` draws them only for the trade
  under the pointer, in the hover pass with the card. Marks, ticks, lines, the open line and the ring are always drawn.
- A missing key takes its default, so a setup saved before a key existed loads.

Where it comes from:
- `factory_setup` adds it.
- `load_layers_json` adds it, shown and with the defaults, when the saved layers lack one. Workspaces and setups saved
  before C3 then show trades.
- The layer manager lists it with the Chart and Volume layers. It has Rename, Move up and down, opacity and **Settings…**
  (the same choices as the toolbar menu), but no Duplicate or Delete. `remove_layer` refuses it, as it refuses Chart and
  Volume.
- Every change goes through `ChartWindow::change`, so it is an undo point and marks the setup as changed, like any layer
  edit.
- The account is not in the layer: it is shared by every chart (O3).

**Marks.** One mark for each fill, at its bar.
- **Shape:** a triangle for a stock, a diamond for an option.
- **Filled or hollow:** filled for an opening fill, hollow for a closing fill.
- **Colour:** the side (O6).
- A fill that crosses zero (V3) is two marks on its bar: a hollow one for the part that closes and a filled one for the
  part that opens, each labelled with its quantity.
- An option closed by the D3 or D17 expiry rule gets a dashed hollow mark at the expiry's regular close (16:00, or 13:00 on
  an early-close day), labelled "Expired (est.)".

**Bar and height.**
- The bar is the one with `t ≤ time < t_end` among the chart's display bars, else the nearest bar (O9). Placeholder bars
  take the nearest real bar's high and low for the offsets.
- **Stock fill on its own chart:** a short tick across the bar at the fill price. A buy's triangle goes below the wick, a
  sell's above. Candle bodies are never covered.
- **Option fill on the underlying's chart:** a diamond below the bar's low for a bullish trade (long call, short put), above
  the high for a bearish one (long put, short call). Every fill of the trade goes on the same side, closing fills included.
- **Stacking:** marks on the same side of the same bar stack outward in time order: the first 8 px from the wick, each next
  one a marker height (twice the half-size) plus 4 px further. Past 3 marks, a "+N" chip; the card lists all of them.
- **Size and labels:** the marker's half-size is `clamp(spacing × 0.5, 4, 8)` px, as for trigger markers (`draw_marker`'s
  `s`). Labels ("582C ×10 @ 3.10" for an option, "100" for a stock) follow the Text setting, and are drawn only when the bar
  spacing is 7 px or more (a hovered trade's labels at any spacing).

**Lines.** A dashed 1.5 px line from each opening fill to each closing fill it was matched to (H2's FIFO matches, V1),
in the up or down colour at 55% alpha by the trade's net. A stock's lines join the price ticks. An option's join the
diamonds. A mark before the loaded bars is placed by extrapolation and clipped, so its line comes in from the left edge.

**Badge.** The trade's net after fees and its hold, "+$1,067.00 · 55m", just outside its last closing fill's marks (O7). The figures
are the trade history's (H2): net = gross − fees, hold from the first opening fill to the fill that brings the position
back to 0. Fees follow D6 and D14: "≈" when estimated, "fees pending" when an IB commission hasn't arrived. Badges follow
the Text setting. A badge avoids the marks, the labels and the badges already placed: it tries further out, then beside
the mark, then the bar's other side. The hovered trade's badge is always drawn.

**Open trades (O8).** No pill.
- A stock gets an amber dashed line at the average open price, from the first opening fill to the right edge, and an amber
  tag with that price on the price axis.
- An option gets an amber ring on its opening marker. It gets no line.
- The card gives the open quantity, the average price, the mark and the unrealised P&L. Unrealised P&L comes from the
  Portfolio panel's row for the same broker, account and symbol. With no row, or a row whose quantity differs from what the
  journal holds open, the card shows the journal's quantity and "—" for unrealised, and says why (D5).

**Nothing to show.** When the chosen account has no trades on the symbol, the Trades menu says "No SPY trades in
DU•••123", so an empty chart isn't mistaken for a fault.

**Card.**
- Header: the contract ("SPY 582C 0DTE", "SPY"), long or short, call or put, and closed, open or expired.
- The account, with its PAPER or LIVE badge and the broker.
- One row per fill: time (New York, seconds), side, quantity, price, and for an option the underlying's recorded price
  with its basis ("SPY 581.12 mid"), or "—" with the reason ("not recorded: no fresh quote" or "recorded before this
  version").
- Hold, gross, fees and net.
- Any notes: expired (estimated), check, outside the chart's session, fees pending.

The card uses the theme's label colours, and stays inside the chart.

**Chart types.** Time-based types only. On Heikin Ashi the ticks are at the real fill price, which can lie outside a
synthetic bar. Renko and Kagi show nothing, and the menu greys the modes with "Not shown on Renko or Kagi charts".

**The axis.** Markers never change the price scale. A tick outside the price range is clipped.

## Design

### Where each part lives

| Part | Module (layer) | Files | Agent |
|---|---|---|---|
| Underlying price at fill (C1) | `swa_trading` (L6) | `trading/order_service.{hpp,cpp}` (`Env::underlying_of`, `underlying_mark`, `on_execution`), `trading/journal.{hpp,cpp}` (`append_execution` writes `raw_json.underlying`; `read_fills` checks it) | infra-dev |
| Wiring of `Env::underlying_of` | L8 | `src/app/main.cpp` | infra-dev |
| Per-chart trade selection (C2) | `swa_trades` (L6) | `trades/chart_trades.{hpp,cpp}`: `ChartTrades`, `for_underlying` | infra-dev |
| Service leases (built in H3) | `swa_trades` | `trades/trade_history.{hpp,cpp}` | — |
| One option-underlying rule (C2), for `InstrumentMaster::ensure`, H2's `normalise`, C1's `underlying_of` (`main.cpp`), the chain modules (C2) and the UI (C3) | `swa_market` (L3) | `market/symbology.{hpp,cpp}` | infra-dev; ui-dev in C3 |
| The Trades layer kind, overlay data (plain, no trade logic) | `swa_chart` (L5–L6) | `chart/chart_types.{hpp,cpp}`: `LayerKind::Trades` (`"trades"` in `layer_kind_name` / `layer_kind_from`), `TradeOverlay`, `TradeMark`, `TradeLink`, `TradeBadge`, `OpenLine`, `TradeColourRole` | ui-dev |
| Rendering, hit tests, card | `swa_chart` | `chart/chart_view.{hpp,cpp}`: `set_trade_overlay`, `render_trades_layer` (a `case` in `render`'s layer switch), `trade_at`, hover in `render_overlay` | ui-dev |
| Builder (trades → overlay) | `swa_ui` (L7) | `ui/chart_trades.{hpp,cpp}` (pure: selection, the layer's config, portfolio rows → `TradeOverlay`) | ui-dev |
| The layer in the window (factory setup, load, fixed-layer rules, layer manager row and Settings…), Trades button and menu, lease | `swa_ui` | `ui/chart_window.{hpp,cpp}`, `ui/chart_prefs.cpp` (button key `trades`), `ui/main_window.cpp` (pushes the shared account to every chart, as `apply_chart_prefs` does) | ui-dev |

`ChartView` gets colour **roles** (buy, sell, win, loss, scratch, open), not colours, and resolves them from its theme and
`ChartConfig`. A theme change then needs no rebuild.

### Data flow

1. H3's `TradeHistoryService` holds the fills and trades. Its **leases** (built in H3, in place of `set_active(bool)`): the service
   reads while any lease is held. The page holds one while it is shown. Each chart window holds one while its Trades layer
   is shown and the window is shown in the workspace (`ChartWindow::shown_in_workspace()`, H4's rule, which
   `update_live_demand` uses too).
   With the layer on by default (O5), the first read happens at start-up. It goes in H3's chunks across event-loop turns.
2. On `changed()`, and when its symbol, the account or the layer's config changes, the window calls
   `trades::for_underlying` (C2) on the service's `trades()` and `fills()`, then `ui::chart_trades(...)`, and hands the overlay to
   `ChartView::set_trade_overlay`. That call invalidates the cached image. Showing or hiding the layer, or changing its
   opacity or z, needs no rebuild: the view applies them as for any layer.
3. `ChartView` keeps the overlay sorted by time. `render_trades_layer` runs at the layer's place in z-order, in pane 0 and
   under the crosshair. It finds the visible range with a binary search, draws what the layer's config asks for, and
   records the hit geometry. A hidden layer draws nothing and records no hit geometry.
4. Moving the pointer runs `trade_at(pos)` against the recorded geometry. A change of hovered trade calls `update()`, not
   `invalidate()`. `render_overlay` draws the highlight, the hovered trade's labels and badge when Text is "On mouseover",
   and the card.

### Recording the underlying price (C1)

- **Which underlying.** An app order's instrument names its underlying (`Instrument::underlying`, set when the contract
  came from a chain), so most fills need no lookup. It is used only when this store knows the contract (`id` not 0): a
  restored order whose code this store doesn't resolve keeps another store's underlying id. For any other order (an
  outside order, a contract stored without one), `OrderService::Env` gains
  `std::function<InstrumentId(const QString& option_symbol)> underlying_of`: the underlying the instrument master stores
  for the contract, else the stock its OCC root names by H2's rule (a cash-settled root's index, the root, the root
  without its adjustment digit); 0 when it knows neither, and then nothing is recorded. `main.cpp` builds it from
  `MarketStore::find` lookups only: it never creates an instrument. Unset (tests): only the order's own instrument is
  used.
- **Which fills.** In `on_execution`, a new option execution (OCC symbol; an exec id the order doesn't hold yet; not a
  correction) with `x.received != 0` (a live fill) reads `hub_.last(hub::SnapshotTopic{underlying})` and the underlying's
  `FeedStatusTopic`. A replay, a correction, a repeat (a commission arriving later), a stock fill, or any exception
  records nothing.
- **Which price** (`underlying_mark`, a pure function, tested on its own). Nothing from a `stale` snapshot, a delayed
  feed or a `quote_delayed` snapshot: IB delays every tick of a delayed line, and its snapshot path flags only the quote
  and stamps a delayed last price with the local clock (the order checks treat a delayed quote the same way). Else the
  mid of a two-sided quote (bid and ask finite, positive, not crossed; `quote_time` within 5 s of `x.received`), basis
  `mid`. Else a finite, positive last price whose `time` is within 5 s of `x.received`, basis `last`. Else nothing.
- **What is written.** `append_execution` takes the mark as an optional argument and writes
  `raw_json.underlying = {px, basis, at}`: `px` a JSON number (finite, above 0), `basis` the text `"mid"` or `"last"`,
  `at` an integer, the quote's time (`quote_time` for the mid, `time` for the last) in epoch milliseconds. No column, no
  migration; `user_version` stays 3.
- **What is read.** H1's `read_fills` already takes the three only when they have those JSON types. C1 also requires
  the basis to be `mid` or `last` and `at` above 0, else it reads none of them.
- The recording never fails the journal write, and changes no field of the execution, the order or its state. The
  trading-safety reviewer checks exactly that. It can delay the write only by the master lookups of an outside order's
  fill (each may wait for one market-store write).
- Not done: the 5 s window is measured on the local clock against the quote's time, which is the exchange's for Alpaca;
  a PC clock off by more than that records nothing. A correction records nothing (C2 may carry the corrected row's mark
  over).

### Runtime state (goes into `RUNTIME_MODEL.md`)

- §1:
  - `raw_json.underlying` on execution rows, written by `OrderService::on_execution` from `SnapshotTopic`.
  - `trades::ChartTrades` (derived, transient).
  - `chart::TradeOverlay` (derived, transient; one copy per chart window).
- §2: a new row, "Chart trade overlays".
  - Held by: `ChartWindow` (the selection; the layer's config lives in `model_` with the other layers, and is not a new
    owner) and `ChartView::trades_` (the render copy and the hit geometry).
  - Sole writer: the GUI thread.
  - Derived from `TradeHistoryService`, and rebuilt on its `changed()` and on symbol, account or layer config changes.
  - Never read by the order path.
  - The service's leases go in its row.
- §3: no new thread. C1 adds two `hub_.last` reads in `on_execution`, on the GUI thread (`DataHub::m_` is a leaf), and
  for a fill whose order doesn't name its underlying (an outside order, or a contract this store doesn't know) up to
  three `MarketStore::find` lookups through `Env::underlying_of`, as the UI's own lookups do.
- §5: D12 "Trades (chart copy)", P3, allowed: a per-chart, derived, read-only copy of the service's trades.

### Store changes (`orm.json`)

- `Execution`: the optional `raw_json.underlying` (C1). Note that fills before C1 lack it.
- F22 (`Setting`): the key `chart_trades_account` (C3).
- `LayoutTemplate` and `Workspace`: their JSON `data` can hold a layer of kind `trades`, with the `config` keys above (C3).
  No column and no migration. Data saved before C3 has no such layer, and gets one on load.
- `source.checked_against_commit` updated in each phase that changes any of these.

## Amendments to the trade history plan (made in C0, marked "(0016)" there)

- **H1:** `FillRow` adds `underlying_px`, `underlying_basis` and `underlying_at` (optional), read from `raw_json.underlying`.
- **H2:** `Trade` adds `matches`: (opening leg, closing leg, quantity, gross) from FIFO lots, for closed and open trades,
  with the legs named by their index in `Trade::legs` (an expiry close is a leg without a fill). Their gross sums to the
  trade's gross; a test checks it. `for_underlying` compares H2's `Trade::underlying`, shared, not copied. A root ending in
  a digit that the master knows as a stock is its own underlying (for the demo's options on DEMO1).
- **H3:** `set_active(bool)` becomes leases (or C2 changes it, if H3 has merged). The synthetic source for
  `--demo-trade-history` also makes today's fills on the demo symbols, so the chart smoke test shows markers. (Both built
  in H3.)

All three are built (H1 to H3, merged 2026-12-15 in #70). What H2 left for the overlays is in C2: `Fill` doesn't keep the
recorded underlying, and `InstrumentMaster::ensure` doesn't follow H2's root rule.

## Phases

One PR per phase, to `msywensky/share-watching-app` `main`, with Conventional Commit prefixes. Each implementer hands off
with the `implementer-handoff` skill. `code-reviewer` reviews every phase, and `trading-safety-reviewer` also reviews C1.
`qa` runs the suites before a phase is accepted. Order: C0 (#69), then H1 to H8 (#70, merged 2026-12-15), then C1 to
C4. H4 merged first, so C3's lease follows H4's visibility helper, `ChartWindow::shown_in_workspace()`.

### C0: Decisions and documents (docs only)

1. This plan, and `docs/decisions/0016-chart-trade-overlays.md` (O1 to O10, the corrections, the definitions).
2. The mockup: [`docs/mockups/chart-trade-overlays.html`](mockups/chart-trade-overlays.html) (layout and behaviour, the
   ui-dev spec; the app's theme sets the exact colours).
3. The amendments above, in `trade-history-plan.md` and 0015.
4. `STATUS.md`: rows for C1 to C4, "Not started".

Commit: `docs: plan the chart trade overlays`. **Exit:** the decisions are recorded (O1 to O10 answered 2026-12-14).

### C1: Record the underlying's price with each option fill (`swa_trading`)

Agent: infra-dev. Reviews: code-reviewer and trading-safety-reviewer.

1. `UnderlyingMark`, `underlying_mark`, `Env::underlying_of` (default: unset), its wiring in `main.cpp`, the capture in
   `on_execution`, the write in `append_execution` and the stricter read in `read_fills`, as in "Recording the underlying
   price".
2. Tests (`tests/app/test_trading.cpp`, `[trading][journal]`):
   - "the underlying's mark is a fresh mid, else a fresh last price, else nothing" (the rule, CV5)
   - "a live option fill records its underlying's mid when the quote is fresh" (and the fill read gives it back)
   - "a whole-number underlying price is written as a JSON integer and read back"
   - "with no two-sided quote the last price is recorded, with its basis"
   - "a replayed fill, a correction, a repeat, a stale or delayed quote or no quote records nothing, and the fill is
     journaled"
   - "a stock fill records nothing"
   - "an outside order's option fill finds its underlying through the master" (and an exception records nothing)
   - "a restored order whose contract this store doesn't know asks the master, not its stored underlying id"
   - "recording the underlying changes no field of the execution, the order or its state" (app and outside orders, with
     and without a mark; every other journaled field equal)
   - H1's test (`tests/app/test_trades.cpp`) adds a basis that is neither `mid` nor `last`, and a missing time, read as
     none.
3. Documents: `orm.json` (`Execution`, checked commit), `RUNTIME_MODEL.md` §1 and §3, `requirements-traceability.md`,
   0016 ("As built in C1").

Commit: `feat: record the underlying's price with each option fill`. **Exit:** CI green on all three OSes; both reviews
applied.

### C2: Chart trade selection (`swa_trades`, `swa_market`)

Agent: infra-dev. Needs H3 (merged).

1. `trades/chart_trades.{hpp,cpp}`:
   `trades::ChartTrades for_underlying(const Trades&, const QVector<Fill>&, const QString& symbol, const QString& account_key, ChartMode, const QDate& from, const QDate& through)`.
   - The trades and fills are the service's `trades()` and `fills()`. `account_key` is `Trade::account_key()`
     (`<broker>/<account>`, the `chart_trades_account` setting). `ChartMode` is Today or All. For Today, `from` is the
     last trading date and `through` the service's `through()`. (As built: `trades::last_trading_date`. C3 passes
     `fill_date(now)` as `through` rather than `through()`, which H3 caps at today's year for the YTD timeframe: on
     Sunday 31 December evening, a fill dated 2 January would otherwise miss Today.)
   - It returns the account's trades (closed, open, expired) whose `Trade::underlying` is the symbol. Each has its legs
     (role, split parts, and the recorded underlying of the fill that `Leg::fill_id` names; an expiry close has none),
     its FIFO matches (`Trade::matches`), net, gross, fees state, hold and notes.
2. `Fill` gains `underlying_px`, `underlying_basis` and `underlying_at`, which `normalise` copies from `FillRow`. H1 reads
   them, but H2's `Fill` doesn't keep them yet. A correction takes the mark of the row it corrects (C1 records none for
   a correction).
3. One option-underlying rule in `swa_market` (`market/symbology`).
   - The rule: a cash-settled root's index (the D17 table moves down from `swa_trades`; `trades::cash_settled` keeps its
     interface), else the root when the master knows it as a stock or ETF, else the root without one trailing digit.
   - `InstrumentMaster::ensure`, H2's `normalise`, C1's `underlying_of` (`main.cpp`) and the chain modules
     (`options/options.cpp`, `alpaca/alpaca_options.cpp`'s `underlying_of_root`, which gives the greeks their spot) all
     use it, so a DEMO1 option is stored and counted under DEMO1, not a stock "DEMO".
   - Contracts already stored under a wrong underlying keep it: `resolve` returns a stored row as it is, and only a chain
     fetch (`upsert_chain`) rewrites `underlying_id`. C2 repairs them and tests it on rows written as the old `ensure`
     wrote them. (As built, 0016: a pass at each start, not a migration, over the options no chain wrote.)
4. The synthetic source's showcase option fills get a recorded underlying (the demo's `price_at` at the fill), so the
   smoke screenshot's cards show one.
5. Tests (`tests/app/test_trades.cpp`, `[trades][chart]`). H2's tests already cover the OCC root mapping (SPXW, AAPL1,
   DEMO1, DEMO21) and H3's the leases.
   - "an underlying's chart gets its stock trades and the option trades on it, and not another underlying's" (CV3)
   - "a DEMO1 option is stored and counted under DEMO1, and a DEMO21 option under DEMO2" (the shared rule, through
     `ensure` and `normalise`)
   - "a scaled trade's FIFO matches fan out from each opening fill to the fills that closed it" (CV4, from V1)
   - "a fill through zero is a closing part and an opening part" (V3)
   - "an expired option's close is at the session close and marked estimated" (V6, early-close case too)
   - "Today keeps the trades with a fill today and every open trade" (CV6)
   - "only the chosen account's trades are returned" (V8)
   - "a leg's recorded underlying comes from its fill, and an expiry close has none"
6. Documents: `RUNTIME_MODEL.md` §1 (`ChartTrades`), `requirements-traceability.md`.

Commit: `feat: select an underlying's trades for its charts`. **Exit:** tests pass.

### C3: Markers, lines, badges and the card (`swa_chart`, `swa_ui`)

Agent: ui-dev. Review: code-reviewer.

1. `LayerKind::Trades` and the Trades layer, as in "The Trades layer": `factory_setup`, `load_layers_json` (added when
   missing), the fixed-layer rules (no Duplicate or Delete; `remove_layer` refuses it), and its layer manager row with
   Settings….
2. The overlay structs, `ChartView::set_trade_overlay`, `render_trades_layer`, `trade_at` and the hover pass, as in
   "Definitions" and "Data flow". The render log gets `trades marks N links M badges K open J` and one line per drawn mark.
3. `ui::chart_trades` (the builder), with the card's open figures from the portfolio rows. The three other copies of the
   root rule in the UI (`ui/chart_window.cpp`, `ui/panels.cpp`, `ui/portfolio_panel.cpp`) call C2's shared rule, so the
   chart, the watchlist and the portfolio agree with the markers.
4. The Trades button (key `trades` in `chart_toolbar_buttons()`), after ✎. Its menu, and the layer's Settings…, have:
   - Off / Today / All (Off hides the layer);
   - the account, with badges, shared by every chart;
   - Stock trades, Option trades, Lines;
   - Text: Always / Only on mouseover;
   - the Renko and Kagi note.

   Each choice is a `change()` on the layer (an undo point). The account is saved as `chart_trades_account`, and
   `MainWindow` sends it to every chart when it changes. The window holds a service lease (H3) while the layer is shown
   and `shown_in_workspace()`.
5. Tests (`tests/app/test_chart_trades.cpp`, `[chart][trades]`, offscreen):
   - "a new window has a Trades layer, shown, showing All with every switch on and text always"
   - "a workspace or setup saved without a Trades layer gets one on load, shown"
   - "the Trades layer can be hidden, renamed, moved and faded, but not duplicated or deleted"
   - "the Trades layer's settings are saved with the workspace, the symbol's setup and the default setup, and undo restores
     them"
   - "a config missing a key takes its default"
   - "the Trades layer draws at its place in z-order and at its opacity"
   - "a fill goes on the bar whose span holds its time, on 5-minute and daily charts" (CV1)
   - "a fill outside the chart's session goes on the nearest bar and the card says so" (CV1)
   - "marks on the same side of a bar stack 4 px apart in time order, with +N past three" (CV2)
   - "a stock fill's tick is at its price and its triangle is outside the wick"
   - "a bullish option trade's marks are below the bars and a bearish one's above"
   - "lines follow the FIFO matches and take the trade's P&L colour"
   - "a badge shows the trade's net and hold, the same as the trade history"
   - "an open stock trade draws a line to the right edge and an axis tag, an open option trade a ring and no line, and
     neither draws a pill"
   - "the card of an open trade gives its quantity, average, mark and the portfolio's unrealised P&L, or — and why"
   - "with no trades for the account on the symbol, the menu says so"
   - "Off, Today and All, and each switch, change what is drawn"
   - "with Text on mouseover, labels and badges are drawn only for the hovered trade"
   - "the pointer within 8 px of a mark or 5 px of a line finds its trade, and the card stays inside the chart"
   - "a hidden Trades layer draws nothing and finds no trade under the pointer"
   - "Renko and Kagi draw no trades and the menu says why"
   - "the account is shared by every chart"
   - "a new fill is drawn on the next turn" (service, chart and a demo fill)
   - "a theme change recolours the overlay without a rebuild"
6. Smoke: `--demo --demo-trade-history --symbol DEMO1 --interval 5m --screenshot`, in the dark and light themes, sent to
   the owner.
7. Documents: `RUNTIME_MODEL.md` §1, §2 and §5 (D12); `orm.json` F22, `LayoutTemplate` and `Workspace`; `CLAUDE.md`
   (test file).

Commit: `feat: trade entry and exit markers on charts`. **Exit:** tests pass; the owner has reviewed the screenshots.

### C4: Hardening, documents and the owner's check

**Closed 2026-12-24:** the owner signed off the Trades layer from use. The items below were not carried out (0016, "C4
closed").

Agents: qa, with the dev agents fixing what it finds; code-reviewer does a final pass.

1. CI green on Linux, macOS and Windows. The `[perf]` run with eight charts showing trades. A hidden `[perf][chart]`
   test: painting 2,000 marks in view. Record the time in 0016.
2. Documents: `USER_JOURNEYS.md` (a "See my trades on a chart" journey: trade an option from the chain, watch the
   markers appear on the underlying's chart, hover the trade). Also the `RUNTIME_MODEL.md` status line, the `orm.json`
   checked commit, `requirements-traceability.md`, `STATUS.md` and `CLAUDE.md`.
3. Owner check on paper (IB, then Alpaca):
   - an option round trip with a partial exit;
   - a stock bought in two parts and sold at once;
   - a position left open;
   - a 0DTE option left to expire.

   Compare each badge with the trade history page, and the card's underlying prices with the chart.

**Exit:** the owner signs off.

## Risks

| Risk | Effect | Mitigation |
|---|---|---|
| Clutter on busy or zoomed-out charts | Candles hard to read | Text on mouseover only (O5), labels only at ≥ 7 px spacing, stacking with "+N", badges avoid marks and labels, no pills (O8), the switches, the layer's opacity, Off |
| Every Trades menu choice marks the setup as changed | The "Unsaved setup" question on a symbol switch more often | The same rule as any layer edit; the owner chose to save the settings with the layers (O5) |
| The first read at start-up (default All) | Slower start | H3's chunked read across turns, measured in H3 |
| Recording in the order path (C1) | A fill journaled wrongly, or late | The capture can't fail the write; a test compares every other field; the trading-safety review |
| A stale or delayed underlying quote | A wrong underlying price in the card | Freshness rule; nothing recorded otherwise; the card says "not recorded" and why |
| IB fill times with no zone become the arrival time (`ib_account.cpp:418`) | A replayed fill on the wrong bar | Same as the trade history risk; the card shows the time |
| Extended-hours fills on an RTH chart | A mark on a bar the fill wasn't in | Nearest bar, said in the card (O9) |
| Paper and live mixed | Misleading markers | One account shown, its badge in the menu and the card (O3) |
| Alpaca's two ids for one fill | A doubled marker | H2's duplicate guard |
| The journal and the broker disagree on an open position | A wrong unrealised figure | The portfolio row is used only when the quantities agree; else "—" and the reason |
| `InstrumentMaster::ensure` and H2 map a digit-ending root differently | A DEMO1 option's trades filed under "DEMO", off DEMO1's chart | One shared rule (C2), and the UI's copies switched to it (C3) |

## Later (not in this plan)

- Marks at an option's own price on a contract chart, once contract charts exist (O2).
- Working orders drawn as price lines, and changing them by dragging.
- Clicking a trade to open the trade history at its day (after H6), or the Orders panel at its order.
- Multi-leg trades as one trade; exercise and assignment marks.

## Appendix: test vectors

Times are New York (EST, UTC−5) on Monday 2026-12-14 unless stated. Multiplier 100. Bars are 5-minute RTH bars,
09:30 to 16:00.

**CV1: bar mapping.**
- A fill at 10:02:30 goes on the 10:00 bar.
- A fill at exactly 10:05:00 goes on the 10:05 bar (`t ≤ time < t_end`).
- A fill at 17:42 (extended hours, RTH chart) goes on the 15:55 bar, the nearest, and is marked outside the session.
- A fill at 08:10 goes on the 09:30 bar and is marked.
- Daily chart: the fills at 10:02:30 and 17:42 both go on the 2026-12-14 bar.

**CV2: stacking.** Three buy fills in the 14:00 bar (stock, stock, option on the same underlying), half-size 6 px (12 px
tall).
- The offsets below the low are 8, 8 + 12 + 4 = 24 and 40 px, in time order.
- A fourth fill adds "+1" and draws no mark.

**CV3: selection.** Account P holds these trades:
- SPY stock;
- `SPY261214C00582000`;
- `SPXW261214C05800000`;
- `QQQ261214P00495000`.

The SPY chart gets the first two. The SPX chart gets the SPXW trade. The QQQ chart gets the QQQ trade. Account L's
trades on SPY are not on any chart while P is chosen.

**CV4: FIFO matches (V1).** F1 BUY 5 @ 2.00, F2 BUY 5 @ 2.20, F3 SELL 4 @ 3.00, F4 SELL 6 @ 2.50.
- Matches: F1→F3 4 (+400.00), F1→F4 1 (+50.00), F2→F4 5 (+150.00).
- That gives three lines; the gross sums to +600.00.
- One badge: "+$587.00 · 40m" beside F4.

**CV5: recording (C1).** A live option fill (`received` set) with the underlying's bid 581.10 and ask 581.14, both 1.2 s
old: records `{px 581.12, basis "mid"}`. These record nothing, and the fill is journaled unchanged:
- the same fill as a replay (`received` 0);
- a quote 8 s old;
- a delayed quote, even with a last price stamped just now (IB's snapshot path);
- a stock fill.

**CV6: Today.** At 2026-12-14 14:30, with these trades:
- a trade opened and closed on 2026-12-11;
- a trade opened on 2026-12-11 and closed on 2026-12-14;
- a trade opened on 2026-12-11 and still open.

The first is in All only. The second and third are in Today and All. On Saturday 2026-12-19, Today starts on 2026-12-18.
On Sunday 2026-12-20 at 21:00, a trade opened and closed at 20:30 that evening (dated Monday 2026-12-21, D16) is in Today
too.
