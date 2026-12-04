# Review: Plan for IB + Alpaca Migration, Option Chains, Broker Portfolio & Single-Leg Trading

Reviewed plan: `docs/ib-alpaca-trading-plan.md`  
Reviewed against: current repository (`main` @ `7e25c80` + untracked `docs/decisions/0009-ib-and-alpaca-replace-eodhd.md`)

---

## 1. Overall Assessment

The plan is solid, realistic, and well-aligned with the existing architecture:

- **Clean phasing with verifiable exit criteria.** Removing EODHD/FX/sources first while keeping `--demo` green gives a clean baseline before adding network protocol and trading code.
- **Respects repo constraints.** Clean-room IB client over `QTcpSocket` avoids TWS API licence issues (`CONTRIBUTING.md`), keeps network async on the GUI thread (ADR 0002), and keeps synthetic-only test fixtures.
- **Strong trading safety defaults.** Trading off by default, paper-first, `whatIf` preview, mandatory confirmation dialog, no hot-keys, `Unknown` state with no automatic re-send, and local `order_log` audit trail are the right foundations for real-money orders.
- **Clear decision framework.** Separating `market-ib.db` and `market-alpaca.db` and building a Markdown-exporting comparison tool directly serves the goal of deciding whether Alpaca can be cancelled.

Below are concrete gaps, codebase mismatches, IB/Alpaca protocol traps, and safety edge cases to resolve before or during implementation.

---

## 2. Codebase Mismatches & Phase 1 Gaps

### 2.1 `LocalApi` and Tools → Data Browser are not mentioned
- `src/history/history.hpp:269`, `src/history/history.cpp:1487-1621`, `src/ui/dialogs.cpp:1274`, `src/app/main.cpp:150`
- `LocalApi` exposes EODHD-shaped methods (`eod`, `intraday`, `real_time`, `exchange_symbol_list`, `search`, `splits`, `div`, `coverage`), and Tools → Data Browser calls it.
- The plan drops `exchange`, `split`, and `dividend` tables from `market-*.db` without saying what happens to `LocalApi` and Data Browser.
- **Recommendation:** Decide in Phase 1 to either slim `LocalApi` down to `eod`, `intraday`, `search`, `coverage` (and update Data Browser accordingly) or remove it if no longer needed.

### 2.2 `AdjustMode` (`Raw` / `Split` / `SplitDividend`) and `bar.adj_c` are left dangling
- `src/base/types.hpp:41,66,100,133`, `src/history/history.cpp:706,917`, `src/indicators/indicators.cpp:68-88`, `src/ui/dialogs.cpp:562,652`, `src/ui/chart_window.hpp:193`
- The plan removes `fetch_splits` and drops `split`/`dividend` tables because IB TRADES and Alpaca (`adjustment=split`) already deliver split-adjusted bars.
- However, `AdjustMode` is still in `SeriesKey`, `ChartConfigDialog`, `ChartWindow`, and `IndicatorHost` (mapped to `trading::data::Adjustment`). Leaving it in place turns `Split` / `SplitDividend` in the UI into silent no-ops.
- **Recommendation:** In Phase 1, remove the adjustment selector from `ChartConfigDialog` (or fix it to `AdjustMode::Split` since bars are split-adjusted), drop `apply_splits` / `apply_dividend_adjustment` from `HistoryService`, and remove `adj_c` from the new `bar` table schema.

### 2.3 Remaining EODHD artifacts not listed in Phase 1
- `history::DelayedBarBuilder` (`src/history/history.hpp:218`, `src/app/main.cpp:171,198`) — only existed for EODHD's delayed REST snapshots. Remove in Phase 1.
- `BarSeries::session_so_far` (`src/base/types.hpp:119-123`, `src/chart/chart_view.cpp:207`) — only existed for EODHD's unpublished intraday gap. Remove in Phase 1.
- `src/chart/chart_view.cpp:172,1619-1640` — still references `kBarPending`, `kBarDelayed`, `kBarAuction`, and the hardcoded string `"(delayed: EODHD Live (Delayed) quotes)"`. Must be cleaned up in Phase 1 for `grep -ri eodhd src` to pass.

### 2.4 `QuoteService::watch()` will hammer IB historical pacing if used for options
- `src/history/history.cpp:1401-1424`
- Currently, `QuoteService::watch(in)` opens a `D1` `HistoryService` series for every watched instrument (to get `previous_close` and session OHLC) and only subscribes to `TradeTopic` (not `QuoteTopic`).
- `hub::QuoteSnapshot` (`src/hub/hub.hpp:53-62`) does not currently carry `bid`/`ask`.
- **Problem:** When options are added to the Watchlist (Phase 4) or if `QuoteService` is used for option contracts, opening `D1` history per option will burn through IB's 60-requests/10-minute historical limit and produce frequent error 162s on illiquid contracts.
- **Recommendation:**
  1. Extend `QuoteSnapshot` with `bid`, `ask`, `bid_size`, `ask_size`, and subscribe `QuoteService` to `QuoteTopic` as well as `TradeTopic`.
  2. For options (or when `reqMktData` already supplies prior close via tick 9), skip opening `D1` history in `QuoteService::watch()`.

### 2.5 Ticker dots (`BRK.B`) and `InstrumentMaster::resolve()`
- `src/market/market.cpp:266-286` currently splits symbols on `.` (`CODE.EXCH`).
- US equities include dotted symbols (`BRK.B`, `BF.B`), and providers disagree on representation:
  - Canonical / Alpaca: `BRK.B`
  - IB TWS contract `symbol`: `BRK B` (space)
  - Nasdaq Trader `otherlisted.txt`: `CQS Symbol` uses `BRK.B` while `ACT Symbol` uses `BRK.B` or `BRK/B` depending on column.
- **Recommendation:** Phase 1's `resolve()` must treat the whole string as the symbol (no `.` splitting). Add a small, unit-tested symbol-mapping helper in `swa_ib` (`BRK.B` ↔ `BRK B`) and in the Nasdaq Trader parser.

### 2.6 Foreign key constraint on `instrument.underlying_id`
- `src/store/db.cpp:96` enables `PRAGMA foreign_keys=ON`.
- In the proposed `market-*.db` schema, `underlying_id INTEGER REFERENCES instrument(id)` will reject `0` if `Instrument::underlying` defaults to `0` and is bound as an integer instead of `NULL`.
- Also, in Phase 5 (`reqPositions`), an option position may arrive before its underlying stock is in `market-ib.db`.
- **Recommendation:** Bind `NULL` whenever `underlying == 0`, and ensure `upsert_instrument` (or the IB contract resolver) upserts the underlying stock row first when inserting an option contract.

### 2.7 Switching history providers at runtime vs `InstrumentId` locality
- The plan specifies one SQLite cache per history provider (`market-ib.db`, `market-alpaca.db`) AND a Settings → Brokers selector to switch stock history between IB and Alpaca (Phase 7).
- Currently, `MarketStore` is opened once in `main.cpp:138` and passed by reference (`store::MarketStore&`) to `MarketCalendar`, `InstrumentMaster`, `HistoryService`, `LiveBarBuilder`, etc. Moreover, `InstrumentId` is a SQLite autoincrement PK local to each `.db` file, so IDs in `market-ib.db` and `market-alpaca.db` will not match.
- **Recommendation:** State explicitly in the plan that **changing the stock history provider takes effect on restart** (just like leaving demo mode does today), while live stocks and option chain providers can switch live because they key off `Instrument::code` / OCC symbol.

### 2.8 `swa_ui` layering vs Phase 7 Compare tool
- `src/CMakeLists.txt:45-47` currently links `swa_ui` against `swa_eodhd` and `swa_sources`. Removing those restores clean layering (`swa_ui` depends only on `swa_market`, `swa_options`, `swa_portfolio`, `swa_trading`).
- In Phase 7, **Tools → Compare data sources…** needs to query both IB and Alpaca simultaneously into memory.
- **Recommendation:** Expose a provider-neutral `CompareService` (or a pair of `IHistoryProvider*` / `IOptionChainProvider*` slots) via `AppContext` wired in `main.cpp`, so `swa_ui` never links `swa_ib` or `swa_alpaca`.

### 2.9 Logging redaction for Alpaca headers and IB account numbers
- `src/base/base.cpp:82-98`: `redact()` masks `api_token=`, `Authorization: Bearer`, and `g_secrets`.
- Alpaca sends credentials in `APCA-API-KEY-ID` and `APCA-API-SECRET-KEY` headers. Registering both with `base::add_secret()` covers their values, and adding those two header regexes to `redact()` is cheap defense-in-depth.
- `add_secret()` ignores strings shorter than 6 characters (`base.cpp:84`) and replaces matches with `<redacted>`, whereas Phase 6 wants account numbers masked to the last 3 characters (`DU•••123`). Add an explicit `base::mask_account(const QString&)` helper rather than relying on `add_secret()`.

### 2.10 Test suite impact in Phase 1
- Changing `Instrument::symbol()` from `CODE.EXCH` to `CODE` will affect significantly more cases in `tests/app/test_app.cpp` than just the deleted EODHD/FX tests (e.g., layout templates, watchlists, chart windows, live coordinator, and calendar tests all use `.US`, `LSE`, `XETRA`, `CC`, `FOREX`). Budget time in Phase 1 for updating those existing assertions.

---

## 3. IB Wire Protocol & Market-Data Risks (Phases 2–5)

### 3.1 Pin a narrow server version in `ib_client` instead of a wide range
- `placeOrder`, `openOrder`, `contractDetails`, and `execDetails` each have dozens of `serverVersion >= X` conditional wire fields in the TWS protocol.
- Supporting a wide `min..max` version range multiplies branching and wire-framing bugs.
- **Recommendation:** Negotiate a narrow range (or a single well-documented version, e.g. `v176..178`, just below IB's protobuf transition) that supports `Decimal` sizes and all needed messages, and require a modern TWS/Gateway (e.g. 10.19+). Document the exact pinned version in ADR 0009.

### 3.2 `reqMktData` snapshots forbid generic ticks (Error 321)
- Phase 4 says overflow option rows use `reqMktData(..., snapshot=true)`, and earlier mentions generic ticks `100,101,106`.
- **IB API trap:** Calling `reqMktData` with `snapshot=true` AND a non-empty `genericTickList` is rejected by TWS with **error 321** ("Snapshot market data subscription is not applicable to generic ticks").
- **Recommendation:** Ensure snapshot requests always pass an empty `genericTickList = ""`. Note that option snapshots on IB still return `tickPrice`, `tickSize`, and `tickOptionComputation` (greeks/IV), though open interest may not arrive on snapshot-only rows—handle missing OI gracefully (`—`).

### 3.3 Error 101 capacity learning can ratchet downward on churn
- Phase 3 #3: "On error 101, set capacity to lines in use − 1, persist it, and re-allocate."
- **IB API trap:** When switching option expiries or scrolling strikes, the app cancels N lines and subscribes N new lines in quick succession. TWS can process the new `reqMktData` before finishing the `cancelMktData` accounting and emit a transient error 101. Persisting `lines_in_use - 1` immediately will permanently shrink the saved capacity over time.
- **Recommendation:**
  1. Send all `cancelMktData` calls first and wait a short settle window (e.g., 150–250 ms) before sending new `reqMktData` calls when reallocating a large batch.
  2. Do not persist a lower capacity if cancels were sent within the last ~1 second, and enforce a sensible floor (e.g., never auto-persist below 10).
  3. Expose the `ib_market_data_lines` setting in Settings → Brokers so the user can reset or raise it manually (e.g., after buying a Quote Booster).

### 3.4 `reqHistoricalData` details to lock down
- **UTC `endDateTime` format:** Modern TWS (10.19+) deprecates local-timezone `endDateTime` strings and expects UTC `yyyyMMdd-HH:mm:ss` (hyphen, no timezone suffix).
- **Split-detection heuristic (Phase 3 #1):** Comparing "the last 5 stored daily closes" misses a split that occurred >5 trading days ago on a symbol the user hasn't opened in a few weeks. Instead, compare the **newest stored final daily bar** (on whatever date it falls) against the freshly fetched daily bar for that exact date.
- **Option historical bars (`whatToShow`):** `TRADES` on illiquid option strikes frequently returns empty/error 162. Consider falling back to `MIDPOINT` (labelled clearly on the chart) or letting the user toggle `TRADES` / `MIDPOINT` for option charts.
- **RTVolume (`233`) caveats:** IB's `RTVolume` is sampled (~250 ms) and omits some odd-lot prints, so live 1-minute bars built from it are approximate until the 5-minute historical refresh overwrites them. This is fine given the existing `kBarProvisional` design, just worth noting in ADR 0009.

### 3.5 `reqContractDetails` burst size and trading-class defaults (Phase 4)
- Calling `reqContractDetails` with blank strike/right for an active expiry on SPY, QQQ, or NVDA returns 300–600 contracts and can take several seconds; rapid expiry switching can trigger IB throttling.
- **Recommendation:** Debounce expiry dropdown changes (250 ms), cache fetched contracts in `market-ib.db` keyed by `(underlying_id, expiry)` with `fetched_at` (reuse within the same trading day), and drop stale responses if the user switched underlying/expiry mid-flight.
- When `reqSecDefOptParams` returns multiple trading classes (e.g. `AAPL` vs adjusted `AAPL1`, or `SPX` vs `SPXW`), default to the standard `multiplier == 100` class matching the underlying ticker (not alphabetically first, which could pick an adjusted class).

### 3.6 `market_rule_id` is a comma-separated list in IB `ContractDetails`
- Phase 2/4 schema stores `market_rule_id INTEGER`.
- In TWS `ContractDetails`, `marketRuleIds` is a **comma-separated string** parallel to `validExchanges` (e.g. `"26,26,26,26"`), not a single integer.
- **Recommendation:** Explicitly parse the entry matching `SMART` (or `primaryExchange`, falling back to the first valid integer) when populating `instrument.market_rule_id`.

### 3.7 `reqPnLSingle` & `reqAccountSummary` concurrency limits (Phase 5)
- IB limits concurrent `reqAccountSummary` subscriptions (2 across all clients) and `reqPnLSingle` subscriptions (throttled when a user holds dozens of option positions).
- **Recommendation:** Consider whether `reqAccountUpdates` (which delivers `updatePortfolio` with `marketPrice`, `marketValue`, `averageCost`, `unrealizedPNL`, and `realizedPNL` for all positions in an account in one stream) is simpler for single-account setups, or cap/throttle `reqPnLSingle` subscriptions when position count is high.

---

## 4. Trading & Safety Review (Phase 6)

### 4.1 Paper vs Live account classification must never trust port alone
- Phase 5 #1 says: `Paper accounts are flagged from the "DU" account prefix or a paper port.`
- **Safety risk:** If a user accidentally configures live TWS to listen on port 7497 (or connects to a live Gateway on a custom port), checking `|| is_paper_port` would mislabel a **LIVE** (`U...`) account as **PAPER**!
- **Recommendation:** Classify strictly from the account ID (`account.startsWith("DU") || account.startsWith("DF")`), and **refuse trading (with a loud warning)** if a live account ID is observed on a standard paper port (`7497` / `4002`) or a paper account ID on a live port (`7496` / `4001`).

### 4.2 Notional limit check for market orders
- Market orders have no limit price. If notional is computed as `qty * limit_price * multiplier`, it could evaluate to `0` or `NaN` and bypass the `$10,000` notional limit.
- **Recommendation:** Compute market-order notional from `ask` (BUY) or `bid` (SELL), falling back to `last`/`mid`. If no fresh quote is available, **refuse the market order** rather than bypassing the notional check.

### 4.3 Closing positions vs max-quantity / max-notional limits
- If a user holds 15 contracts (e.g., opened in TWS) and SWA's per-order cap is 10 contracts, clicking **Close position…** would be refused by the quantity limit—trapping the user from flattening risk.
- **Recommendation:** Either allow strictly risk-reducing orders (same symbol, opposite side, `qty <= abs(current_position)`) with an explicit warning, or clearly surface a one-click link to adjust the limit in Settings.

### 4.4 IB `modify` semantics on partially filled orders
- In IB, modifying an order via `placeOrder` with the same `orderId` requires re-sending the **complete** `Order` object, and `totalQuantity` is the **total** quantity (filled + remaining), not just the remaining quantity.
- **Recommendation:** Store the full last-sent `OrderRequest` in `OrderService`, validate `new_qty > filled_qty`, and label the Modify dialog field "Total quantity (X already filled)".

### 4.5 `whatIf` preview quirks
- Calling `placeOrder` with `whatIf=true` consumes an `orderId` (increment `nextValidId` for previews just like real orders).
- Outside market hours or on some paper accounts, IB returns `DBL_MAX` (`1.7976931348623157E308`) for margin/commission fields in `OrderState`. Treat `DBL_MAX` as unset (`kNaN`) and display `"N/A"` rather than failing the preview.

### 4.6 Option quantity validation & tick-ladder spinbox
- Validate that option quantities are strictly positive integers (`>= 1`, whole contracts), even though `order_log.qty` is `REAL` for future Alpaca fractional shares.
- Because IB option market rules are price-tiered (e.g. `< $3.00` in `$0.01`/`$0.05` increments, `>= $3.00` in `$0.05`/`$0.10`), the ticket's limit-price spinbox needs a custom `QDoubleSpinBox` subclass whose `stepBy()` consults the contract's `MarketRule` tiers.

### 4.7 TWS-entered orders after connect
- `reqAllOpenOrders()` is a one-time snapshot, not a live subscription for new orders placed in TWS later (unless `clientId == 0` with `reqAutoOpenOrders`).
- **Recommendation:** Add a manual **Refresh** button in the Orders dock (calling `sync_open_orders()`) so the user can pull in orders placed in TWS without reconnecting.

---

## 5. Alpaca & Comparison Tool (Phase 7)

### 5.1 Reusing `parse_alpaca` requires generalization
- `src/sources/sources.cpp:426-443` currently hardcodes `minute_bar(...)` (`t_end = t + 60000`) and calls `finish_bars()` (`sources.cpp:69`), which drops any bar where `b.t_end > now`.
- **Fix when moving to `swa_alpaca`:**
  1. Pass the bar duration (`SourceInterval`) so `t_end` is set correctly for 5m, 1h, and 1d (and map daily bar timestamps via `MarketCalendar::daily_bar_time`).
  2. Do not drop the current in-progress bar (`b.t_end > now`); let `HistoryService` mark it `kBarProvisional` as it does for IB.

### 5.2 Alpaca option-chain snapshots are paginated
- Phase 7 says: "One request fills the whole chain into `OptionTickTopic`."
- Alpaca's `/v1beta1/options/snapshots/{underlying}` returns at most 100 contracts per page with `next_page_token`. For `"All"` strikes on AAPL/SPY (often 150–300+ contracts per expiry), `AlpacaOptionChainProvider` must follow `next_page_token` until exhausted.

### 5.3 Additional metrics for the Compare tool
- Since the explicit goal is deciding whether IB is good enough to cancel Alpaca, add two option-specific metrics to the Markdown report:
  1. **Greeks/IV completeness:** % of strikes with valid IV and Delta on IB vs Alpaca.
  2. **IB line-limit pressure:** how many visible contracts were streaming vs snapshot-rotated during the chain comparison.

---

## 6. Minor Housekeeping

- **`docs/decisions/0009-ib-and-alpaca-replace-eodhd.md`** is currently untracked in git and still lists the answered "Open questions" (clean-room vs SDK, single-leg vs spreads, order types). Update it to `Status: accepted` with the owner's decisions before or at the start of Phase 1.
- **`src/CMakeLists.txt:72`**: Update the bundle comment referencing `aliases.json` once `resources/aliases.json` is deleted.
- **DCO sign-off**: Remember `git commit -s` on every commit per `CONTRIBUTING.md`.
