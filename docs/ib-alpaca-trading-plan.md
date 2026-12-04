# Plan: Replace EODHD with Interactive Brokers (and Alpaca data); add option chains, broker portfolio and single-leg trading

## Context

Share Watching App (SWA) is a Qt 6 / C++20 desktop charting app built over one weekend around EODHD
data. The owner does not want EODHD at all. They trade US stocks and, mostly, US equity options
through Interactive Brokers (IB) and Alpaca, and pay for SIP and OPRA data at both (fees waived for
volume). **The goal is to run on IB alone and cancel Alpaca if IB is good enough.** So IB is the
primary provider for everything, and Alpaca is added as a data source to compare against.

New capabilities wanted:

1. An **option chain** for a stock, with dropdowns for the **expiry** and for **how many strikes**.
2. **Select a contract and trade it**: single-leg **limit** and **market** orders only.
3. **Portfolio from the brokers only.** Manual transactions go away.

### Decisions already made by the owner

| Topic                | Decision                                                                                                                                                                            |
| -------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| EODHD                | Remove entirely (code, UI, docs, affiliate links)                                                                                                                                   |
| Markets              | US stocks/ETFs and US equity options only. No forex, crypto or non-US markets                                                                                                       |
| IB connection        | **Our own clean-room client** over `QTcpSocket`, written from IB's public protocol documentation. No IB SDK code in the repo (CONTRIBUTING: clean-room, permissive dependencies)    |
| Alpaca, this plan    | Stock history, live stocks and option-chain snapshots, plus an IB-vs-Alpaca comparison tool. **Alpaca orders and positions are a future phase; keep the interfaces ready for them** |
| Existing data        | **Start fresh.** New database files, no migration. User indicator scripts (`%APPDATA%/ShareWatchingApp/scripts`) are untouched                                                      |
| Portfolio            | **Broker only** (IB now, Alpaca later). Remove manual transactions, CSV and the cost-basis engine                                                                                   |
| Orders               | Single leg. Limit and market. Stop, stop-limit and brackets are a later phase                                                                                                       |
| IB market-data lines | Owner couldn't find the limit. The app learns it (see 3.2)                                                                                                                          |

### What the codebase gives us (from exploration)

- **Provider interfaces** in `src/market/market.hpp:37-65`: `IHistoryProvider`, `ISymbolProvider`, `ILiveProvider`. There is one global provider of each, wired in `src/app/main.cpp:164-220`. Implemented by the EODHD classes in `src/app/live.hpp` and by `demo::DemoMarket` (`src/demo/demo.*`).
- **`HistoryService`** (`src/history/history.cpp`):
  - The store read-through with coverage (`load()`, :825-1074), interval derivation (`choose_source` :188, `build` :610), placeholders (:725-812), and `refresh_tick` every 5 minutes for intraday. Reusable.
  - EODHD-specific parts: gap filler, free window, `backfill_from_eodhd`, `eodhd_published_until`, the unavailable-resolution mask, `no_trade`, and HTTP-status messages (:1028-1057).
- **Live path**: `hub::DataHub` demand priorities (`hub.hpp:178-185`) → `LiveCoordinator` (`live.cpp:497-566`, provider-neutral) → `ILiveProvider::set_demands`. Then `TradeTopic` → `LiveBarBuilder` (`history.cpp:1337`) writes provisional 1-minute bars, and `QuoteService` (:1393) publishes `SnapshotTopic`.
- **`SubscriptionAllocator`** (`eodhd.hpp:279-312`) is tied to EODHD streams. Its core loop (about 40 lines: sort by priority, fill capacity, overflow) is the pattern for IB market-data lines.
- **Store**: SQLite with versioned migrations (`src/store/db.cpp:145-161`, `PRAGMA user_version`). market.db is a rebuildable cache; demo already uses its own file (`market-demo.db`, `main.cpp:138`).
- **Instruments** are keyed `UNIQUE(code, exchange)`. `symbol()` returns `CODE.EXCH` and appears in about 73 call sites and about 20 `resolve()` sites. Saved data (watchlist, setups, workspace) stores the symbol string. There are no option fields.
- **UI patterns**:
  - Docks are made in `MainWindow::build_panels()` (`main_window.cpp:179-218`). New docks are re-docked automatically on restore (:675-687).
  - `remember_columns()` (`panels.cpp:166-191`) gives movable, saved columns.
  - Settings live in the user.db `setting` table.
  - Panels use `QTableWidget`.
- **Secrets**: `base::SecretStore` (Windows Credential Manager, `base.cpp:169-210`) is reusable for the Alpaca key.
- **Tests**: Catch2. `tests/app/test_app.cpp` (3285 lines) uses sentence-style names and tags. Fixtures: `TempStores`, `spin()`, fake providers, and UI tests through `QT_QPA_PLATFORM=offscreen`. There is no CI. CONTRIBUTING forbids recorded vendor responses: fixtures must be synthetic.
- `src/sources/sources.cpp` already has an Alpaca 1-minute bars request and parser (`parse_alpaca`). Move it into the Alpaca module; don't rewrite it.

---

## Target architecture

### Modules (`src/CMakeLists.txt`)

| Layer | Target                  | Change                                                                                                                               |
| ----- | ----------------------- | ------------------------------------------------------------------------------------------------------------------------------------ |
| L0    | `swa_base`              | Keep. `Instrument` gains option fields                                                                                               |
| L1    | `swa_hub`               | Remove `PlanTopic`, `BudgetTopic`, `FxTopic`, `GapTopic`; add the topics in "Hub topics" below                                       |
| L2    | `swa_store`             | New fresh schema (v1) for both databases                                                                                             |
| L3    | `swa_market`            | Provider interfaces (existing, plus `IOptionChainProvider`, `IBrokerAccount`, `IOrderRouter`); `UsCalendar`; generic `LineAllocator` |
| L3.5  | `swa_demo`              | US stocks only, plus a synthetic option chain and a synthetic broker (paper fills)                                                   |
| L3.5  | **`swa_ib`** (new)      | Wire protocol, `IbClient`, contract cache, pacer, IB providers, account, orders. Qt Network only                                     |
| L3.5  | **`swa_alpaca`** (new)  | Alpaca REST/WebSocket data providers (history, live, chain snapshot). Qt Network and WebSockets                                      |
| L4    | `swa_history`           | Strip the EODHD parts; provider-neutral errors                                                                                       |
| L4    | **`swa_options`** (new) | `OptionChainService` (expiries, strikes, contracts, centring, line demand)                                                           |
| L6    | `swa_portfolio`         | Rewritten as `BrokerPortfolioService` (no transactions, no FX)                                                                       |
| L6    | **`swa_trading`** (new) | `OrderService`: validation, safety limits, order state machine, audit log                                                            |
| L7    | `swa_ui`                | Option chain dock, order ticket, Orders dock, Brokers and Trading settings; remove the EODHD UI                                      |
| —     | removed                 | `swa_eodhd`, `swa_sources`, `swa_fx`                                                                                                 |

### New interfaces (in `src/market/market.hpp`)

```cpp
enum class FetchError { None, NotEntitled, UnknownSymbol, Pacing, Disconnected, NoData, Other };
struct FetchResult { QVector<BarRec> bars; FetchError error{FetchError::None}; QString message; };  // replaces HTTP-like status

class ILiveProvider {        // fx_pairs and set_gap_fill removed
    virtual void set_demands(const QVector<QPair<Instrument,int>>& instruments) = 0; };

class IOptionChainProvider {
    virtual void expiries(const Instrument& underlying, std::function<void(ChainSpec)> done) = 0;  // expiries, strikes, trading classes, multiplier
    virtual void contracts(const Instrument& underlying, QDate expiry, std::function<void(QVector<Instrument>)> done) = 0;
    virtual void snapshot(const QVector<Instrument>& contracts, std::function<void(QVector<OptionTick>)> done) = 0; };  // Alpaca: one call; IB: snapshot ticks

class IBrokerAccount {       // IB now; Alpaca in a future phase
    virtual QString broker_id() const = 0;   // "ib" | "alpaca" | "demo"
    virtual void start() = 0;                // positions, account summary, P&L and fills published on the hub
    virtual void stop() = 0; };

class IOrderRouter {
    virtual QString broker_id() const = 0;
    virtual void preview(const OrderRequest&, std::function<void(OrderPreview)> done) = 0;  // IB whatIf
    virtual OrderHandle place(const OrderRequest&) = 0;
    virtual void modify(const OrderHandle&, const OrderRequest&) = 0;  // price/quantity only
    virtual void cancel(const OrderHandle&) = 0;
    virtual void sync_open_orders() = 0; };   // after a reconnect
```

Each feature (stock history, live stocks, option chain) picks its provider by a setting: IB by default, Alpaca allowed for the first three. Account and orders use IB only in this plan.

- **Changing the stock-history provider takes effect on restart.** Each history provider has its own market database, and `InstrumentId` values only mean something inside one file. Leaving demo mode already works this way.
- Live-stock and option-chain providers can switch while running. They resolve instruments through the active master by ticker or OCC symbol.
- `swa_ui` never links `swa_ib` or `swa_alpaca`. Everything reaches the UI through `AppContext` slots typed with the `swa_market` interfaces, wired in `main.cpp`. That includes a `CompareService` holding two `IHistoryProvider*` and two `IOptionChainProvider*` for the Phase 7 tool.

### Hub topics (`src/hub/hub.hpp`)

- **Keep**: `TradeTopic`, `QuoteTopic` (IB will now publish bid/ask), `LiveBarTopic`, `SnapshotTopic`, `FeedStatusTopic`, `LiveSymbolsTopic`, `LiveMutedTopic`.
- `QuoteSnapshot` gains `bid`, `ask`, `bid_size` and `ask_size`. `QuoteService` subscribes to `QuoteTopic` as well as `TradeTopic`.
- **Add**:
  - `OptionTickTopic{instrument}`: `OptionTick{bid, ask, last, volume, open_interest, iv, delta, gamma, theta, vega, model_price, und_price, time, snapshot}`
  - `BrokerStatusTopic{broker}`: `{state, accounts, paper flag per account, server_version, lines_used, lines_capacity, message}`
  - `PositionsTopic{broker}`
  - `AccountSummaryTopic{broker, account}`: net liquidation, cash, buying power, maintenance margin, day/unrealised/realised P&L
  - `OrdersTopic{broker}`
  - `ExecutionsTopic{broker}`
- **Demand priorities**: `Chart=1, Chain=2, Watchlist=3, Portfolio=4`. Remove `Fx`, `Delayed`, `GapFill`.

### Fresh schema (new files: `market-ib.db`, `market-alpaca.db`, `market-demo.db`, `user2.db`; old files left untouched)

There is one market database per history provider, following the existing demo pattern. Data from
two providers is never mixed in one cache.

```sql
-- market-*.db v1
instrument (id INTEGER PK, symbol TEXT NOT NULL UNIQUE COLLATE NOCASE,      -- "AAPL" or compact OCC "AAPL261218C00250000"
  kind TEXT NOT NULL,                     -- 'stock' | 'etf' | 'option'
  name TEXT, primary_exchange TEXT, currency TEXT DEFAULT 'USD',
  underlying_id INTEGER REFERENCES instrument(id), expiry TEXT, strike REAL, opt_right TEXT,   -- 'C' | 'P'
  multiplier REAL NOT NULL DEFAULT 1, con_id INTEGER, trading_class TEXT, min_tick REAL,
  market_rule_id INTEGER,                 -- the SMART entry of IB's comma-separated marketRuleIds (else primary exchange, else first)
  chain_fetched_at INTEGER,               -- options: when this expiry's contracts were last fetched (reused within the trading day)
  session_regular TEXT,                   -- per-contract override from ContractDetails.liquidHours, e.g. '0930-1615'
  earliest_t INTEGER,                     -- reqHeadTimestamp result (replaces the "unavailable" mask)
  listing_source TEXT, delisted INTEGER DEFAULT 0, synthetic INTEGER DEFAULT 0, fetched_at INTEGER)
INDEX instrument_chain ON instrument(underlying_id, expiry)
instrument_fts USING fts5(symbol, name, content='instrument', content_rowid='id')   (+ triggers, as today)
bar                                -- as today minus adj_c (bars are split-adjusted at source; no local adjustment)
coverage, negative_cache           -- unchanged definitions
-- underlying_id is bound as NULL (never 0) when there is no underlying; foreign keys are on (db.cpp:96).
-- Inserting an option upserts its underlying stock first (also for positions arriving before the stock is known).
calendar_day (date TEXT PK, open_min INTEGER, close_min INTEGER, source TEXT)   -- IB-observed hours overriding the rules
-- dropped: exchange, split, dividend, no_trade, api_usage

-- user2.db v1
setting, watchlist, watch_item(symbol), workspace, script, trusted_plugin, layout_template   -- unchanged definitions
order_log (id INTEGER PK, broker TEXT, account TEXT, order_ref TEXT UNIQUE, broker_order_id INTEGER, perm_id INTEGER,
  symbol TEXT, side TEXT, qty REAL, type TEXT, limit_price REAL, tif TEXT, status TEXT, submitted_at INTEGER,
  updated_at INTEGER, detail_json TEXT)        -- local audit trail of every order this app sent
-- dropped: portfolio, txn
```

### `Instrument` (`src/base/types.hpp`)

- `code` holds the ticker or the compact OCC symbol.
- `exchange` becomes the calendar key, `"US"` or `"USOPT"`, and is no longer displayed.
- New fields: `kind`, `primary_exchange`, `underlying` (id), `expiry` (`QDate`), `strike`, `right`, `multiplier`, `con_id`, `trading_class`, `min_tick`, `market_rule_id`.
- `symbol()` returns `code`. **The whole string is the symbol**: no splitting on `.`, so `BRK.B` and `BF.B` work.
- The canonical form is `BRK.B` (as Alpaca and the Nasdaq Trader CQS column use). Unit-tested mapping helpers convert it to IB's `BRK B` (`swa_ib`) and to the Nasdaq Trader ACT forms (parser).
- Drop `country`, `isin`, `figi`, `cusip`.
- Helpers: `is_option()`, `occ_padded()` (IB `localSymbol` form), `display_name()` (e.g. "AAPL 18 Dec 26 250 C").

---

## Phase 1: Remove EODHD, the gap filler, FX and non-US code; new schema; US-only demo

Goal: the app builds and runs in `--demo` with no EODHD, forex or sources code, on the new schema
and instrument model. All remaining tests pass.

1. **Delete**:
   - `src/eodhd/`, `src/sources/`, `src/fx/` and their CMake targets.
   - From `src/app/live.*`: `Eodhd*Provider`, `PlanMonitor`, `ExchangeDetailsLoader` (keep `LiveCoordinator`).
   - `resources/aliases.json`.
   - Before deleting `src/sources`, move `parse_alpaca` and its request builder into a holding file (`src/alpaca/alpaca_bars.{hpp,cpp}`, not yet built), for Phase 7.
2. **`main.cpp`**:
   - Remove `--eodhd`, `--api-key-env`, `--check-plan` and `--base`, the key and plan logic (:106-136, :183-256, :384-407), and `SourceManager` (:156-160, :312-320).
   - Keep `--demo`.
   - Add placeholders for `--ib` and `--alpaca`; Phases 3 and 7 fill them in.
3. **`AppContext`**: drop `planner`, `sources`, `fx`, `request_api_key` and `open_data_sources`. Add slots for the broker and order services, null until later phases.
4. **UI**:
   - Remove the "EODHD API key…", "Data sources…" and "Get EODHD" menus, the budget and plan status labels (`main_window.cpp:59-123, :367-396`), and `apply_plan` and the plan lock-outs (`chart_window.cpp:1044-1067`, `panels.cpp:148-163`, `dialogs.cpp:252`).
   - Remove `ApiKeyDialog`, `DataSourcesDialog`, `TransactionDialog`, `PortfolioSettingsDialog` and the Settings "Data" tab EODHD fields.
   - Remove the gap-key prompts in `chart_window.cpp:918-958, :1969-1985`.
   - Remove the base-currency mode: `CurrencyMode`, `SeriesKey::fx`, the chart toggle, the watchlist base mode, and read-only drawings in base mode (`chart_view.cpp:1761`).
   - The About text names IB and Alpaca, with "not affiliated" lines.
5. **History**:
   - Remove `gap_filler_`, `free_window_`, `backfill_from_eodhd`, `eodhd_published_until`, `eodhd_backfilled_until`, `recent_gap_start`, `set_intraday_available`, the unavailable mask, `write_no_trade` use and `kBarPending` placeholders. Without publication lag, every past slot inside final coverage is either a bar or _missing_.
   - Replace the HTTP-status messages with `FetchError` messages.
   - Keep `rebuild_instrument` and `reload_instrument`.
   - Remove `DelayedBarBuilder` (`history.hpp:218`, `main.cpp:171,198`) and `BarSeries::session_so_far` (`types.hpp:119-123`, `chart_view.cpp:207`).
   - **Adjustment**: remove `AdjustMode` from `SeriesKey`, `ChartConfigDialog` (`dialogs.cpp:562,652`), `ChartWindow` (`chart_window.hpp:193`) and `IndicatorHost` (`indicators.cpp:68-88`, fixed to split-adjusted), and remove `apply_splits` and `apply_dividend_adjustment`. Bars arrive split-adjusted from both IB and Alpaca. Dividend adjustment is a possible future feature (IB `ADJUSTED_LAST`).
   - **`QuoteService::watch()`**: keep opening the D1 series for stocks (session OHLC, previous close). For options, never open history; take the previous close from tick 9. Otherwise IB's historical pacing would be used up by watched contracts.
   - **`LocalApi` and Tools → Data Browser**: slim down to `eod`, `intraday`, `search` and `coverage`. Remove `real_time`, `exchange_symbol_list`, `splits` and `div` (`history.cpp:1487-1621`, `dialogs.cpp:1274`).
6. **Bar status bits**: remove `kBarNoTrade`, `kBarPending`, `kBarDelayed`, `kBarAuction` and the alt-source bits and helpers (`types.hpp:72-85`, `types.cpp:109-119`). Keep the values of the bits that remain. Also clean up their rendering and tooltips, including the EODHD "(delayed …)" string, in `chart_view.cpp:172, 1619-1640`.
7. **Store**: write the fresh v1 schemas above. Delete the old migration lists and the alt-bar, `no_trade`, split, dividend and `api_usage` functions. Add the new database file names.
8. **Market**:
   - Remove `from_details`, `set_details_wanted` and the non-US `builtin_sessions`.
   - Keep `"US"` (09:30-16:00 regular, 04:00-20:00 extended, America/New_York).
   - Add `"USOPT"` (09:30-16:00, no extended hours, overridable per contract through `session_regular`).
   - Add **`UsCalendar`**: NYSE holiday rules for New Year's Day (Saturday not observed back to Friday), MLK Day, Presidents' Day, Good Friday (Easter computus), Memorial Day, Juneteenth (from 2022), Independence Day, Labor Day, Thanksgiving and Christmas, with the Saturday→Friday and Sunday→Monday observance rules. 13:00 early closes: 3 July when a weekday (or the preceding Thursday rule), the day after Thanksgiving, and 24 December. A table of special closures (e.g. 2012-10-29/30, 2018-12-05, 2025-01-09). `calendar_day` rows override the rules (Phase 3 fills them from IB).
   - `InstrumentMaster`: drop aliases and `exchange_symbols` and simplify `resolve()` to a ticker or OCC lookup. Replace `ensure_exchange_master` with `ISymbolProvider::refresh_master()`.
9. **Portfolio**: delete `portfolio::compute`, transactions, CSV and splits. Leave `PortfolioPanel` showing "Connect a broker" until Phase 5.
10. **Demo**:
    - Keep DEMO1, DEMO2 and DEMOETF (US). Drop the LSE, XETRA, CC and FOREX specs and the `FxTopic` publishing.
    - Publish `QuoteTopic` bid/ask (spread about 1 tick).
    - Default watchlist seeds: `AAPL, MSFT, SPY, QQQ` live; `DEMO1, DEMO2, DEMOETF` in demo (`panels.cpp:295-301`).
11. **Tests**:
    - Delete the cases for eodhd, plan, WebSocket, sources, FX, delayed bars and pending slots (the exploration list: `test_app.cpp` :170, 182, 237, 397, 842, 1119, 1179, 1530-1737, 1869, 1989, 2190-2351, 2402, 2505-3058).
    - Remove `FxService` from the fixtures that only built it as a dependency.
    - Re-point missing-slot tests to the "US" calendar.
    - **Budget for wide fixture churn.** Changing `symbol()` from `CODE.EXCH` to `CODE` touches many surviving tests: layout templates, watchlists, chart windows, the live coordinator and calendars all use `.US`, `LSE`, `XETRA`, `CC` and `FOREX`.
    - New tests:
      - `UsCalendar` holidays and early closes for 2016-2027, against hand-written expected dates.
      - Schema creation.
      - OCC encode/decode round-trip.
      - `resolve("AAPL")`, `resolve("BRK.B")` and `resolve("AAPL261218C00250000")`.
      - The `underlying_id` NULL binding.
12. **Docs**:
    - Rewrite `docs/decisions/0009-…` as the accepted record of this plan.
    - Mark 0007 superseded, and the publication-lag, `no_trade` and calendar parts of 0008 superseded.
    - Remove EODHD from the README, NOTICE, THIRD_PARTY_NOTICES and `.github/FUNDING.yml` (affiliate link).
    - Update `requirements-traceability.md`.
    - Delete the `aliases.json` bundle comment and install step (`src/CMakeLists.txt:72`).
13. **Logging**:
    - Add `APCA-API-KEY-ID` and `APCA-API-SECRET-KEY` header patterns to `base::redact()` (`base.cpp:82-98`).
    - Add `base::mask_account(QString)` → `DU•••123`, used for every account number in logs. `add_secret()` doesn't fit account numbers: it ignores strings shorter than 6 characters and redacts the whole value.

**Exit criteria**:

- `cmake --build build` is clean.
- `ntf_tests` and `swa_tests` pass.
- `ShareWatchingApp --demo --symbol DEMO1 --screenshot p1.png` shows a chart, watchlist and indicators.
- `grep -ri eodhd src tests resources` finds nothing.

---

## Phase 2: Clean-room IB client (`src/ib/`)

All of it is written from IB's public documentation (TWS API reference, message and error tables).
Nothing is copied from IB's SDK. Unit tests use a scripted fake server; no recorded IB traffic.

| File                     | Responsibility                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| ------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ib_wire.{hpp,cpp}`      | Framing. 4-byte big-endian length prefix; fields are NUL-terminated ASCII. `FieldWriter` and `FieldReader` (int, double, `Decimal` as a string to `double`, bool, empty = unset, `DBL_MAX`/`INT_MAX` sentinels for unset). Handshake: `"API\0"` + length-prefixed `"v<min>..<max>"`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| `ib_client.{hpp,cpp}`    | `QTcpSocket` on the GUI thread (matches deviation 0002: network on the GUI thread, never blocking).<br>Connect, then version negotiation, `startApi(clientId)`, then wait for `nextValidId` and `managedAccounts`.<br>Request-id allocator. Dispatch table from incoming message id to a typed callback.<br>Reconnects with back-off (1, 2, 5, 10, 30 s, then every 30 s) and a heartbeat (`reqCurrentTime` every 30 s; 10 s with no reply means reconnect).<br>Publishes `BrokerStatusTopic{"ib"}`                                                                                                                                                                                                                                                                                               |
| `ib_messages.{hpp,cpp}`  | Encoders and decoders for only the messages we use. **Out**: reqMktData/cancel, reqMarketDataType, reqHistoricalData/cancel, reqHeadTimestamp, reqContractDetails, reqMatchingSymbols, reqSecDefOptParams, reqMarketRule, reqPositions, reqAccountSummary/cancel, reqPnL, reqPnLSingle, reqExecutions, reqAllOpenOrders, reqIds, placeOrder, cancelOrder, reqCurrentTime. **In**: tickPrice, tickSize, tickString, tickGeneric, tickOptionComputation, tickSnapshotEnd, marketDataType, error, nextValidId, managedAccounts, contractDetails(+End), historicalData(+End), headTimestamp, symbolSamples, securityDefinitionOptionParameter(+End), marketRule, position(+End), accountSummary(+End), pnl, pnlSingle, execDetails(+End), commissionReport, openOrder(+End), orderStatus, currentTime |
| `ib_errors.{hpp,cpp}`    | Maps error codes to `FetchError`, broker state or order state, and to user text. Covers at least: 1100/1101/1102 (connectivity), 2104/2106/2158 (data farm OK, informational), 502/504 (not connected), 101 (max tickers), 162 (historical data error or pacing), 165, 200 (no security definition), 201/202 (order rejected or cancelled), 321 (request validation, e.g. read-only API), 354 (not subscribed), 10167/10168 (delayed data), 10197 (competing live session), 399 (order warning). **Each code is checked against IB's published list while implementing**                                                                                                                                                                                                                          |
| `ib_pacer.{hpp,cpp}`     | Outgoing message bucket at 45 per second (IB's limit is 50).<br>Historical queue with priorities (the old `eodhd::Priority` semantics move to `market::RequestPriority`). Rules: no identical request within 15 s; no more than 5 requests per contract per 2 s; at most 60 per rolling 10 minutes; at most 40 open at once.<br>Error 162 with a pacing message triggers a 60 s back-off and a re-queue                                                                                                                                                                                                                                                                                                                                                                                           |
| `ib_contracts.{hpp,cpp}` | Resolves an `Instrument` to a contract with `reqContractDetails` (`STK`/`SMART`/`USD` with `primaryExch`; `OPT` by OCC `localSymbol`). Caches `con_id`, `min_tick`, `market_rule_id`, `trading_class`, `liquidHours` and `timeZoneId` into the `instrument` row. Requests to the same contract while one is in flight are merged                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |

**Server version**: negotiate a **narrow** range, ideally a single version.

- It must support `Decimal` sizes, UTC `endDateTime` and every message above, and sit below IB's protobuf transition.
- That keeps the `serverVersion >= X` field branches in `placeOrder`, `openOrder`, `contractDetails` and `execDetails` to one known layout.
- Require a modern TWS/Gateway (10.19 or later; the exact minimum is fixed from IB's docs).
- The pinned version and the minimum TWS build go into 0009.
- If IB later requires protobuf, add it then (protobuf is BSD-3, which is allowed).

**Connection settings**: host (127.0.0.1), port (7497 = TWS paper; 7496 TWS live; 4002/4001
Gateway), client id (default 17), auto-connect on start. The Settings → Brokers page shows the
TWS-side requirements: _Enable ActiveX and Socket Clients_ on, _Read-Only API_ off (only for
trading), 127.0.0.1 trusted.

**Tests** (`[ib]`):

- A `FakeIbServer` built on `QTcpServer` speaks the framing with hand-written scripted replies.
- Cases: handshake and version negotiation; framing over split and merged TCP reads; decoding unset sentinels; reconnect after the server drops; heartbeat timeout; error routing by request id; pacer rules (15 s identical, 60/10 min, 162 back-off) with an injectable clock.

**Exit criteria**: tests pass. `ShareWatchingApp --ib` against TWS **paper** connects and logs the server version and accounts. The status bar shows "IB: connected · paper DU•••123".

---

## Phase 3: IB stock data (history, live, symbols, calendar)

1. **`IbHistoryProvider : IHistoryProvider`**
   - `fetch(in, iv, from, to)` becomes `reqHistoricalData(end=to, duration, barSize, whatToShow, useRTH=0 for stocks / 1 for options, formatDate=2)`. Bars outside `[from, to)` are trimmed.
   - `endDateTime` is always sent as **UTC `yyyyMMdd-HH:mm:ss`**.
   - `whatToShow` is TRADES for stocks. For options, `SeriesKey` gains a price source, TRADES or MIDPOINT. Option charts have a TRADES/MIDPOINT toggle, and MIDPOINT is offered automatically, clearly labelled, when TRADES comes back empty (common on illiquid strikes).
   - Interval sizes: 1m → "1 min", 5m → "5 mins", 1h → "1 hour", 1d → "1 day".
   - Starting `max_range_days`: M1 = 7, M5 = 30, H1 = 180, D1 = 3650. Tuned against TWS; error 162 "too large" halves the segment.
   - `reqHeadTimestamp` runs once per instrument and is stored in `instrument.earliest_t`. Ranges before it are recorded as covered and empty, so they are never requested.
   - Daily bars come back as `yyyyMMdd`. Map them with `MarketCalendar::daily_bar_time`.
   - The newest bars are provisional, as today (`kFinaliseMs`).
   - **Splits**: we expect IB TRADES history to be split-adjusted (to verify). When a series is opened, and on the first daily refresh each day, re-fetch the **newest stored final daily bar** for its exact date, wherever that date falls, and compare closes. A ratio beyond 1% clears that instrument's bars and coverage and calls `rebuild_instrument`. `fetch_splits` is removed from the interface.
   - **RTVolume caveat** (recorded in 0009): `233` is sampled (about 250 ms) and misses some odd-lot prints. Live 1-minute bars are approximate and stay `kBarProvisional` until the 5-minute historical refresh replaces them.
2. **`market::LineAllocator`** replaces `SubscriptionAllocator`:
   - `update(demands, capacity)` returns granted and overflow.
   - Stable priority order, with hysteresis: a holder keeps its line unless a strictly higher-priority demand needs it.
   - Pinned entries for the visible option chain.
3. **`IbLiveProvider : ILiveProvider`**
   - Granted instruments get `reqMktData` (generic ticks `233` RTVolume for stocks).
   - Published as `TradeTopic` (from RTVolume) and `QuoteTopic` (bid/ask ticks), so `LiveBarBuilder` and `QuoteService` work unchanged.
   - Overflow instruments get one-off snapshots, rotated every 15 s, marked `stale`/"snapshot". **Snapshot requests always send an empty generic tick list.** IB refuses snapshots with generic ticks (error 321). Values a snapshot doesn't carry (e.g. open interest) show "—".
   - **Capacity**: setting `ib_market_data_lines` (default 100), editable in Settings → Brokers (e.g. after buying a Quote Booster). The status bar shows "lines 64/100".
   - **Reallocating**: send all `cancelMktData` first, wait about 200 ms, then send the new `reqMktData`.
   - **Learning from error 101**: lower the capacity for this session at once. Persist the lower value only when no cancels went out in the previous 1 s (so a transient 101 during churn doesn't ratchet it down), and never persist below 10.
   - Entitlement: 354 or 10167 falls back to `reqMarketDataType(3)` (delayed) for that instrument and shows "delayed" in `FeedStatusTopic`.
4. **Symbols**
   - The master list comes from Nasdaq Trader's public symbol directory (`nasdaqlisted.txt`, `otherlisted.txt`), downloaded on first run and then daily. Parse pipe-delimited rows; skip test issues; ETF flag → `kind`.
   - Typed search: local FTS first, then `reqMatchingSymbols` (1 per second) for misses.
   - Contracts are resolved lazily (Phase 2 contract cache).
   - _Check the files' terms of use during Phase 3. Fallback: IB search only._
5. **Calendar**: on first contract resolution each day, parse `ContractDetails.liquidHours` for SPY. Upcoming days that disagree with `UsCalendar` are written to `calendar_day` (source "ib") and logged.
6. **Measure, then decide** (record results in 0009):
   - Does IB omit empty intraday bars? If yes, the "runs under 15 minutes are quiet" rule applies to all stock intervals.
   - Volume units (compare a known day's volume; check `ContractDetails` size multiplier).
   - Maximum durations per bar size.
   - Split adjustment.
7. **Tests**:
   - `FakeIbServer` scripts for history segmentation, trimming, head timestamp, the pacing back-off and the 162 halving.
   - `LineAllocator` hysteresis and capacity learning from 101.
   - Live ticks into TradeTopic, QuoteTopic and then 1-minute bars.
   - Nasdaq file parser on a synthetic sample.
   - `calendar_day` override.

**Exit criteria**:

- Against TWS paper: AAPL 1m, 5m, 1h and 1d charts load with extended hours.
- Reopening a chart sends zero historical requests.
- The watchlist streams live.
- Exceeding the capacity shows snapshot rows rather than errors.

---

## Phase 4: Options (instruments, chain service, Option Chain window)

1. **`IbOptionChainProvider`**
   - `expiries()` uses `reqSecDefOptParams(underlying conId)`, filtered to exchange SMART.
     - If there is more than one trading class, the window shows a class selector.
     - It defaults to the class whose name matches the underlying ticker and whose multiplier is 100, never the alphabetically first. That avoids adjusted classes such as `AAPL1`.
   - `contracts(expiry)` sends one `reqContractDetails` with `OPT`, the expiry, and strike and right left blank. That returns every contract for the expiry (300–600 on SPY, QQQ or NVDA, taking seconds). Each is upserted with OCC symbol, `con_id`, `min_tick`, `market_rule_id` and `liquidHours`.
     - Results are cached by `(underlying, expiry)` with `chain_fetched_at` and reused within the trading day.
     - Expiry changes are debounced by 250 ms. A response for an underlying or expiry the user has already left is dropped.
   - `snapshot()` requests snapshot ticks with **no** generic ticks (error 321). They still deliver tickPrice, tickSize and tickOptionComputation.
   - Generic ticks for **streaming** option contracts: `100,101,106` (open interest via generic 101 → tick sizes 27/28). _Verify against TWS in this phase._ Snapshot-only rows show OI as "—".
   - Greeks and IV come from `tickOptionComputation` (model). Bid/ask/last from tickPrice. Prior close (tick 9) gives the change.
2. **`OptionChainService`** (`swa_options`)
   - Holds the underlying, expiry, strike count and centre.
   - **Centre** is the strike closest to the underlying's last price (`SnapshotTopic`). Re-centres when the price moves more than 1 strike for 10 s, or when the user presses _Centre_.
   - Visible contracts = strike count × 2 (call and put). Registers `Chain` demand with pinning. Overflow goes to snapshot rotation.
   - Publishes rows as `OptionTickTopic`.
3. **Option Chain dock** (`option-chain-panel`, View menu, docked by default as a tab beside Portfolio):
   - **Toolbar**:
     - Symbol box with link-group selector (follows linked charts, like `ChartWindow::link_group`).
     - **Expiry dropdown**: every listed expiry as "Fri 18 Dec 2026 · 14d · M". M = monthly (third Friday), W = weekly. Expired ones are hidden.
     - **Strikes dropdown**: 6, 10, 16, 20, 30, 40, All. Default 10; the last choice is remembered.
     - _Centre_ button, underlying last/change, and "streaming N · snapshot M".
   - **Table**: calls on the left, strike in the middle, puts on the right.
     - Default columns per side: Bid, Ask, Last, Volume, OI, IV, Delta.
     - Optional columns: Gamma, Theta, Vega, Change, Mid.
     - Columns are movable and remembered (`remember_columns`).
     - In-the-money cells are shaded, with a separator line at the underlying price.
   - **Interaction**:
     - Double-click Bid opens the ticket as **Sell** at the bid; Ask opens it as **Buy** at the ask.
     - Context menu: Buy…, Sell…, Chart contract, Add to watchlist.
     - Row selection shows the contract in a footer ("AAPL 18 Dec 26 250 C · ×100").
   - **"All" strikes on IB**: rows beyond the line capacity are snapshot-only and refresh in rotation, with a visible note.
4. **Options elsewhere**:
   - Watchlist accepts OCC symbols (and "Add to watchlist") and has optional IV and Delta columns. Option rows never open history (see the Phase 1 `QuoteService` change).
   - Charts open option contracts: TRADES bars, `USOPT` session or the contract's `session_regular`. **No _missing_ placeholders for options**; empty slots are compressed as quiet.
   - Expired contracts show stored bars only.
5. **Demo**: synthetic chains for each demo underlying. Weekly and monthly expiries for 8 weeks; strikes every 1/2.5/5 depending on price. Black-Scholes prices and greeks on the underlying's existing `price_at()` path (`demo.cpp:226`), with bid/ask spreads, so the chain works offline.
6. **Tests**:
   - OCC symbol generation.
   - Expiry labels (monthly detection, days to expiry across DST).
   - Centring and re-centre debounce.
   - Strike-count window at both ends of the strike list.
   - Line pinning and overflow to snapshot.
   - UI test: the dock shows 2 × N rows with the expected columns in demo; double-click Ask opens a Buy ticket at the ask.

**Exit criteria**:

- In demo and on TWS paper, the AAPL chain loads for a chosen expiry.
- Strike count and expiry change live.
- Greeks, IV and OI fill in.
- Charting a contract works.

---

## Phase 5: Broker portfolio (IB)

1. **`IbAccount : IBrokerAccount`**
   - Sources (chosen to respect IB's subscription limits):
     - `managedAccounts` for the account list.
     - `reqPositions` for positions and average cost in every account. This feeds the "All" view.
     - `reqAccountUpdates(account)` for the **selected** account. One stream gives `updatePortfolio` (market price, market value, average cost, unrealised and realised P&L per position) and the account values. IB allows only one account at a time; changing the selector switches it.
     - **One** `reqAccountSummary` subscription with all tags (IB allows 2 across all clients). Cancelled on disconnect.
     - `reqPnL(account)` for daily P&L.
     - `reqPnLSingle` for per-position day P&L, capped at 50 subscriptions. Beyond that the Day P&L column shows "—" with a tooltip.
     - `reqExecutions` on connect, then `execDetails` and `commissionReport` live.
   - Publishes `PositionsTopic`, `AccountSummaryTopic` and `ExecutionsTopic`.
   - **Paper vs live comes from the account ID only**, never from the port.
     - Paper is `DU…` or `DF…` (to confirm while implementing).
     - If a live ID is seen on a paper port (7497/4002), or a paper ID on a live port (7496/4001), trading is **refused** with a loud warning.
     - The flag is shown everywhere.
2. **`BrokerPortfolioService`** (`swa_portfolio`, rewritten)
   - Merges brokers (Alpaca later) and accounts.
   - Uses IB's values as reported. No local cost-basis computation and no FX. If an account's base currency isn't USD, values are shown in that currency, labelled.
   - Option average cost from IB is per contract (already × multiplier); divide by the multiplier for the per-share display.
3. **PortfolioPanel** (rewritten)
   - Account selector (All / each, with a PAPER badge).
   - Summary: Net liq, Cash, Buying power, Day P&L, Unrealised, Realised, Maint. margin.
   - **Positions** columns: Symbol, Description, Type (Stock/Call/Put), Expiry, Strike, Qty, Avg cost, Last, Mkt value, Unrealised, Unrealised %, Day P&L, Realised, % of net liq. Movable columns; the existing Unrealised % colouring is reused.
   - **Fills** tab: today's and recent executions with commission.
   - Context menu: Chart, Add to watchlist, **Close position…** (opens the ticket with the opposite side and the full quantity), **Trade…**.
4. **Tests**: scripted positions, summary and P&L into the panel (offscreen); option multiplier display; account filter; reconnect re-subscribes.

**Exit criteria**: on TWS paper, positions and the account summary match TWS's Portfolio window; fills appear when an order fills in TWS.

---

## Phase 6: Single-leg trading (limit and market)

1. **`OrderRequest`**: broker, account, instrument, side (BUY/SELL), quantity, type (LMT/MKT), limit price, TIF (**DAY only** in this phase), `order_ref` (a UUID; also sent to IB as `orderRef`).
2. **`IbOrderRouter : IOrderRouter`**
   - Order ids come from `nextValidId`, then are incremented locally (`reqIds` on reconnect). **Previews use up an id too.**
   - `preview` sends `placeOrder` with `whatIf=true`. The `OrderState` gives initial and maintenance margin change, equity with loan, and min/max commission. `DBL_MAX` fields (common outside hours or on paper) are treated as unset and shown as "N/A"; they don't fail the preview.
   - `place`, `modify` and `cancel`.
   - **Modify** re-sends the **complete** last-sent order under the same id (`OrderService` keeps the full last `OrderRequest`). `totalQuantity` is the total (filled + remaining): the new total must be greater than the filled quantity, and the field reads "Total quantity (X already filled)".
   - Status comes from `orderStatus`/`openOrder`, mapping PendingSubmit, PreSubmitted, Submitted, PendingCancel, Cancelled, ApiCancelled, Filled and Inactive to app states.
   - `sync_open_orders` (`reqAllOpenOrders`) runs after every reconnect.
   - Orders entered in TWS appear read-only (only the app's client id can modify them).
3. **`OrderService`** (`swa_trading`)
   - **State machine**: Draft → Previewed → Submitting → Working (Pending/PreSubmitted/Submitted) → PartiallyFilled → Filled | Cancelled | Rejected | **Unknown**.
   - No acknowledgement within 10 s means _Unknown_. Unknown orders are reconciled by `order_ref` through `sync_open_orders` and executions, and **never re-sent automatically**.
   - Every transition is written to `order_log`.
   - **Safety**:
     - Trading is **off** by default. It is enabled per account in Settings → Trading, and live accounts need a separate checkbox from paper accounts.
     - Per-order limits: maximum quantity (default 10 contracts / 500 shares) and maximum notional (default $10,000), editable in Settings. Above them, the ticket refuses the order and links to the setting.
     - **Notional**: limit orders use quantity × limit × multiplier. Market orders use the ask (buy) or bid (sell), falling back to last or mid. **With no fresh quote, a market order is refused**, so the notional check can't be bypassed with zero or NaN.
     - **Risk-reducing orders** (same instrument, opposite side, quantity no more than the current position) may exceed the quantity and notional limits after an explicit warning, so a position opened elsewhere can always be closed.
     - Option quantities must be whole contracts of at least 1. Share quantities must be whole numbers in this phase.
     - Limit price must sit on the contract's tick ladder (`reqMarketRule(market_rule_id)` gives the price-tiered increments). The ticket uses a `QDoubleSpinBox` subclass whose `stepBy()` follows the rule's tiers.
     - A warning, needing explicit acknowledgement, when the limit is more than 5% through the opposite side of the market.
     - **Market orders**: regular session only. For options, a warning showing the bid/ask spread, with an extra acknowledgement when the spread is over 10% of the mid.
     - The same order (instrument, side, quantity, price) within 5 s asks before sending.
     - Logs mask account numbers (last 3 characters). Order data goes only to the broker.
4. **Order Ticket dialog**
   - Account (combo with a PAPER/LIVE badge).
   - Contract (read-only, with live bid/ask/mid).
   - Side, with "opens"/"closes"/"adds" shown from the current position.
   - Quantity (contracts or shares, × multiplier shown).
   - Type: Limit / Market. Limit price spin box stepping by tick, with Bid / Mid / Ask buttons. TIF: DAY.
   - **Preview** (whatIf): estimated cost (quantity × price × multiplier), commission range, margin change, buying power after, and warnings.
   - **Submit** opens a separate confirmation dialog. It summarises everything, with the account and its LIVE (red) or PAPER (blue) status at the top, and needs an explicit "Place order" click. There are no hot keys or one-click orders.
   - Entry points: the option chain (Phase 4), the Watchlist and chart context menus "Trade…", and Portfolio "Close position…".
5. **Orders dock** (`orders-panel`)
   - Tabs: Working, Filled, Cancelled/Rejected (today).
   - Columns: Time, Account, Symbol, Side, Qty, Type, Limit, Status, Filled, Avg fill, Commission, Source (this app / TWS).
   - Actions: Modify (price/quantity) and Cancel. _Cancel all working_ per account asks for confirmation.
   - **Refresh** button (`sync_open_orders`), also run when the dock is shown. `reqAllOpenOrders` is a one-off snapshot, so orders placed in TWS later only appear on refresh.
6. **Demo broker**: `DemoBroker : IBrokerAccount, IOrderRouter`. Paper fills: limit orders fill when the synthetic bid/ask crosses the limit; market orders fill at the ask (buy) or bid (sell). It feeds positions, summary and fills, so the whole trading UI runs offline and in tests.
7. **Tests**:
   - State machine (every IB status, partial fills, Unknown → reconciled).
   - Safety rules (each refusal and warning), including:
     - market-order notional with no quote (refused);
     - a risk-reducing close above the limits (allowed after the warning);
     - a live account on a paper port (refused).
   - Modify on a partially filled order (total-quantity rule, full order re-sent).
   - `whatIf` with `DBL_MAX` fields.
   - Tick-ladder validation and the spin box stepping across a tier boundary.
   - Duplicate guard.
   - The confirmation dialog is required: no order goes out without it, checked through the router fake.
   - `order_log` contents.
   - A UI flow in demo: chain → ticket → preview → confirm → fill → position appears → Close position.

**Exit criteria**:

- On **TWS paper**: buy 1 option contract with a limit order; modify it; cancel it; buy at market during RTH; close the position.
- Every state is shown correctly, `order_log` matches, and TWS shows the same orders.
- Live accounts stay unavailable until explicitly enabled.

---

## Phase 7: Alpaca data and the IB-vs-Alpaca comparison

1. **`swa_alpaca`**
   - Key ID and secret go in `SecretStore` (`alpaca_key_id`, `alpaca_secret`). Settings → Brokers → Alpaca has a feed choice (default `sip`).
   - **`AlpacaHistoryProvider`**: stock bars with `feed=sip&adjustment=split`, paged (`page_token`). It uses its own `market-alpaca.db`.
     - It reuses `parse_alpaca` from the old `sources.cpp`, **saved in Phase 1 before `src/sources` is deleted**, and generalised.
     - Take the bar length from the `SourceInterval` (not a fixed 1 minute); map daily timestamps through `daily_bar_time`.
     - **Don't drop** the in-progress bar (the old `finish_bars` did). `HistoryService` marks it provisional.
   - **`AlpacaLiveProvider`**: the SIP WebSocket (trades and quotes) into `TradeTopic`/`QuoteTopic`. The line capacity is high (the plan allows it).
   - **`AlpacaOptionChainProvider`**: option-chain snapshots (OPRA feed) filtered by expiry, strike range and type. It follows `next_page_token` (at most 100 contracts per page) until done, then fills `OptionTickTopic` (snapshot, refreshed every 5 s while visible).
   - Symbols and calendar (`/v2/assets`, `/v2/calendar`) are used only as cross-checks in the compare tool.
   - Rate limiting uses a token bucket at the plan's published limit.
2. **Provider selection**: Settings → Brokers → "Use for": stock history / live stocks / option chain, each IB or Alpaca. Defaults are all IB. Account and orders: IB (Alpaca later).
3. **Tools → Compare data sources…**
   - **History**: pick a symbol, interval and range; fetch from both into memory (not into the caches). Report bars missing on each side, OHLC differences beyond 1 tick, volume difference %, timestamp alignment, and request time.
   - **Live**: for N symbols over M minutes, trade-arrival lag (provider timestamp to receipt), update rate and quote gaps.
   - **Chain**: one expiry side by side, showing:
     - bid/ask/IV/delta differences, missing contracts and refresh latency;
     - **greeks/IV completeness** (% of strikes with valid IV and delta on each side);
     - **IB line pressure** (contracts streaming vs rotated as snapshots during the comparison).
   - The tool runs through the provider-neutral `CompareService` in `AppContext`.
   - "Copy report" puts a Markdown summary on the clipboard. This report is the evidence for cancelling Alpaca.
4. **Tests**: paging and parsing on synthetic JSON; WebSocket auth and subscription with a local `QWebSocketServer` fake (as `FakeWsServer` does today); compare-report maths on synthetic bar sets.

**Exit criteria**: switching the providers each way works without mixing caches. The comparison report runs for AAPL 1m over 5 days and for one AAPL expiry chain.

---

## Future phases (not in this plan, but kept possible)

- **Alpaca parity**: `AlpacaAccount : IBrokerAccount` and `AlpacaOrderRouter : IOrderRouter`. The interfaces, `order_log.broker`, and the broker selector in the ticket and Portfolio are built for this.
- Stop, stop-limit and bracket orders; GTC and outside-RTH; multi-leg (IB BAG / Alpaca mleg).
- Several chain windows; IV and greeks exposed to NTF indicator scripts.
- macOS/Linux secrets (QtKeychain behind `SecretStore`).

## Verification (overall)

- **Every phase**: `cmake --build build`; `build\bin\ntf_tests.exe`; `build\bin\swa_tests.exe` (offscreen); `ShareWatchingApp --demo` smoke test with `--screenshot`.
- **Live checks** against **TWS or IB Gateway paper** (port 7497/4002): the checklist in each phase's exit criteria. Never against a live account until Phase 6 is accepted.
- **Recorded in 0009 during the work**: chosen server-version range, IB error codes used, measured max durations, the empty-bar behaviour, volume units, split-adjustment confirmation, and the OI tick behaviour.
- **Commits**: one or more per phase. Each passes the tests and has a DCO sign-off.

## Risks and things to verify

| Risk                                                                                             | Mitigation                                                                                                |
| ------------------------------------------------------------------------------------------------ | --------------------------------------------------------------------------------------------------------- |
| IB protocol drift (protobuf)                                                                     | Cap the negotiated max version; add protobuf when needed; minimum TWS/Gateway version documented          |
| Claims about IB behaviour (split-adjusted TRADES, empty bars, OI ticks, volume units, durations) | Explicit measurement steps in Phases 3–4; behaviour depends on results recorded in 0009                   |
| Unknown market-data line limit                                                                   | Learned from error 101; snapshots for overflow; usage shown in the status bar                             |
| IB daily restart, competing session (10197)                                                      | Reconnect with back-off; clear status; orders reconciled after reconnect                                  |
| Sending a wrong or duplicate order                                                               | Trading off by default, paper first, limits, confirmation dialog, no automatic re-send, `order_log` audit |
| Nasdaq Trader file terms or format changes                                                       | Parser tolerant to added columns; fallback to IB search only                                              |
| Very wide chains on IB ("All")                                                                   | Snapshot rotation, marked as such. The compare tool shows whether this is good enough to drop Alpaca      |

---

## Feedback on the review (`docs/plan-review-ib-alpaca-trading.md`)

The review is accurate and useful. I checked its codebase references against what exploration
found, and they match: `LocalApi`, `AdjustMode`, `DelayedBarBuilder`, `session_so_far`,
`QuoteService::watch` opening D1 series, `redact()`, and `db.cpp` foreign keys. I accepted almost all
of it and changed the plan above. Where I differ or add a caveat:

| Review item                            | Response                                                                                                                                                                                                                                                    |
| -------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 2.1 LocalApi / Data Browser            | **Accepted.** Slimmed to eod, intraday, search and coverage in Phase 1                                                                                                                                                                                      |
| 2.2 AdjustMode / `adj_c`               | **Accepted.** Removed. Dividend adjustment noted as a future option through IB `ADJUSTED_LAST`, since the owner may want total-return charts later                                                                                                          |
| 2.3 Leftover EODHD artefacts           | **Accepted.** All three added to Phase 1                                                                                                                                                                                                                    |
| 2.4 QuoteService pacing for options    | **Accepted, with a nuance.** Stocks keep opening the D1 series: it also supplies session OHLC and is one request per symbol per day once cached. Only options skip it. `QuoteSnapshot` gains bid/ask                                                        |
| 2.5 Dotted tickers                     | **Accepted.** No `.` splitting; mapping helpers in `swa_ib` and the Nasdaq parser. The exact ACT/CQS forms are confirmed from the file spec when writing the parser                                                                                         |
| 2.6 `underlying_id` FK                 | **Accepted.** NULL binding; underlying upserted first                                                                                                                                                                                                       |
| 2.7 Provider switch vs InstrumentId    | **Accepted.** Stock history switch takes effect on restart; live and chain switch while running                                                                                                                                                             |
| 2.8 Layering for Compare               | **Accepted.** `CompareService` in `AppContext`; `swa_ui` never links `swa_ib`/`swa_alpaca`                                                                                                                                                                  |
| 2.9 Redaction / masking                | **Accepted.** Alpaca header patterns plus `base::mask_account()`                                                                                                                                                                                            |
| 2.10 Test churn                        | **Accepted.** Called out in Phase 1                                                                                                                                                                                                                         |
| 3.1 Narrow server version              | **Accepted in principle.** I haven't put in the review's example numbers (`v176..178`, TWS 10.19+). They need checking against IB's current docs and changelog before pinning, so the plan says "narrow, ideally single, fixed from docs, recorded in 0009" |
| 3.2 Snapshot + generic ticks (321)     | **Accepted.** Snapshots always send an empty generic tick list; OI shows "—"                                                                                                                                                                                |
| 3.3 Error 101 ratchet                  | **Accepted.** Cancel-then-settle, no persisting during churn, floor of 10, user-editable setting. I lower capacity for the session immediately, since that's harmless, and only guard _persisting_ it                                                       |
| 3.4 Historical details                 | **Accepted** (UTC `endDateTime`, newest-stored-bar split check, MIDPOINT toggle for options, RTVolume caveat). MIDPOINT means `SeriesKey` gets a price-source field, kept to options                                                                        |
| 3.5 Big contract bursts, trading class | **Accepted.** Debounce, per-day cache, stale-response drop, default class = ticker-named ×100 class                                                                                                                                                         |
| 3.6 `marketRuleIds` list               | **Accepted.** Parse the SMART entry                                                                                                                                                                                                                         |
| 3.7 Account subscription limits        | **Accepted, going a bit further.** Switched the per-position source to `reqAccountUpdates` for the selected account. One account summary subscription; `reqPnLSingle` only for day P&L, capped at 50                                                        |
| 4.1 Paper/live from account ID only    | **Strongly agree.** This was a real safety bug in my plan. Port is now only used to detect a mismatch, which refuses trading. The `DF` paper prefix is to be confirmed while implementing                                                                   |
| 4.2 Market-order notional              | **Accepted.** Priced from the opposite side; refused with no fresh quote                                                                                                                                                                                    |
| 4.3 Closing above limits               | **Accepted.** Risk-reducing orders allowed past the limits after a warning, rather than only linking to Settings, so the user can always flatten                                                                                                            |
| 4.4 Modify semantics                   | **Accepted.** Full order re-sent; total quantity must exceed filled                                                                                                                                                                                         |
| 4.5 whatIf quirks                      | **Accepted** (id consumed, `DBL_MAX` treated as N/A)                                                                                                                                                                                                        |
| 4.6 Quantity and tick-ladder spin box  | **Accepted.** Shares are also whole numbers in this phase (fractional shares belong with Alpaca parity)                                                                                                                                                     |
| 4.7 TWS-entered orders                 | **Accepted.** Refresh button plus a sync when the dock is shown. I chose not to default to client id 0 (which would stream TWS orders automatically): it binds manual TWS orders to the app, which is surprising. Could be an opt-in setting later          |
| 5.1 `parse_alpaca` generalisation      | **Accepted.** Plus a Phase 1 step to keep the code before `src/sources` is deleted, which the review implied but didn't state                                                                                                                               |
| 5.2 Alpaca chain paging                | **Accepted**                                                                                                                                                                                                                                                |
| 5.3 Extra compare metrics              | **Accepted** (greeks/IV completeness, IB line pressure)                                                                                                                                                                                                     |
| 6 Housekeeping                         | **Accepted.** 0009 becomes "accepted" in Phase 1; the `aliases.json` bundle step is removed; DCO already in Verification                                                                                                                                    |

### Points the review didn't raise that I'd still flag to the owner

- **The IB claims to verify all sit in Phases 3–4**, before any trading code depends on them: split-adjusted TRADES, empty-bar behaviour, OI ticks, volume units, maximum durations, and the paper prefixes. Both the review and the plan hedge on these, so the measurements matter.
- **Phase 6 is the only phase that can lose money.** I suggest the owner signs off on it separately after a paper-trading run, before live accounts can be enabled at all.
