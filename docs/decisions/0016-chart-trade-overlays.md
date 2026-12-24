# 0016: Trade entry and exit overlays on charts

Status: accepted (owner's answers O1 to O10, 2026-12-14, the last six after a review of the mockup). The plan, its phases
C0 to C4 and the test vectors are in [`docs/chart-trade-overlays-plan.md`](../chart-trade-overlays-plan.md). The mockup is
[`docs/mockups/chart-trade-overlays.html`](../mockups/chart-trade-overlays.html).

## Context

The trade history page (0015) turns the journal's fills into round trips. This decision puts the same trades on the
charts:
- a marker for each fill;
- a line from each opening fill to the fills that closed it;
- the trade's net P&L and hold time;
- a line or a ring for a position still open;
- a card with the details under the pointer.

It is read-only, except for one value that C1 adds to the journal's option fills: the underlying's price at the fill.

The plan started from a prompt written by another model. Where it disagreed with the code, the code won.
- Charts don't open option contracts (deferred), so option fills are shown on their underlying's chart only.
- Charts don't query the journal. They share the trade history's one read.
- The pairing reuses the trade history engine in `swa_trades` rather than a matcher in the order path.
- No extra timer is needed: `OrderService::executions_changed` is already merged per event-loop turn.
- Colours come from the theme, not fixed hex values.

## Decisions (owner, 2026-12-14)

- **O1, when.** The overlays (C2 to C4) follow trade history H1 to H3, and can run beside H4 to H7. C1 depends on
  neither and is best landed early, so that more fills carry the underlying's price.
- **O2, option contract charts stay deferred.** Option fills are drawn on the underlying's chart. A bullish trade (long
  call, short put) goes below the bars, a bearish one (long put, short call) above.
- **O3, one account, shared by every chart.** The Trades menu lists each account with its PAPER or LIVE badge. The choice
  is the `Setting` `chart_trades_account` (`<broker>/<account>`, the form of `Trade::account_key()`). It starts on the last account chosen, else the first live
  account, else the first paper one. Demo accounts are listed only in `--demo`.
- **O4, the underlying's price is recorded at fill time** (C1). Fills recorded before C1, or without a fresh quote, show
  "—" with the reason.
- **O5, a Trades layer, on by default.**
  - One per window, fixed like the Chart and Volume layers: it can be hidden, renamed, moved and faded, but not
    duplicated or deleted.
  - It is shown by default, showing All, with every switch on and the text always shown.
  - Its settings are the layer's `config`, saved wherever the layers are: the workspace, the symbol's setup and the
    default setup. Each change is an undo point.
  - The eye is Off.
  - A **Text** setting chooses Always, or Only on mouseover for the labels and P&L badges.
- **O6, colours.** The colour shows the side: buy blue, sell magenta. Green and red (the chart's up and down colours) mean
  P&L, and are used on the lines and badges only. Amber means open. The theme sets the exact values.
- **O7, the badge** sits just outside the marks of the trade's last closing fill.
- **O8, no pill for an open trade.** The hover card gives its figures. An open stock trade draws an amber line at its
  average price, with a tag on the price axis. An open option trade gets an amber ring on its opening marker, and no
  line, since its price isn't on the chart's scale.
- **O9, a fill outside the chart's bars** (an extended-hours fill on an RTH chart, a fill in a data gap) goes on the
  nearest bar, and the card says so.
- **O10, hover.** Within 8 px of a marker or 5 px of a line, the whole trade is drawn on top with a halo and solid lines,
  and the card opens. Other trades aren't dimmed, so hovering needs no full redraw.

## Definitions

The full rules are in the plan ("Definitions"). These are the ones the tests hold to.

- **Which trades:** the chosen account's trades whose stock symbol is the chart's symbol, or whose option underlying is
  (H2's rule: the instrument master's underlying, else the OCC root, SPXW → SPX). C2 makes `InstrumentMaster::ensure`
  follow the same rule, so the master never files a DEMO1 option under a stock "DEMO".
- **Today:** trades with a fill dated from the last trading date through the date a fill made now lands on (0015's
  dates, D16), plus every open trade: on a weekend, fills since Friday's close (dated Monday) count too (owner,
  2026-12-14). **All:** every trade; only what falls inside the loaded bars is drawn.
- **Marks:**
  - One per fill. A triangle for a stock, a diamond for an option.
  - Filled when opening, hollow when closing.
  - A fill through zero is two marks; an expiry close (D3, D17) is a dashed hollow mark.
- **Bar:** the display bar with `t ≤ time < t_end`, else the nearest (O9).
- **Placement:**
  - A stock fill gets a tick at its price, with its triangle outside the wick.
  - Marks on one side of a bar stack 4 px apart, outward in time order, with "+N" past three.
  - The marker's half-size is `clamp(spacing × 0.5, 4, 8)` px.
- **Lines** follow the trade's FIFO matches (H2's `Trade::matches`).
- **The badge** shows the trade's net after fees and its hold: the trade history's figures.
- **Markers never change the price scale.** Renko and Kagi charts show no trades.

## Design decisions

- **Layering.** `swa_chart` doesn't link trading code, so `ChartView` gets a plain `chart::TradeOverlay`, built in
  `swa_ui` from `trades::ChartTrades`. It gets colour roles, not colours, so a theme change needs no rebuild. The selection
  (`trades::for_underlying`) lives in `swa_trades`.
- **The service is shared.** `TradeHistoryService` reads while a lease is held: by the page while it is shown, and by each
  chart window while its Trades layer is shown and the window is shown in the workspace
  (`ChartWindow::shown_in_workspace()`, H4).
- **Rendering.** The Trades layer draws in the cached pass, at its place in z-order, in pane 0. The highlight, the hovered
  trade's text (with Text on mouseover) and the card draw in the overlay pass. The hit geometry is recorded while
  painting, as the legend's is.
- **Recording the underlying (C1).**
  - For a new live option fill (`Execution::received` set), `OrderService::on_execution` reads the underlying's snapshot
    from the hub. The order's instrument names the underlying; for an outside order, `Env::underlying_of` asks the
    instrument master, read only. It uses a quote that is fresh (within 5 s of `received`), not stale, and not delayed:
    the mid, else the last price.
  - `append_execution` writes it as `raw_json.underlying = {px, basis, at}`: a JSON number above 0, `"mid"` or `"last"`,
    and the quote's time as integer epoch milliseconds. No column; `user_version` stays 3. `read_fills` reads it only
    in that form.
  - The recording never blocks or fails the journal write, and changes no other field.
  - The trading-safety reviewer reviews C1.

## Amendments to 0015 and the trade history plan

- **H1:** `FillRow` carries the recorded underlying (`underlying_px`, `underlying_basis`, `underlying_at`).
- **H2:** `Trade` carries `matches`, the (opening leg, closing leg, quantity, gross) pairs from FIFO lots, for closed and
  open trades. They sum to the trade's gross. A leg names its fill; an expiry close is a leg without one. A root ending in
  a digit that the master knows as a stock (the demo's DEMO1) is its own underlying (owner, 2026-12-14).
- **H3:**
  - Leases replace `set_active(bool)`.
  - The first read happens when the first lease is taken. With the Trades layer on by default, that is at start-up.
  - The synthetic source also makes today's fills on the demo symbols, for the chart smoke test.

All three were built in H1 to H3 (merged 2026-12-15, #70).

## As built in C1 (2026-12-15)

- **Which underlying.** An app order's contract names it (`Instrument::underlying`, set when the contract came from a
  chain), when this store knows the contract: a restored order whose code this store didn't resolve has id 0, and its
  stored underlying id is another store's. For any other order, `OrderService::Env::underlying_of` asks the instrument
  master, with lookups only (`MarketStore::find`, `main.cpp`): the stored contract's underlying, else the stock its OCC
  root names by H2's rule, so an outside order's opening fill on a contract the app hasn't stored yet still records.
  When neither is known, nothing is recorded. The plan's `Env::underlying_mark` became this
  lookup plus a pure rule, `orders::underlying_mark`, which `OrderService` applies to the hub's values itself: the rule
  is tested on its own, and the service reads only the hub.
- **Which fills.** A new live option fill: an OCC symbol, `Execution::received` set, an exec id the order doesn't hold
  yet, and not a correction. A correction arrives after the fill it corrects, so the quote then isn't the price at the
  fill: it records nothing. A commission arriving later adds only its commission row: the order already holds its
  execution, so no mark is worked out, and the execution's row, with its mark, is written once (`INSERT OR IGNORE`).
- **Which price.** Nothing from a stale snapshot, a delayed feed (`FeedStatusTopic` "delayed") or a delayed quote
  (`quote_delayed`). The plan first let a delayed quote fall back to the last price; both reviews found that IB delays
  every tick of a delayed line, and its snapshot path flags only the quote and stamps a delayed last price with the local
  clock, so the last price can't be trusted either (the order checks treat a delayed quote the same way). Else the mid of
  a two-sided quote (positive, not crossed) quoted within 5 s of the receipt, before or after it. Else a positive last
  price traded within 5 s of it. Else nothing.
- **The form.** `px` a JSON number above 0, `basis` `"mid"` or `"last"`, `at` the quote's time as integer UTC
  milliseconds. `append_execution` drops a mark of any other form. `read_fills` reads the three only in that form: C1
  tightened H1's read, so a basis other than mid or last, or no time, reads as none.
- **What it can't change.** The mark is worked out after the order's executions are updated and is handed to the
  journal's post by value. Nothing on the order path reads it back, and any exception while working it out records
  nothing. A test fills two identical orders, one with a fresh quote and one with none, and compares the order state,
  the executions and every journaled field but the mark, for app and outside orders; another test throws from the
  lookup.
- **Not done.** The window compares the local receipt time with the quote's time, which is the exchange's for Alpaca: a
  PC clock off by more than 5 s records nothing. A correction records nothing; C2 carries the corrected row's mark
  over.

## As built in C2 (2026-12-15)

- **The selection.** `trades::for_underlying` (`src/trades/chart_trades.{hpp,cpp}`) is a pure function over the
  service's `trades()` and `fills()`. Each `ChartTrade` is a copy of its `Trade` (the trade history's figures, not
  computed again) with a `ChartLeg` per leg in `Trade::legs` order: the leg, its index (what `Trade::matches` names),
  its trading date (D16; an expiry close's is the trade's close date), whether it is the estimated expiry close, whether
  it is part of a fill through zero (its quantity is less than the fill's), and its fill's recorded underlying. The role
  is the leg's side and `opening`. Trades come in opening-time order. `ChartTrades::on_symbol` counts the account's
  trades on the symbol whatever the mode, for the menu's "No SPY trades in …". The symbol is compared without case.
- **Today.** `trades::last_trading_date(today, env)` gives Today's first day: `today` when it is a weekday that
  `env.holiday` doesn't name, else the weekday before. With `TradeHistoryService::today()` and `through()` it gives the
  range: a closed trade is in Today when any of its legs is dated in it; an open trade always is.
- **The recorded underlying on `Fill`.** `normalise` copies `FillRow::underlying_*` by exec id. A correction without a
  mark takes the one of the row it corrects (rows are read oldest first, so that row is already seen); one with its own
  keeps it. A leg looks its fill up by id.
- **One root rule.** `market::symbology::root_underlying(root, is_stock)`: a cash-settled root's index; else a root
  that doesn't end in a digit; else the root when `is_stock` says the store holds it as a stock or ETF; else the root
  without one trailing digit. The D17 table moved with it (`symbology::cash_settled`; `trades::cash_settled` is an
  alias). Its users: `InstrumentMaster::ensure` and `underlying_of_root` (the store's stocks), `normalise` (the master
  through `Env::instrument`), C1's `underlying_of` in `main.cpp` (stored stocks), `OptionChainService::set_underlying`
  (the master), and the Alpaca option stream's greeks, which hold no master: there a digit-ending root drops one digit,
  which is right for Alpaca's adjusted classes (the demo's DEMO1 is never on Alpaca). `ensure` changed in three ways: a
  digit-ending root that is a stored stock is its own underlying; a cash-settled root goes under its index (SPXW under
  SPX, before C2 under a stock "SPXW"); and it never creates a stock whose ticker ends in a digit (the rule would take
  it for a stock from then on). When the rule names such a stock and it isn't stored (QRS12's QRS1), the option goes
  under the root without its digits, as before C2, until the repair moves it.
- **The repair.** `InstrumentMaster::repair_option_underlyings`, called by `main.cpp` at each start before any service
  holds an instrument. It re-points an option when four things hold: no chain wrote it (`chain_fetched_at` is NULL; only
  `upsert_chain` sets it, and a chain names its own underlying: an adjusted option after a merger can belong to another
  company); its root ends in a digit or is cash-settled; it is held under the stock the old `ensure` named (the root
  without every trailing digit); and the rule names another stock that is stored. It creates nothing and writes in one
  transaction. The plan called it a one-time pass; it runs at each start instead of as a market-store migration, because
  a migration would copy the whole market cache for its backup (`store::migrate`) and could not repair a row whose stock
  is stored only later. Each start runs one query (`MarketStore::options_for_root_repair`: a scan of the instrument
  table, which no index covers) that returns only rows still under the old rule's stock, then one `find` per distinct
  root. A repaired row isn't returned again; one the rule leaves where it is (AAPL1 under AAPL) is, and costs only its
  root's check.
- **For C3.** `TradeHistoryService::through()` stops at today's year (H3, for the YTD timeframe), so Today's `through`
  is `fill_date(now)`: on Sunday 31 December evening, a fill dated 2 January would otherwise miss Today.
- **The demo showcase.** Its option fills record the underlying's price from the demo's `price_at`, basis `"last"`, at
  the fill's time, so the smoke screenshot's cards show one.

## As built in C3 (2026-12-15)

- **The underlying's basis stays as C1 built it (owner, 2026-12-15).** No window demands the underlying's quotes: a
  chart demands trades and bars (`ChartWindow::update_live_demand`), and so does the chain's underlying demand
  (`ChainUnderlyingDemand`). So a live option fill's recorded underlying usually has basis `last` (the last trade,
  usually under 100 ms before the fill), not `mid`. The owner: "leave it. If I am seeing inaccurate plotting of trades,
  we will revisit it." The fix not taken: the order service would hold the underlying's quote demand while an option
  order works. The owner's QQQ put (Alpaca, 2026-12-15, `QQQ261215P00631000`) has marks with basis `last`, for a check
  by eye.
- **The "—" date rule.** The journal can't tell an option fill recorded before C1 from one recorded without a fresh
  quote. A fill with no recorded underlying dated before 2026-12-15 (C1's merge day, `ui::kUnderlyingRecordedFrom`)
  reads "— recorded before this version"; one dated from then on, "— not recorded: no fresh quote". An expiry close has
  no fill: "—".
- **The layer.** Id `trades`, z 110 (above the Drawings layer's 100). `factory_setup` has it, `load_layers_json` keeps the
  first of several and adds the default when there is none, `remove_layer` refuses it and `duplicate_layer` never copied
  it (it isn't a container). Its layer manager row has Settings…, which opens the Trades menu; no Duplicate or Delete.
  It is saved with an empty `items` array: a build from before C3 reads an unknown kind as an indicator layer, and
  without `items` would take its config for the earlier one-item format.
- **The builder.** `ui::chart_trades` (`src/ui/chart_trades.{hpp,cpp}`, pure, in `swa_ui`) turns `trades::ChartTrades`
  into a `chart::TradeOverlay`:
  - A trade's id is its account, symbol, first fill and open time, so the view keeps the hovered trade across a rebuild.
  - On a daily or longer chart each mark goes at noon New York on its leg's trading date (D16). On an intraday chart an
    expiry close goes at the session's close less 1 ms, so it lands in the last bar and gets no "outside" note.
  - The badge reads like the trade history: "≈" before the net when the fees are estimated (as the page's Fees column),
    " · fees pending" after the hold when an IB commission isn't in.
  - An open stock trade's line is at the FIFO average of what is still open (each opening leg less what its matches
    closed), from its first opening fill.
  - The card's fills are a table: tab-separated columns, with "<underlying> at fill" for an option. Times are "HH:mm:ss",
    with the day when the trade spans days. An open trade's mark and unrealised P&L are the Portfolio panel's row for
    the broker, account and symbol (the OCC symbol for an option) when it holds the journal's quantity; else "—" and why
    (D5).
- **The view.**
  - A time less than 12 hours before the first loaded bar goes on that bar, marked outside (CV1's 08:10 fill on a chart
    of that Monday alone: a pre-market fill is at most 5.5 hours before the 09:30 bar, and the evening before ends 13.5
    hours before it). An earlier time is placed by extrapolation, off the left edge, so older trades in All don't pile
    up on the first bar. The view has no New York calendar, so the rule is a span, not a date.
  - Every mark, line and tick is placed on each paint, and clipping removes what is off screen: the plan's binary
    search for the visible range wasn't built. (C4 was to measure 2,000 marks first; it closed without that: "C4 closed".)
  - Labels go right of their mark, else left of it, inside the plot and clear of the other marks, the "+N" chips and the
    labels drawn; else none (the card lists every fill). The plan said only "skip one that overlaps another label"; the
    smoke screenshot showed labels over the neighbouring bars' marks.
  - Hit order: a mark within 8 px of its edge; else a line, an open line or a stock's tick within 5 px; else a badge, only
    where one is drawn (Text Always).
  - `set_trade_overlay` keeps the hovered trade by id. When only the cards change (the portfolio's mark), it repaints
    without invalidating the cached chart. Otherwise it drops the last paint's hit geometry, which names the old
    overlay's marks: nothing is found under the pointer until the next paint.
  - A card taller than the plot shows the first fills and "… N more fills".
  - The hover pass draws the hovered trade's labels at any spacing, left of the mark at the plot's right edge.
  - Render log lines added for the tests: `trades labels N` and `trade label <trade> leg <leg> <left|right>`; the
    overlay log adds `card fills N of M`.
- **The window.**
  - The lease follows H4's rule, as the live demand does: held while the layer is shown and `shown_in_workspace()`.
  - A rebuild is skipped while the layer is hidden. Its key (symbol, account, config, intraday or daily, the generation
    the service's trades are from, loaded) is checked again when the layer is shown, so dragging the opacity or moving
    the layer never rebuilds. The generation is `applied_generation()`: from 5,000 rows the service rebuilds on a worker
    and `generation()` moves on at once, so a key taken from it would skip the `changed()` that brings the new trades
    (the code review found it). Since 0021's DE8 it is `underlying_generation(symbol)`, the applied generation that last
    changed the symbol's trades, so a fill on another underlying keeps the layer.
  - The Portfolio panel's changes rebuild only while an open trade is shown, at most once a second (`trades_refresh_`).
    An open trade's card is also built again each minute (`trades_clock_`), for its time held.
  - Choosing what is already chosen in the menu changes nothing: no undo point, no unsaved setup.
  - A new window reads `chart_trades_account` when it is made; `MainWindow` passes a choice to every open chart.
- **One root rule in the UI.** The chart's `set_instrument`, `WatchlistPanel::chart_target` and
  `PortfolioPanel::chart_target` chart an option's underlying through `InstrumentMaster::underlying_of_root`. They used
  to strip every trailing digit, which charted a stock "DEMO" for a DEMO1 option.
- **The toolbar.** Key `trades`, after the drawing tools; Settings → Charts can hide it. The label gives the mode, as the
  mock-up: "⇅ Trades · All", "· Today" or "· Off". The mock-up's "on" look while the layer is shown isn't drawn: a
  checkable button that only opens a menu toggles unreliably.
- **Tests.** `tests/app/test_chart_trades.cpp`: the plan's 24 cases and nine more (the card's recorded underlying, label
  placement, the UI's root rule, and from the review: a new overlay before its paint, a tall card, a rebuild on a
  worker, the lease in a background tab, a closed window and behind the Trade history view, a choice already chosen,
  and the time held). "A new fill is drawn on the next turn" adds a journal row and calls the service's
  `on_executions_changed`, as the order service's signal does, rather than filling an order at the demo broker.

## C4 closed (owner, 2026-12-24)

The owner used the Trades layer, is happy with its performance, and signed it off without the rest of C4. C4 changed no
code.

- **Not measured:** the time to paint 2,000 marks in view, and the `[perf]` run with eight charts showing trades. If a
  chart with many trades is ever slow to pan or zoom, start with the binary search for the visible range ("As built in
  C3", "The view").
- **Not run as a scripted check:** C4's four paper cases on IB and Alpaca (a partial exit, a stock bought in two parts, a
  position left open, a 0DTE option left to expire), comparing the badges with the trade history page.
- **Not written:** the "See my trades on a chart" journey in `USER_JOURNEYS.md`.
