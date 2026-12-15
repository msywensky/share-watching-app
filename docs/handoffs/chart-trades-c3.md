# Handoff: chart trades C3 (in progress)

Branch `feat/chart-trades-c3`, from `main` at `e1a15df` (C2 merged as #73). This is a draft PR. Delete this file when C3
is finished (its content goes into 0016 "As built in C3").

Scope: `docs/chart-trade-overlays-plan.md`, section "C3" and "Definitions" (the source of truth). Decisions:
`docs/decisions/0016-chart-trade-overlays.md`. Read both before continuing.

## Owner decisions made since C2 merged

- **The underlying's mark stays as C1 built it (owner, 2026-12-15).** No window demands the underlying's quotes. A chart
  demands trades and bars (`chart_window.cpp` `update_live_demand`). The chain's underlying demand
  (`ChainUnderlyingDemand`) is the same. So a fill's recorded underlying has basis `last` (the last trade, usually
  under 100 ms before the fill), not `mid`. The owner said: "leave it. If I am seeing inaccurate plotting of trades, we
  will revisit it." Record this in 0016 "As built in C3". The rejected fix: the order service would hold the
  underlying's quote demand while an option order works.
- The owner's QQQ put trade (Alpaca, 2026-12-15, `QQQ261215P00631000`) has marks with basis `last`. Use it to check C3
  by eye.

## Done on this branch (compiles; the `[ui]`, `[trades]` and `[chart]` tests pass)

- `src/chart/chart_types.hpp/.cpp`:
  - `LayerKind::Trades`, with `"trades"` in `layer_kind_name` and `layer_kind_from`.
  - `LayerState::to_json` and `from_json` now save and load the layer's `config`:
    - a Trades layer always writes its full, normalised config;
    - other kinds write it only when it isn't empty. Indicator and trigger layers always write `items`, so
      `load_layers_json`'s legacy one-item check (`!o.contains("items") && o.contains("config")`) is unaffected.
  - `TradesConfig`:
    - `today`, `stocks`, `options`, `lines` and `text_hover`;
    - `to_json` and `from_json`; a missing key or an unknown value takes its default.
  - The overlay types: `TradeColourRole`, `TradeMark`, `TradeLink`, `TradeBadge`, `OpenLine`, `TradeCard`,
    `OverlayTrade` and `TradeOverlay` (their comments give the meaning of each field).
- `src/chart/chart_view.hpp`:
  - The public API is **declared only**: `set_trade_overlay`, `trade_overlay`, `trade_at`, `hovered_trade`,
    `trade_card_text`, `trade_card_rect`, `overlay_log` and `trade_colour`.
  - The private functions are declared only: `render_trades_layer`, `render_trade_hover` and `draw_trade_mark`.
  - The state is in place: `trades_`, the paint geometry `trade_geo_` (`MarkGeo`, `LinkGeo`, `BadgeGeo` and
    `TradesGeo`), `hover_`, `card_rect_` and `overlay_log_`.
  - Nothing calls the declared functions yet, so the build links. **Write them next.**
- `src/chart/chart_view.cpp`: a placeholder `case LayerKind::Trades: break;` in `render()`'s layer switch.
- `src/ui/chart_window.cpp`: `kind_title` and `kind_icon` know Trades ("Trades", "trades").
- `docs/STATUS.md`:
  - the C2 row now reads merged (#73);
  - the C3 row reads in progress.

## Still to do, in order

### 1. `ChartView` (swa_chart)

Put a new section `// ==== trades (0016 C3)` before `render_y_axis` in `chart_view.cpp`.

**`trade_colour(role)`.** Resolve the colour when painting, never store it, so a theme change needs no rebuild:

| Role | Dark theme | Light theme |
|---|---|---|
| Buy | `QColor(66,133,244)` | `QColor(21,101,192)` |
| Sell (magenta) | `QColor(224,64,251)` | `QColor(170,0,170)` |
| Win | `cfg_.up` | `cfg_.up` |
| Loss | `cfg_.down` | `cfg_.down` |
| Scratch | `theme_.text` | `theme_.text` |
| Open (amber) | `QColor(255,179,0)` | `QColor(230,126,0)` |

**`set_trade_overlay(o)`.** Move the overlay in, set `hover_ = -1`, then call `invalidate()`.

**`render()`:**
- Reset `trade_geo_ = TradesGeo{}` at its start, before the `bars_.isEmpty()` return.
- Add `(l->kind == LayerKind::Trades && pane.id == 0)` to `in_pane`.
- Replace the placeholder case with `render_trades_layer`.

**`render_trades_layer(p, pane, l)`:**

1. **Guards.**
   - Return unless `pane.id == 0`.
   - Set `g.cfg = TradesConfig::from_json(l.config)` and `g.opacity = l.opacity`.
   - If `!time_axis_` (Renko or Kagi), log `trades off: not time-based` and return, with `g.shown` false.
   - Otherwise set `g.shown = true`.
2. **The bar of each mark** (O9, CV1).
   - Use `upper_bound` on `bars_[].t` for the last bar with `t <= time`.
   - The mark is inside when `time < t_end`. Guard `t_end <= t` with `t + interval_nominal_ms`.
   - Otherwise it goes on the nearer of that bar and the next one, measured to each bar's span, and `outside = true`.
   - A time before the first bar is extrapolated (`x_of(index_of_time(time))`). It isn't drawn, but its lines are.
   - A placeholder bar takes the nearest real bar's high and low.
   - Daily and longer charts need nothing extra: the builder places each fill at noon New York on its trading day (D16),
     which every daily bar's span holds. A daily bar spans from 09:30 New York to the next day's 09:30
     (`daily_bar_time`, `t_end = t + 24 h`).
3. **Stacking** (CV2).
   - Half-size `s = clamp(spacing_*0.5, 4, 8)`.
   - Count slot `k` per (bar, above/below), in time order. Marks are already sorted by time.
   - Offset from the wick to the marker's near edge: `off = 8 + k*(2s+4)`.
   - Centre: `y_lo + off + s` below, `y_hi - off - s` above.
   - When `k >= 3`, don't draw the mark: draw a "+N" chip at slot 3. A line ends there for an option, at the tick for a
     stock.
   - A stock's line end is its tick: `(x, y_of(price))`, through `convert_` when one is set. An option's is the
     marker's centre.
4. **Draw order:**
   1. open lines: amber, dashed, from the x of the first opening fill to `pane.plot.right()`; record an axis tag
      `(y, price)`;
   2. links, when `cfg.lines` is on: dashed, 1.5 px, the trade's `result` colour at alpha 140;
   3. stock ticks: half-width `max(4, spacing*0.5)`, 2 px, the side's colour;
   4. marks:
      - a triangle for a stock (a buy below the bar pointing up, a sell above pointing down);
      - a diamond for an option;
      - filled when opening, hollow (no brush) when closing;
      - an expiry close is hollow with a dashed pen;
      - `ring`: an amber circle of radius `s+3`;
   5. the "+N" chips;
   6. labels, only when `!text_hover && spacing_ >= 7`:
      - in a 0.85× font, to the right of the mark;
      - skip a label that overlaps one already drawn (the card lists every fill);
   7. badges:
      - compute their geometry always; draw them only when the text setting is Always;
      - try, in order: further out past the bar's stack on that side (up to 3 steps of `line_h_+2`); beside the mark;
        the bar's other side at 8 px;
      - avoid the mark rectangles, the drawn labels and the badges already placed;
      - style: the theme's background at alpha 220, a 1 px border and text in the role colour.
5. **Log:**
   - `trades marks N links M badges K open J`, where J counts open trades drawn (stock lines plus option rings);
   - `trades layer z <z> opacity <o>`;
   - one line per drawn mark:
     `trade mark <trade> leg <leg> bar <i> <triangle|diamond> <filled|hollow|expiry> <buy|sell> <above|below> off <px> colour <#hex>`,
     then ` tick <price>`, ` ring` and ` outside` when they apply;
   - `trade more bar <i> <above|below> +<N>`.

**`render_y_axis`, pane 0.** Draw `trade_geo_.axis_tags` as amber tags with black text, in the last-price tag's style,
before the last-price tag.

**`trade_at(pos)`:**
- Return -1 unless `g.shown`.
- Otherwise return the nearest drawn mark with `distance - s <= 8`;
- else a link or open line within 5 px;
- else a badge whose rectangle contains `pos`;
- else -1.

**`mouseMoveEvent` and `leaveEvent`.**
- At the end of `mouseMoveEvent`: `h = (drag_ == None && tool_ == None) ? trade_at(pos) : -1`; when it differs, set
  `hover_ = h` and call `update()`, never `invalidate()`.
- `leaveEvent` sets `hover_ = -1`.

**`render_trade_hover(p)`.** Call it in `render_overlay` before the `!mouse_in_` return.
- Clear `overlay_log_` and `card_rect_`.
- Clip to pane 0 and apply the layer's opacity.
- Draw the hovered trade on top:
  - line halos: 5 px in the theme's background colour at alpha 150, then 2.5 px solid;
  - mark halos: the mark's colour at alpha 70, radius `s+4`;
  - its labels, at any spacing;
  - its badge, always.
- Then draw the card:
  - text from `trade_card_text(i)`: the builder's card, plus one note per outside mark,
    "Filled HH:mm ET, outside this chart's session";
  - background `label_bg` at alpha 240, white text, the title in bold, notes in amber;
  - place it at the pointer + (16, 16); flip it left or up when it would leave the plot; keep it inside pane 0's plot.
- Log `hover trade <i> labels <n> badge <0|1>` into `overlay_log_`.

### 2. Builder: `src/ui/chart_trades.{hpp,cpp}` (pure; add both to `swa_ui` in `src/CMakeLists.txt`)

```cpp
struct ChartTradesEnv {
    std::function<qint64(Millis)> to_ny;          // UTC to New York wall-clock ms (calendar zone, as trade_history_panel)
    std::function<Millis(const QDate&, int minute)> ny_time;  // trades::Env::ny_time
    bool intraday{true};                           // the chart's interval
    // Open figures (O8, D5): the portfolio row for broker/account/symbol, if any.
    std::function<const portfolio::PositionRow*(const QString& broker, const QString& account, const QString& symbol)> position;
};
chart::TradeOverlay chart_trades(const trades::ChartTrades& sel, const chart::TradesConfig& cfg, const ChartTradesEnv& env);
```

**Filters.** `cfg.stocks` and `cfg.options` choose which trades to keep. `cfg.lines` off: no links. The mode (Today or
All) is already applied by `for_underlying`.

**Marks.** One per `ChartLeg`, sorted by time.
- `time`: on an intraday chart the leg's time; otherwise `ny_time(leg.date, 12*60)`.
- `price`: the stock fill's price.
- `above`: for a stock, a sell; for an option, the trade is bearish (long put or short call), and then every mark of the
  trade is above.
- `ring`: an opening mark of an open option trade.
- `label`:
  - an option: `"<strike><right> ×<qty> @ <price>"`, e.g. "582C ×10 @ 3.10";
  - a stock: the quantity;
  - an expiry close: "Expired (est.)".
- `filled_et`: `to_ny(time)` as "HH:mm".

**Links.** One per `Trade::matches` entry, from the open leg's mark to the close leg's mark.

**Result colour.** Win, Loss or Scratch from the net for a closed trade; from `realised` for an open one.

**Badge.** For a closed trade only, at its last closing leg's mark. Text: `money(net) + " · " + hold_label(hold)`, with
these added:
- " ≈" when `fee_state` is Estimated;
- " · fees pending" when it is Pending.

`money` is in `ui/pnl_style.hpp`. CV4 expects "+$587.00 · 40m".

**Open line.** For an open stock trade: the FIFO average of what is still open. That is each opening leg's quantity
less what its matches closed, averaged by price. The line starts at the first opening leg.

**Card.**
- Title: `contract_label`, then " · Long/Short" with " call/put" for an option, then " · Closed/Open/Expired".
- Account: `paper_text(paper) · mask_account(account) · broker`.
- One row per fill: the New York time ("HH:mm:ss"), the side, the quantity, "@ price", and for an option either the
  underlying ("QQQ 631.87 last") or "— not recorded: no fresh quote".
  - Use "— recorded before this version" for an option fill dated before 2026-12-15 (C1's merge day). The journal can't
    tell the two cases apart. Record that rule in 0016.
- Figures: hold, gross, fees and net.
- An open trade's figures: the open quantity, the average price, and from the portfolio row the mark and unrealised
  P&L. With no row, or a row whose quantity differs from the journal's, show the journal's quantity and "—", and give
  the reason (D5).
- Notes: expired (estimated); the check (may be exercised, cash value unknown); fees pending.

**Root rule.** Switch the three UI copies of it to `market::symbology::root_underlying(root, is_stock)`:
`chart_window.cpp` `set_instrument`, `panels.cpp` `WatchlistPanel::chart_target` and `portfolio_panel.cpp`
`PortfolioPanel::chart_target`. Each currently strips every trailing digit. Pass `is_stock` as a master lookup.

### 3. `ChartWindow` (swa_ui)

**Building the layer.**
- `factory_setup`: add `{id "trades", kind Trades, name "Trades", icon "trades", z 110, config TradesConfig{}.to_json()}`.
- `next_z`: base 110 for Trades.
- Add a "trades" icon to `layer_icon` and `layer_icon_ids` (two small triangles).
- `load_layers_json`: after the chart-layer fallback, append the default Trades layer when there is none, shown; keep
  only the first when there are several.

**Fixed-layer rules.**
- `remove_layer` refuses Trades, as it refuses Chart and Volume.
- Layer manager row: no Duplicate or Delete for Trades; add "Settings…", which pops up the same menu as the toolbar
  button.

**The Trades button.**
- `tbtn("Trades", …)`, after `draw_btn_`, key `trades`:
  - add it to `toolbar_button()`'s map;
  - add it to `chart_toolbar_buttons()` in `ui/chart_prefs.cpp`, after "drawing".
- Fill the menu on `aboutToShow` from `fill_trades_menu(QMenu*)`:
  - "No SPY trades in DU•••123", disabled, when `on_symbol == 0` and the service is loaded;
  - Off / Today / All, exclusive (Off hides the layer);
  - the accounts, each "PAPER · DU•••123 · Alpaca";
  - Stock trades, Option trades and Lines;
  - Text: Always / Only on mouseover;
  - on Renko or Kagi, the modes are greyed and the note "Not shown on Renko or Kagi charts" is shown.
- Each choice is a `change([..]{ layer("trades")->config = …; })`, so it is an undo point.

**The account.**
- `trades_account_` is the saved key: the Setting `chart_trades_account`.
- Choosing one calls `ctx_.user->set_setting` and emits `trades_account_chosen(key)`.
- `MainWindow` connects that signal and calls `set_trades_account(key)` on every chart; it also does this in
  `new_chart_window` for new charts.
- Resolve the account with `trades::default_account(svc->accounts(), key)` (D2).

**The lease** (`trades::TradeHistoryService::Lease trades_lease_`).
- Hold it while the Trades layer is visible, `shown_in_workspace()` is true and `ctx_.trade_history` is set.
- `update_trades_lease()` sets it. Call it from showEvent, hideEvent, set_workspace and apply_layers.

**The rebuild** (`rebuild_trades()`).
- Run it on the service's `changed()`, on a symbol or interval change, on an account change and on a layer config
  change.
- Skip it when the key (symbol, account, config, intraday, `svc->generation()`) is unchanged, so dragging the opacity
  slider doesn't rebuild.
- Today's range is `from = trades::last_trading_date(svc->today(), svc->env())` and
  `through = trades::fill_date(env.now(), env)`. Don't use `through()`, which stops at the year end (0016 "For C3").
- Then call `for_underlying(svc->trades(), svc->fills(), in_.symbol(), account, mode, from, through)`, then
  `chart_trades`, then `view_->set_trade_overlay`.
- Keep the last `on_symbol` for the menu.

### 4. Tests: `tests/app/test_chart_trades.cpp`, tags `[chart][trades]`

- Write the 24 cases the plan lists (C3, item 5), using CV1 to CV4 from the appendix.
- Reuse `TradesRig` (`tests/app/trades_rig.hpp`) and the `UiRig` pattern in `test_trades_ui.cpp` for service-backed
  windows.
- For view-only cases, build a `TradeOverlay` by hand and check `render_log()`, `overlay_log()`, `trade_at()` and
  `trade_card_text()`.
- Mouse: send a `QMouseEvent(QEvent::MouseMove, …)` with `QApplication::sendEvent`, then `v.grab()`.
- Add the file to `tests/app/CMakeLists.txt`, and to `CLAUDE.md`'s list of test files (`trades_ui` is followed by
  `chart_trades`).

### 5. Smoke, documents and the PR

**Smoke.**
- Run `ShareWatchingApp.exe --demo --demo-trade-history --symbol DEMO1 --interval 5m --screenshot out.png --exit-after 15000`
  in a scratch `--data-dir`, once in the dark theme and once in the light one.
- The light theme is the `theme` Setting in that data dir's user db.
- Send both screenshots to the owner. They are C3's exit check.

**Documents.**
- `RUNTIME_MODEL.md`:
  - §1: `chart::TradeOverlay`;
  - §2: a row "Chart trade overlays", and the leases in the service's row;
  - §5: D12 "Trades (chart copy)".
- `orm.json`:
  - F22 gets `chart_trades_account`;
  - LayoutTemplate and Workspace data can hold a `trades` layer;
  - update `checked_against_commit`.
- 0016: "As built in C3", including the owner's "last" basis decision above and the "—" date rule.
- The plan's status line, which still says C2 is "built (to review)".
- `requirements-traceability.md`: a C3 row.
- `STATUS.md`: the C3 row.

**Commit, review and PR.**
- Commit `feat: trade entry and exit markers on charts`.
- Get a `code-reviewer` review and apply it.
- Mark this PR ready.
- Delete this handoff file.

## Gotchas

- **Building while the app runs.** If `ShareWatchingApp.exe` is running, `scripts\build-msvc.bat` fails linking it
  (LNK1104). Build only the tests with:

  ```bat
  call "%VCVARS%" >nul
  set PATH=%VSCMAKE%;%PATH%
  cmake --build build-msvc --target swa_tests ntf_tests
  ```

- `ctest` isn't on the Bash PATH. Run `build-msvc\bin\swa_tests.exe` with `QT_QPA_PLATFORM=offscreen`.
- **A known failure.** `test_trading_ui.cpp:1155` (the ticket's width, 570 against 555) fails on `main` too; nothing
  else fails.
- **CI.** macOS CI has been cancelled with no runner on nearly every run since 2026-12-14. Linux passes. Windows fails
  only on the test above.
- **Pull requests** go to the fork only: `gh pr create --repo msywensky/share-watching-app --base main`.
- **The owner's files.** Never commit `screenshot1.png` or `screenshot2.png` (untracked, the owner's).
