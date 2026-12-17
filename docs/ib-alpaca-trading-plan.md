# Plan: Replace EODHD with Interactive Brokers (and Alpaca data); add option chains, broker portfolio and single-leg trading

## Context

Share Watching App (SWA) is a Qt 6 / C++20 desktop charting app built over one weekend around EODHD
data. The owner does not want EODHD at all. They trade US stocks and, mostly, US equity options
through Interactive Brokers (IB) and Alpaca, and pay for SIP and OPRA data at both. **The long-term goal is to run
on IB alone and cancel Alpaca if IB is good enough.** (Phase 9's comparison was dropped on 2026-12-15: see there.) So IB is
the primary provider for everything, and Alpaca is added as a data source to compare against.

**Build order: Alpaca data comes first.** The owner also runs the app on a Linux machine where they
don't run TWS or IB Gateway, so Alpaca is the data provider there. Alpaca is also the simpler
provider (JSON over REST and WebSocket, and `parse_alpaca` already exists). Building it first tests
the provider-neutral layer from Phase 1 against real data before the clean-room IB work. It also
gives a working app (charts, watchlist, option chain) early, and an Alpaca baseline for the IB
measurements in Phases 5–6.

> **Open decision for the owner:** Alpaca trading is now built (the Alpaca plan, phases A0 to A3, pending the
> owner's paper checks), so Linux can place, amend and cancel through Alpaca. The question is narrower: whether
> IB order routing is still needed on Linux. The alternatives are for the Linux app to reach TWS or Gateway on the
> Windows machine, or to run IB's Linux x64 build of TWS or Gateway locally. The IB API connection is unencrypted plain TCP, and a TWS
> trusted-IP entry is not encryption, so a remote connection needs a protected transport (e.g. an SSH
> tunnel to loopback) and is **data-only by default** (see Phase 4). Phase 9's compare report was dropped on
> 2026-12-15: this choice alone decides when the Alpaca data plan can be cancelled (Phase 9).
>
> **The Mac mini doesn't have this problem**: TWS and IB Gateway run natively on macOS (Apple Silicon),
> so the Mac connects to IB on loopback and gets full IB data and trading, like Windows.
>
> **No comparison thresholds:** Phase 9 was dropped on 2026-12-15, so no thresholds are agreed or collected.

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
| Alpaca, this plan    | Stock history, live stocks and option-chain snapshots (the IB-vs-Alpaca comparison tool was dropped on 2026-12-15: Phase 9). **Built before IB** (Phases 2–3). Alpaca account and positions (A1), contract lookups (A2) and stock orders on paper (A3) are built; see `docs/alpaca-trading-plan.md`. The interfaces were kept ready, and the shared changes this needed are listed under "Future phases" |
| Platforms            | Windows, Linux and macOS (the owner's Apple Silicon M4 Mac mini). Windows and the Mac use IB on loopback from Phase 4; Linux uses Alpaca data (or IB over a protected connection). Every phase from 2 on builds and tests on Linux and macOS, and is run on both desktops |
| Existing data        | **Start fresh.** New database files, no migration. User indicator scripts (`%APPDATA%/ShareWatchingApp/scripts`) are untouched                                                      |
| Portfolio            | **Broker only** (IB now, Alpaca later). Remove manual transactions, CSV and the cost-basis engine                                                                                   |
| Orders               | Single leg. Limit and market. Stop, stop-limit and brackets are a later phase                                                                                                       |
| IB market-data lines | Owner couldn't find the limit. The app learns it (see 3.2)                                                                                                                          |
| Streams first        | **Every live value comes from a stream when the provider offers one.** Polling and snapshots only fill gaps: overflow beyond capacity, priming a new subscription, and reconciliation after a reconnect. See "Streams first and performance" |

### What the codebase gives us (from exploration)

- **Provider interfaces** in `src/market/market.hpp:37-65`: `IHistoryProvider`, `ISymbolProvider`, `ILiveProvider`. There is one global provider of each, wired in `src/app/main.cpp:164-220`. Implemented by the EODHD classes in `src/app/live.hpp` and by `demo::DemoMarket` (`src/demo/demo.*`).
- **`HistoryService`** (`src/history/history.cpp`):
  - The store read-through with coverage (`load()`, :825-1074), interval derivation (`choose_source` :188, `build` :610), placeholders (:725-812), and `refresh_tick` every 5 minutes for intraday. Reusable.
  - EODHD-specific parts: gap filler, free window, `backfill_from_eodhd`, `eodhd_published_until`, the unavailable-resolution mask, `no_trade`, and HTTP-status messages (:1028-1057).
- **Live path**: `hub::DataHub` demand priorities (`hub.hpp:178-185`) → `LiveCoordinator` (`live.cpp:497-566`, provider-neutral) → `ILiveProvider::set_demands`. Then `TradeTopic` → `LiveBarBuilder` (`history.cpp:1337`) writes provisional 1-minute bars, and `QuoteService` (:1393) publishes `SnapshotTopic`.
- **`SubscriptionAllocator`** (`eodhd.hpp:279-312`) is tied to EODHD streams. Its core loop (about 40 lines: sort by priority, fill capacity, overflow) is the pattern for IB market-data lines. **`LiveCoordinator` holds one** (`live.hpp:107`, `live.cpp:172`), so deleting `src/eodhd/` in Phase 1 needs its replacement, `market::ResourceAllocator`, in the same phase.
- **Store**: SQLite with versioned migrations (`src/store/db.cpp:145-161`, `PRAGMA user_version`). market.db is a rebuildable cache; demo already uses its own file (`market-demo.db`, `main.cpp:138`).
- **Instruments** are keyed `UNIQUE(code, exchange)`. `symbol()` returns `CODE.EXCH` and appears in about 73 call sites and about 20 `resolve()` sites. Saved data (watchlist, setups, workspace) stores the symbol string. There are no option fields.
- **UI patterns**:
  - Docks are made in `MainWindow::build_panels()` (`main_window.cpp:179-218`). New docks are re-docked automatically on restore (:675-687).
  - `remember_columns()` (`panels.cpp:166-191`) gives movable, saved columns.
  - Settings live in the user.db `setting` table.
  - Panels use `QTableWidget` (`panels.hpp:80,121`); tick-driven tables move to `ui::LiveTableModel`.
- **Secrets**: `base::SecretStore` (Windows Credential Manager, `base.cpp:169-216`) is reusable for the Alpaca key on Windows. **On other platforms it keeps secrets in memory only** (`available()` returns false), so Linux needs work in Phase 2.
- **Platforms**: CI (`.github/workflows/ci.yml`) already builds and runs `ctest` on Linux (GCC, Ubuntu 24.04), macOS and Windows (MSVC) for every pull request. That covers compiling and the offscreen tests, not running the app on a Linux desktop: `scripting.cpp` has six `_WIN32` branches (the indicator build pipeline), and `SecretStore` is Windows-only.
- **Tests**: Catch2. `tests/app/test_app.cpp` (3285 lines) uses sentence-style names and tags. Fixtures: `TempStores`, `spin()`, fake providers, and UI tests through `QT_QPA_PLATFORM=offscreen`. CI runs them on all three platforms. Recorded vendor responses are not allowed (THIRD_PARTY_NOTICES, "Market data"): fixtures must be synthetic.
- `src/sources/sources.cpp` already has an Alpaca 1-minute bars request and parser (`parse_alpaca`). Move it into the Alpaca module; don't rewrite it.

---

## Target architecture

### Modules (`src/CMakeLists.txt`)

| Layer | Target                  | Change                                                                                                                               |
| ----- | ----------------------- | ------------------------------------------------------------------------------------------------------------------------------------ |
| L0    | `swa_base`              | Keep. `Instrument` gains option fields. `SecretStore` gains a Linux/macOS backend (QtKeychain)                                       |
| L1    | `swa_hub`               | Remove `PlanTopic`, `BudgetTopic`, `FxTopic`, `GapTopic`; add the topics in "Hub topics" below                                       |
| L2    | `swa_store`             | New fresh schema (v1) for both databases                                                                                             |
| L3    | `swa_market`            | Provider interfaces (existing, plus `IOptionChainProvider`, `IBrokerAccount`, `IOrderRouter`); `UsCalendar`; Nasdaq Trader symbol-file parser; the shared components in "Shared components" below |
| L3.5  | `swa_demo`              | US stocks only, plus a synthetic option chain and a synthetic broker (paper fills)                                                   |
| L3.5  | **`swa_ibproto`** (new) | IB protocol core: framing (`ib_wire`), the messages we use (`ib_messages`), error codes (`ib_errors`) and a socket `Connection` (handshake, request ids, dispatch). Qt Network only; links neither `swa_base` nor `swa_market`, so it can be moved to its own repository later |
| L3.5  | **`swa_ib`** (new)      | Adapters on `swa_ibproto`: `IbClient` (feed thread, reconnect, heartbeat, status), pacer, contract cache, IB providers, account, orders |
| L3.5  | **`swa_alpaca`** (new)  | Alpaca REST/WebSocket data providers (history, live, symbols, calendar, chain snapshot). Qt Network and WebSockets |
| L4    | `swa_history`           | Strip the EODHD parts; provider-neutral errors                                                                                       |
| L4    | **`swa_options`** (new) | `OptionChainService` (expiries, strikes, contracts, centring, line demand)                                                           |
| L6    | `swa_portfolio`         | Rewritten as `BrokerPortfolioService` (no transactions, no FX)                                                                       |
| L6    | **`swa_trading`** (new) | `OrderService`: validation, safety limits, order state machine, audit log                                                            |
| L7    | `swa_ui`                | Option chain dock, order ticket, Orders dock, Brokers and Trading settings; remove the EODHD UI                                      |
| —     | removed                 | `swa_eodhd`, `swa_sources`, `swa_fx`                                                                                                 |

### New interfaces (in `src/market/market.hpp`)

```cpp
enum class FetchError { None, Auth, NotEntitled, UnknownSymbol, Pacing, Disconnected, NoData, Unavailable, Other };
struct FetchResult { QVector<BarRec> bars; FetchError error{FetchError::None}; QString message; };  // replaces HTTP-like status

enum Channel : uint8_t { Trades = 1, Quotes = 2, SessionBar = 4, FinalBars = 8 };   // what a demand needs
struct LiveDemand { Instrument instrument; int priority; uint8_t channels; bool pinned; };
struct DemandDiff { QVector<LiveDemand> added, changed; QVector<InstrumentId> removed; quint64 generation; };

// Resources are declared by the provider, not assumed per instrument kind: IB stock and option lines are ONE pool.
struct ResourcePool { QString id; int capacity; };         // e.g. IB "lines", "tick_by_tick", "hist_updates";
                                                            //      Alpaca "stock_symbols" (unlimited/30), "option_quotes" (1000/200)
struct ResourceCost { QString pool; int units; };
enum class SubState { Desired, Acknowledged, Suspended };   // per subscription, so a reconnect re-requests only what's needed
struct SnapshotResult { InstrumentId id; bool ok; FetchError error; Millis completed_at; };

class ILiveProvider {        // fx_pairs and set_gap_fill removed
    virtual QVector<ResourcePool> pools() const = 0;
    virtual QVector<ResourceCost> stream_cost(const LiveDemand&) const = 0;     // per channel; may span pools
    virtual QVector<ResourceCost> snapshot_cost(const Instrument&) const = 0;   // non-empty where snapshots hold a line (IB, if measured so)
    virtual int snapshot_batch_max() const = 0;            // largest batch one snapshot() call should get (1 for per-contract brokers)
    virtual void apply(const DemandDiff& granted) = 0;     // only what changed, already allocated within the pools
    virtual void snapshot(const QVector<Instrument>& batch, uint8_t missing_channels, Millis deadline,
                          std::function<void(QVector<SnapshotResult>)> done) = 0;   // per-symbol completion or failure
    virtual QHash<InstrumentId, SubState> states() const = 0; };
    // Streams run on the provider's FeedThread (see "Threading and ownership"). Channels: Trades → TradeTopic;
    // Quotes → QuoteTopic / OptionTickTopic; SessionBar → session OHLCV and previous close on SnapshotTopic;
    // FinalBars → finished minute bars (and corrections) on LiveBarTopic with final = true.
    // Every payload carries the provider id and the DemandDiff generation it was produced under.
    // snapshot() is called only by SnapshotRotator; providers never run their own polling loops.

class IOptionChainProvider {
    virtual QString id() const = 0;
    virtual QString feed() const = 0;  // "opra", "indicative", "demo", ...: part of the chain cache key
    virtual void expiries(const Instrument& underlying, quint64 generation, std::function<void(ChainSpec)> done) = 0;  // expiries, strikes, option roots (IB trading class / Alpaca root symbol), multiplier
    virtual void contracts(const Instrument& underlying, const QDate& expiry, const QString& root, quint64 generation,
                           std::function<void(ChainContracts)> done) = 0; };  // contracts plus the previous day's open interest
    // Requests and results carry (provider, feed, option_root, generation); OptionChainService drops any result whose
    // generation is no longer current, so a late callback from a previous provider can't fill the new chain.
    // Providers return data only; OptionChainService stores it and picks the default option class.
    // Quotes for chain rows come through ILiveProvider streams only; rows beyond the stream limit show as "not streaming".

// ---- Brokers. Neutral types: each broker module converts its own data into these.
struct TickLadder { QVector<QPair<double,double>> tiers;            // (from price, increment), ascending
    double increment_at(double price) const; bool on_ladder(double price) const; };
struct BrokerContract { QString ref;          // the broker's own id: IB conId, Alpaca asset id, ...
    bool tradable; double multiplier; TickLadder ladder; QString message; };
struct BrokerCapabilities { QSet<OrderType> order_types; QSet<Tif> tifs;
    bool preview, fractional_shares, outside_rth, options, multi_leg, reports_commission;
    bool modify_keeps_id; };                  // IB: true (same id re-sent); Alpaca: false (replace makes a new order)
enum class PaperFlag { Paper, Live, Unknown };   // Unknown always refuses trading
struct Position { QString account, symbol; double qty;            // signed
    double avg_cost;                          // per unit of price: per share, or per option *premium* point (not × multiplier)
    QString currency; std::optional<double> market_price, market_value, unrealised, realised, day_pnl; };
struct Execution { QString account, order_ref, exec_id, symbol; Side side; double qty, price; Millis time;
    std::optional<double> commission; };      // Alpaca reports none
struct OrderHandle { QString broker, order_ref, broker_order_id; };   // strings, never IB integers
enum class OrderState { Draft, Previewed, Submitting, Working, PartiallyFilled, PendingReplace, Replaced,
    PendingCancel, Filled, Cancelled, Rejected, Unknown };
struct OrderUpdate { OrderHandle handle; OrderState state; double filled, avg_fill;
    std::optional<OrderHandle> replaced_by;   // set when a modify created a new broker order
    QString broker_status, message; };        // raw broker status kept for display and the audit log

class IBrokerAccount {       // IB and Alpaca (A1); the virtual defaults for account_number() and set_trading_enabled() were added with Alpaca
    virtual QString broker_id() const = 0;   // "ib" | "alpaca" | "demo"
    virtual void start() = 0;                // Position, account summary, P&L and Execution published on the hub;
    virtual void stop() = 0; };              // BrokerStatusTopic carries a PaperFlag per account

struct OrderOp { QString op_id;              // UUID, committed to the journal BEFORE dispatch
    enum Kind { Place, Amend, Cancel } kind; OrderRequest request; QByteArray payload_hash;
    QString profile, account; PaperFlag paper; quint64 connection_generation; };

class IOrderRouter {
    virtual QString broker_id() const = 0;
    virtual BrokerCapabilities capabilities() const = 0;
    virtual void resolve(const Instrument&, std::function<void(BrokerContract)> done) = 0;  // before a ticket opens; exact broker identity
    virtual void preview(const OrderRequest&, std::function<void(OrderPreview)> done) = 0;  // only if capabilities().preview (IB whatIf); never a working order
    virtual quint64 connection_generation() const = 0;   // changes on every reconnect or session/account switch
    virtual void dispatch(const OrderOp&) = 0;            // place / amend / cancel; called only by OrderService after the journal commit
    virtual void reconcile() = 0; };                      // open orders, completed orders (where supported) and executions, after a reconnect or restart
// Routers publish OrdersTopic as OrderUpdate and ExecutionsTopic as Execution, already mapped from the broker's own statuses.
// Order traffic never goes through RequestScheduler's retry or de-duplication and is never replayed on reconnect.
```

Each feature (stock history, live stocks, option chain) picks its provider by a setting, IB or Alpaca. **Default: IB when an IB connection is configured, otherwise Alpaca** (so Linux, and every build before Phase 5, defaults to Alpaca). Account and orders go to the broker that owns the account (IB, or Alpaca once its account and order phases are built; see `docs/alpaca-trading-plan.md`).

- **Changing the stock-history provider takes effect on restart.** Each history provider has its own market database, and `InstrumentId` values only mean something inside one file. Leaving demo mode already works this way.
- Live-stock and option-chain providers can switch while running. They resolve instruments through the active master by ticker or OCC symbol. **A switch bumps the generation**: in-flight requests and replayed hub values from the previous provider are rejected, and per-field values are cleared until the new provider delivers (see "Provider switches and stale data").
- `swa_ui` never links `swa_ib` or `swa_alpaca`. Everything reaches the UI through `AppContext` slots typed with the `swa_market` interfaces, wired in `main.cpp`. (A `CompareService` holding both providers was planned here for Phase 9; it was dropped with that phase.)

### Adding a broker later

The plan builds two data providers (Alpaca, IB) and two order routers (demo, IB); Alpaca's order router was added
later, in `docs/alpaca-trading-plan.md`. The rules below keep any further broker to a new module plus one registry entry.

- **`BrokerRegistry`** (`swa_market`, Phase 2). Each entry gives:
  - an id and display name;
  - which interfaces it provides (history, live, symbols, option chain, account, orders);
  - its settings fields (key, label, placeholder, secret flag, kind: text, number, bool or choice). This is the `SourceInfo::fields` pattern from the old `sources.cpp`, kept;
  - a factory that builds its providers from the settings.

  Each entry also names its own **market cache file** (e.g. `market-ib.db`) and its own **user-facing texts** (how to connect it, its per-position limits), so neither `main.cpp` nor a panel names a broker.

  `main.cpp` registers the entries. Settings → Brokers (a tab of the existing Settings dialog, with the "Use for" combos at the top), the provider defaults and a per-broker **Test connection** button (each entry supplies a `test()` that makes one cheap authenticated call and, where there is one, a stream auth) are built from the registry, not written per broker. Secret fields go to `SecretStore` as `broker_<id>_<key>`.
- **Everything broker-specific stays inside `swa_<broker>`**: id formats, status mapping into `OrderState`, paper detection, unit conversions (e.g. IB's option average cost ÷ multiplier), subscription and pacing limits, tick rules. Nothing outside a broker module branches on `broker_id`, except for labels.
- **Broker ids live in `broker_contract`** (`user2.db`), keyed by broker and symbol, never on `instrument`. Market databases are split by *history* provider, so a contract id stored there would be lost, or end up in the wrong file, as soon as orders go to a different broker than history.
- **Orders go to the broker that owns the account.** Each `BrokerInstance` offers its own `account()` and `router()`; an `OrderRequest` names its broker and account, and `OrderService` keeps one router per broker id. There is no "Use for: orders" choice and no default broker for orders: with IB and Alpaca both connected, each account trades through its own broker.
- **Broker rules are decided in the broker module and arrive as neutral fields.** Paper or live (`PaperFlag`, from the module's own account classification), execution corrections (`Execution::corrects`, set by the module from its own id scheme), why trading is unavailable (`IOrderRouter::trading_blocked()`), order status (`OrderState`). `OrderService` and the journal read those fields and never parse a broker's ids or codes.
- **Shared limits are shared code.** A broker's outgoing message rate goes through `market::MessageBucket` (lanes, with orders first), configured with that broker's limit; no module writes its own limiter.
- **Capabilities drive the UI.** The ticket and `OrderService` read `BrokerCapabilities`: order types, TIFs, whether Preview is shown, whether fractional quantities are allowed. Nothing assumes IB's feature set.
- **Conformance tests** (`tests/app/broker_conformance.hpp`, Phase 8). One Catch2 suite over a broker target (the router, its hub, a stock it resolves, and callbacks that make its fake fill or correct), which every `IOrderRouter` and `IBrokerAccount` must pass. As built (0009, "Phase 8 as built"), the shared suite covers the router contract; the items that are `OrderService` behaviour (the gates, duplicate and late events, `PaperFlag::Unknown`) run in `test_trading.cpp`:
  - place → working → filled; partial fill; reject; cancel;
  - amend under both models (`modify_keeps_id` true and false, with `replaced_by`);
  - reconnect, then `reconcile()` resolves by `order_ref` from open orders, completed orders and executions;
  - duplicate and late status and execution events merge idempotently;
  - the dispatch and crash gates (Phase 8);
  - a `PaperFlag::Unknown` account is refused;
  - positions and executions in neutral units (avg cost per price point, optional commission);
  - a corrected execution replaces the one it corrects (for brokers that send corrections).

  It runs against `DemoBroker` and IB over `FakeIbServer`, and every later broker.
- **Adding a broker then means**: a `swa_<id>` module implementing the interfaces it supports, one registry entry, a scripted fake server for its tests, and passing the conformance suite. No broker-specific code in `swa_ui`, `swa_trading`, `swa_portfolio` or the schema. **Deviation (Alpaca, A0 to A3):** Alpaca's orders needed neutral changes in `swa_trading` (a router's status gate as a hook, the fill dedupe by cumulative quantity, the replacement-rejected unwind) and a UI column in `swa_portfolio` (the A1 "Available" column). They are neutral, not Alpaca branches, and are listed in 0013 "Review fixes". A later broker should need none of them; if one does, that is an interface gap to record here first.

### Shared components (written once, used by every provider)

Providers produce data and translate their vendor's protocol. Anything a second provider would also
need lives in `swa_market` (or `swa_base`) and is built the first time it's needed. No provider runs its
own polling loop, rate limiter, back-off schedule, cache or calendar logic.

| Component | Built | Replaces / used by |
|---|---|---|
| `market::HttpTransport` + `market::RequestScheduler` | Phase 1, **extracted from `eodhd::RequestPlanner`** before `src/eodhd` is deleted | Priority queue (`market::RequestPriority`, the old `eodhd::Priority`), in-flight de-duplication, token bucket, retry-after pauses, max in flight, injectable clock. Pluggable rules: Alpaca sets a rate and 429 handling (Phase 2); IB adds its pacing rules (Phase 4). The fakeable `HttpTransport` serves every REST provider |
| `market::ReconnectPolicy` | Phase 1, from `eodhd::WsManager`'s reconnect and refusal handling | Back-off schedule, ceiling, "refused: retry slowly" state, injectable clock. Alpaca stream (Phase 2), IB client and heartbeat (Phase 4) |
| `market::ResourceAllocator` (was `LineAllocator`) | Phase 1 | Grants demands against the provider's declared pools and costs (so IB stocks and options share one line pool, and tick-by-tick or historical-update pools are separate). Priority order with hysteresis; pinning only *within* a priority band, and pinned `Chain` rows capped at a share of a pool (default 50%) so they can't starve a chart or an open ticket; capacity learning (Phase 3, Phase 5) |
| `market::SnapshotRotator` | Phase 1 | Refreshes overflow through `ILiveProvider::snapshot()` within a **snapshot budget** (the pool units snapshots may use, and the provider's request rate): fair, oldest-first, with a target age (15 s) that is a goal, not a promise. **`Chain` demand is never rotated** (owner decision): chain rows beyond the stream limit show as not streaming. Primes a new subscription **only for fields still missing**, and never by taking a line from a stream. Per-symbol results with deadlines; failures back off. Publishes each field's actual age, so the UI shows true staleness |
| `market::symbology` | Phase 1 | Every symbol form in one unit: canonical `BRK.B` ↔ IB `BRK B`, OCC compact ↔ padded (IB `localSymbol`), and classification of Nasdaq Trader ACT/CQS symbols by the published *Ticker Symbol Convention* (common and class shares get a canonical form; preferreds, warrants, rights, units and when-issued are classified, not converted). Forms not covered by a public source are refused, never guessed. Round-trip tested |
| `market::fetch_error_text(FetchError)` | Phase 1 | The only place user-facing data-error text is written. Providers map their own codes (HTTP status, IB error code) to `FetchError` |
| `MarketCalendar::apply_overrides(source, days)` | Phase 1 | Compares with `UsCalendar`, writes `calendar_day`, logs. Alpaca `/v2/calendar` (Phase 2) and IB `liquidHours` (Phase 5) only produce `QVector<CalendarDay>` |
| `market::BrokerContractCache` + `base::InflightMerger<Key, Result>` | Phase 2 | Get/put in `broker_contract` by broker and symbol; merges concurrent requests for the same key. Alpaca asset ids (Phase 3), IB contract details (Phase 4), chain contract fetches (Phase 3) |
| `InstrumentMaster::upsert_chain(underlying, expiry, contracts)` | Phase 3 | Stores chain contracts (underlying first, OCC symbol, multiplier, `option_root`, `chain_fetched_at`). Called by `OptionChainService`, never by providers |
| `OptionChainService::default_root(spec)` | Phase 3 | The one rule for the default option class: root equal to the underlying ticker, multiplier 100, never the alphabetically first |
| `market::MessageBucket` | Phase 8 | Outgoing message rate per connection, with lanes (orders ahead of everything else; never de-duplicated or retried). IB's client sends every message through it at its 50-a-second limit; a later socket broker configures its own |
| `QuoteSnapshot::price_for(side, Strictness)` | Phase 8 | `Strict` (live market orders): the executable side only (ask for a buy, bid for a sell), from a real-time stream, fresh, finite, positive and not crossed; otherwise empty. `Estimate` (display, paper, ticket defaults, demo fills): falls back to last, then mid. Notional is always labelled an estimate, never a fill-price bound |
| `OrderService::validate(op)` | Phase 8 | The only order validator, for place **and** amend: returns refusals and warnings needing acknowledgement. Run when the ticket changes, and again **immediately before dispatch** against current quotes, positions, working orders, account and connection generation. The ticket displays results; it never checks anything itself |
| `orders::OrderJournal` (module `swa_trading`) | Phase 8 | Append-only `order_op` and `order_event` tables plus the `order_current` view. Intent committed before dispatch (fail closed); idempotent merge of statuses and executions; Unknown survives restarts |
| `store::StoreWriter` | Phase 1 | One writer per database connection that owns transactions and serialises writes from any thread (queue in, batched transactions out). No pool job writes to a connection directly |
| `market::SeriesKey` namespace | Phase 1 | The stored identity of a series (see schema): bars, coverage, negative cache and availability bounds all use it |
| Test fakes: `FakeWsServer` (generalised), `FakeIbServer`, fake `HttpTransport` | Phases 1–4 | Shared by all provider tests |
| `market::FeedThread` | Phase 1 | Owns a streaming connection (WebSocket or TCP), its timers and its decoder; creates and destroys them on its own thread; bounded input queue; explicit start/stop generation. Alpaca streams (Phases 2–3), the IB socket (Phase 4), the demo feed |
| `LiveCoordinator` demand diffing and coalescing | Phase 1 | Turns demand changes into `DemandDiff`s, batched over 150 ms, so providers only ever apply changes |
| `market::BlackScholes` (`market::bs`) | Phase 1, new (the demo has no option pricing to move) | Demo chain prices and greeks, and local IV/greeks from streamed Alpaca option quotes (Phase 3) |
| `market::msgpack` decoder | Phase 2 | Alpaca stock stream (MessagePack by choice: faster than JSON) and option stream (MessagePack only, Phase 3). One decoder |
| `ui::LiveTableModel` | Phase 1 | `QAbstractTableModel` base for tick-driven tables: applies updates at up to 10 Hz as one `dataChanged` over the changed range. Watchlist (Phase 1), option chain (Phase 3), positions (Phase 7), orders (Phase 8) |
| Capacity learning in `ResourceAllocator` | Phase 3 (first user: Alpaca 405), extended for IB 101 (Phase 5) | Lower a pool's capacity at once on a "too many subscriptions" refusal; persist only outside churn, with a floor |

### Streams first and performance

**Streams first.** Each live value has one primary source, and it's a stream wherever the provider has one:

| Value | Alpaca | IB |
|---|---|---|
| Last price, trades | `trades` channel | `reqMktData` (RT Trade Volume, generic tick 375); `reqTickByTickData(Last)` for the active chart's symbol (0009, 2026-12-15) |
| Bid/ask | `quotes` channel, only where bid/ask is shown | `reqMktData` |
| Session OHLCV, previous close | `dailyBars` channel; previous close from one multi-symbol snapshot at start | `reqMktData` ticks 6, 7, 9, 14 (and volume) |
| Finished minute bars | `bars` + `updatedBars`; corrections and cancels arrive with `trades` | `reqHistoricalData(keepUpToDate=true)` for charted intraday series |
| Option quotes | option stream (MessagePack), up to 1,000 quote subscriptions | `reqMktData` up to the line capacity |
| IV and greeks | computed locally from the streamed mid and underlying (`market::BlackScholes`), labelled "model (local)"; Alpaca's snapshot greeks only as a 60 s cross-check | `tickOptionComputation` (IB's model) |
| Open interest | daily, from the contracts data | generic tick 101 when streaming |
| Orders | (future) `trade_updates` stream | `openOrder`/`orderStatus`; TWS orders via the Master API client ID |
| Positions, P&L | (future) | `reqPositions`, `reqAccountUpdates`, `reqPnL`, `reqPnLSingle`; marked to market live from the quote stream between IB's ~3-minute updates |

Snapshots and polling only: (1) refresh overflow beyond capacity (`SnapshotRotator`, within its budget); (2) **prime** a new subscription's still-missing fields once, so an illiquid contract isn't blank until its next quote; (3) reconcile per series after a gap or correction, and once at session end (`HistoryService::refresh_tick` no longer polls open series every 5 minutes).

**"Zero history requests" means zero redundant backfill of covered ranges.** Split probes (rate-limited), stream bootstrap and session-end reconciliation are expected and counted separately in the request log.

**Performance rules.**

- **Decoding off the GUI thread.** Every streaming connection runs on a `FeedThread`. REST stays on the GUI thread as in 0002; 0002 is updated for streams. Ownership rules are in "Threading and ownership" below.
- **Subscribe to what's shown.** Demands carry `Channel` flags; providers subscribe per channel (SIP quotes are far more frequent than trades). Watchlist rows need Trades + SessionBar; Quotes only when a bid/ask column, the chain, the ticket or a chart quote panel shows it; FinalBars only for charted intraday series.
- **Diffs only, batched.** Providers apply `DemandDiff`s, never the full set; `LiveCoordinator` batches demand changes over 150 ms (scrolling, re-centring, expiry switches).
- **Hidden means no demand.** Docks, tabs and chart windows that aren't visible release their live demand; restored charts fetch history only when first shown.
- **Tables are models.** Tick-driven tables use `ui::LiveTableModel`, not `QTableWidget`.
- **SQLite in transactions, through `StoreWriter`**: chain upserts, the Nasdaq master and its FTS rebuild, `broker_contract` bursts, each history page, and each minute's final bars for all symbols.
- **Batch REST**: multi-symbol endpoints, maximum page sizes, and `snapshot_batch_max()` per provider (IB is per contract, so batching never hides IB's per-request cost from the snapshot budget).
- **Two performance checks, kept apart:**
  - **CI load test** (`[perf]`, Phase 2, every platform): the demo provider generates 5,000 messages per second for 60 s over 200 symbols plus an 80-row chain. Asserts bounded queue depth, zero dropped *ordered* events, the expected count of coalesced lossy events, and end-to-end latency percentiles. Deterministic enough for shared CI runners.
  - **GUI benchmark** on the reference machine, the owner's **M4 Mac mini** (macOS version, display resolution and scale recorded in 0009, with the app built in Release by `buildmac.sh`): main-thread frame time under 16 ms at the 95th percentile and CPU under a stated limit (measured as a share of one core, set from the first Phase 2 baseline and recorded in 0009), run before each phase is accepted. Results are kept per phase so regressions show as a trend. Not a CI gate. Other machines can run it for information; only the Mac mini's result accepts a phase.
  - If either fails, the `FeedThread` publishes batches (e.g. `TradeBatchTopic` every 50 ms) instead of one message per trade.

### Threading and ownership

- **Every mutable component has one owner thread**, named in its header: providers' stream state and decoders → their `FeedThread`; `ResourceAllocator`, `SnapshotRotator`, `LiveCoordinator`, `HistoryService`, `QuoteService`, `OrderService`, `OrderJournal` → GUI thread; database writes → `StoreWriter`. Sockets and timers are created and destroyed on their owner thread; cross-thread calls are queued; shutdown and reconfiguration bump a generation so late work is discarded.
- **`subscribe_direct` runs on the publisher's thread** (`hub.hpp:246–256`). Once publishers move to feed threads, `LiveBarBuilder` and `HistoryService::on_live_bar` (today direct subscribers) would run there. So they switch to ordered, queued delivery onto their owner thread; `subscribe_direct` stays only for consumers that are explicitly thread-safe.
- **Lossy vs ordered delivery.** Latest-value throttling is only for display consumers (tables, quote panels). Bar building, corrections, final bars, orders, executions and account events use **ordered, unthrottled** delivery.
- **Bounded queues and overload.** Each feed's queue and decoder work is bounded. When market-data backlog is dropped, the affected series are marked with a gap and reconciled. When order or execution events fall behind, trading is paused for that broker and `reconcile()` runs before it resumes.

### Provider switches and stale data

- **Generations.** Switching the live or chain provider, reconnecting, or switching account or session bumps a generation. Requests, snapshot results and hub payloads carry it; consumers reject mismatches.
- **Hub replay.** `DataHub` replays the last payload to a new subscriber (`hub.cpp:80`). Replayed values carry their provider and generation and are rejected if stale; on a switch the affected topics are cleared.
- **Per-field origin and age.** Bid, ask, last and each greek carry their own timestamp and origin (stream, snapshot, local model, broker model). A snapshot older than a stream value never overwrites it. Stale fields are shown as stale and are never eligible for an order check.
- **Cache keys** include provider, feed and option root: the chain cache, `InflightMerger` keys and the per-day contract cache.
- **Explicit demands.** The order ticket registers its own demand for its instrument (Quotes + Trades, highest priority while open). The chain registers an independent demand for its underlying's price.

### Hub topics (`src/hub/hub.hpp`)

- **Keep**: `TradeTopic`, `QuoteTopic` (Alpaca and IB publish bid/ask), `LiveBarTopic`, `SnapshotTopic`, `FeedStatusTopic`, `LiveSymbolsTopic`, `LiveMutedTopic`.
- `QuoteSnapshot` gains `bid`, `ask`, `bid_size` and `ask_size`. `QuoteService` subscribes to `QuoteTopic` as well as `TradeTopic`.
- `LiveBar` gains `final`: a finished minute bar from the stream (Alpaca `bars`/`updatedBars`, IB `keepUpToDate`); `final = false` is the forming bar, as today. Whether a final bar is *stored* depends on the series namespace (see schema).
- `QuoteSnapshot` session fields (open, high, low, volume, previous close) are filled from the SessionBar channel, not from daily history.
- Every live payload carries `provider`, `generation`, and a timestamp and origin per field.
- **Add**:
  - `OptionTickTopic{instrument}`: `OptionTick{bid, ask, last, volume, open_interest, iv, delta, gamma, theta, vega, model_price, und_price, previous_close, snapshot}`, each field with its own time and origin (stream, snapshot, broker model, local model). `previous_close` (added in Phase 3) feeds the chain's and watchlist's Change columns
  - `OptionModelTopic`: the risk-free rate for local IV and greeks (Settings → Charts, Phase 3)
  - `BrokerStatusTopic{broker}`: `{state, accounts, paper flag per account, server_version, lines_used, lines_capacity, message}`. **Every** broker or data provider publishes it (Alpaca's is the market-data stream's state, and its accounts come from the account read, A1; trading on Alpaca is gated by its own checks, see `IOrderRouter::status_gates_trading()` below); one status-bar widget renders all of them, with account numbers masked to the last 3 characters. It also shows which provider serves Live / Chain / History, an amber "N orders Unknown" segment (from Phase 8) that opens the Orders dock's Unknown tab, and a details popup per broker on click (lines breakdown, snapshot budget, last reconcile, Reconnect).
  - `PositionsTopic{broker}`
  - `AccountSummaryTopic{broker, account}`: net liquidation, cash, buying power, maintenance margin, day/unrealised/realised P&L
  - `OrdersTopic{broker}`
  - `ExecutionsTopic{broker}`
- **Demand priorities**: `Ticket=0, Chart=1, ChainUnderlying=1, Chain=2, Watchlist=3, Portfolio=4`. Each demand also carries its `Channel` flags and a pinned flag (pinning applies within its band only). Remove `Fx`, `Delayed`, `GapFill`.

### Fresh schema (new files: `market-ib.db`, `market-alpaca.db`, `market-demo2.db`, `user2.db`; old files left untouched)

The demo cache gets a **new** name (`market-demo2.db`), because `market-demo.db` already exists with the old schema (`main.cpp:138`). A test starts the app with all old files present and asserts they are unchanged byte for byte.

There is one market database per history provider, following the existing demo pattern. Data from
two providers is never mixed in one cache.

```sql
-- market-*.db v1
instrument (id INTEGER PK, symbol TEXT NOT NULL UNIQUE COLLATE NOCASE,      -- "AAPL" or compact OCC "AAPL261218C00250000"
  kind TEXT NOT NULL,                     -- 'stock' | 'etf' | 'option'
  name TEXT, primary_exchange TEXT, currency TEXT DEFAULT 'USD',
  underlying_id INTEGER REFERENCES instrument(id), expiry TEXT, strike REAL, opt_right TEXT,   -- 'C' | 'P'
  multiplier REAL NOT NULL DEFAULT 1,
  option_root TEXT,                       -- IB tradingClass / Alpaca root symbol; tells standard from adjusted contracts
  -- no broker ids here (con_id, min_tick, market_rule_id...): they live in user2.db broker_contract
  chain_fetched_at INTEGER,               -- options: when this expiry's contracts were last fetched (reused within the trading day)
  session_regular TEXT,                   -- per-contract session override (IB ContractDetails.liquidHours), e.g. '0930-1615'
  earliest_t INTEGER,                     -- earliest available bar for the instrument (IB reqHeadTimestamp; Alpaca options: Feb 2024); series rows refine it
  listing_source TEXT, delisted INTEGER DEFAULT 0, synthetic INTEGER DEFAULT 0, fetched_at INTEGER)
INDEX instrument_chain ON instrument(underlying_id, expiry)
instrument_fts USING fts5(symbol, name, content='instrument', content_rowid='id')   (+ triggers, as today)
series (id INTEGER PK, instrument_id INTEGER NOT NULL REFERENCES instrument(id), interval TEXT NOT NULL,
  feed TEXT NOT NULL,                     -- 'sip' | 'iex' | 'opra' | 'indicative' | 'ib' | 'demo'
  price_basis TEXT NOT NULL,              -- 'trades' | 'midpoint'
  session_scope TEXT NOT NULL,            -- 'extended' | 'regular' (IB options use useRTH=1)
  adjustment TEXT NOT NULL,               -- 'split'
  earliest_t INTEGER,                     -- availability bound for this series
  UNIQUE (instrument_id, interval, feed, price_basis, session_scope, adjustment))
bar (series_id, t, o, h, l, c, v, status, PRIMARY KEY (series_id, t)) WITHOUT ROWID   -- keyed by series, not (instrument, interval)
coverage (series_id, from_t, to_t, status, fetched_at, ...)   -- status: covered | empty | unavailable (typed; an error is never coverage)
negative_cache (series_id, ...)
-- Today bar and coverage are keyed by (instrument_id, interval) (stores.cpp:34-38), so TRADES and MIDPOINT, or SIP and
-- IEX, would overwrite each other. The series row separates them. A feed change within one provider opens a new series.
-- underlying_id is bound as NULL (never 0) when there is no underlying; foreign keys are on (db.cpp:96).
-- Inserting an option upserts its underlying stock first (also for positions arriving before the stock is known).
calendar_day (date TEXT PK, open_min INTEGER, close_min INTEGER, source TEXT)   -- 'alpaca' or 'ib' observed hours overriding the rules
-- dropped: exchange, split, dividend, no_trade, api_usage

-- user2.db v1
setting, watchlist, watch_item(symbol), workspace, script, trusted_plugin, layout_template   -- unchanged definitions
broker_contract (broker TEXT NOT NULL, symbol TEXT NOT NULL COLLATE NOCASE, ref TEXT, tradable INTEGER,
  detail_json TEXT, fetched_at INTEGER, PRIMARY KEY (broker, symbol))
  -- each broker's own contract data, e.g. IB: conId, minTick, the SMART marketRuleId, tradingClass, liquidHours, timeZoneId.
  -- Keyed by symbol (ticker or OCC), so it works whichever history provider is active. A cache: rows can be dropped any time.
-- Order journal: append-only. Nothing is updated in place; the current state is derived.
order_op (op_id TEXT PK,                       -- UUID, committed BEFORE the op is queued for dispatch (fail closed if the commit fails)
  kind TEXT,                                   -- 'place' | 'amend' | 'cancel'
  order_ref TEXT,                              -- the app's id for the order (stable across amends)
  replaces_ref TEXT,                           -- brokers whose amend creates a new order
  profile TEXT, broker TEXT, account TEXT, paper TEXT,   -- connection profile and account the op is bound to
  client_id INTEGER, broker_order_id TEXT, perm_id TEXT, -- the broker's ids when known (TEXT: Alpaca UUIDs fit). v1 names; read as
                                               -- client id (IB; Alpaca: the app's `swa-` prefixed client order id), order id, and the permanent order reference (IB permId; Alpaca: the order id)
  connection_generation INTEGER, payload_json TEXT, payload_hash TEXT, acks_json TEXT,
  created_at INTEGER, dispatched_at INTEGER)   -- dispatched_at stays NULL if the process died before the socket write
order_event (id INTEGER PK, op_id TEXT, order_ref TEXT, source TEXT,   -- 'open_order' | 'order_status' | 'completed_order' | 'execution' | 'commission' | 'local'
  state TEXT, broker_status TEXT, filled REAL, remaining REAL, avg_fill REAL,
  exec_id TEXT, qty REAL, price REAL, commission REAL, at INTEGER, raw_json TEXT,
  UNIQUE (source, exec_id))                    -- executions merge idempotently by exec id (duplicates and late arrivals are harmless)
  -- Phase 8 migration adds: corrects TEXT (the exec id a correction replaces, set by the broker module), broker_order_id TEXT,
  -- perm_ref TEXT; order_current sums executions not replaced by a correction
order_current                                  -- VIEW: latest state per order_ref, cumulative fills from executions (never from status alone)
order_preview (id INTEGER PK, payload_json TEXT, result_json TEXT, at INTEGER)   -- previews are never working orders
-- Retention: order_op and order_event are kept (audit); broker sources' own retention (open orders: live only;
-- completed orders and executions: IB returns recent days only) is recorded in 0009 and shown when reconciling.
-- dropped: portfolio, txn
```

### `Instrument` (`src/base/types.hpp`)

- `code` holds the ticker or the compact OCC symbol.
- `exchange` becomes the calendar key, `"US"` or `"USOPT"`, and is no longer displayed.
- New fields: `kind`, `primary_exchange`, `underlying` (id), `expiry` (`QDate`), `strike`, `right`, `multiplier`, `option_root`.
- **No broker-specific fields.** IB's `con_id`, `min_tick`, `market_rule_id` and `trading_class` are kept by `swa_ib` in `broker_contract`.
- `symbol()` returns `code`. **The whole string is the symbol**: no splitting on `.`, so `BRK.B` and `BF.B` work.
- The canonical form is `BRK.B` (as Alpaca and the Nasdaq Trader CQS column use). `market::symbology` converts it to IB's `BRK B` and to the Nasdaq Trader ACT forms; the IB module and the parser call it rather than having their own helpers.
- Drop `country`, `isin`, `figi`, `cusip`.
- Helpers: `is_option()`, `display_name()` (e.g. "AAPL 18 Dec 26 250 C"). OCC compact ↔ padded (IB `localSymbol`) lives in `market::symbology`.

---

## Phase 1: Remove EODHD, the gap filler, FX and non-US code; new schema; US-only demo

Goal: the app builds and runs in `--demo` with no EODHD, forex or sources code, on the new schema
and instrument model. All remaining tests pass.

**Phase 1 lands as three independently testable increments**, each passing the tests:

- **1a. Shared components and interfaces**, while EODHD still works: extract `RequestScheduler`, `HttpTransport` and `ReconnectPolicy` from `src/eodhd`; add `ResourceAllocator`, `SnapshotRotator`, `FeedThread`, `StoreWriter`, `symbology`, `fetch_error_text`, `apply_overrides`, `BlackScholes`, `LiveTableModel`, demand diffing, the threading and generation rules, and the new interface headers (items 3 and 8). EODHD is ported onto them where it uses them, so they're exercised by a real provider before it's removed.
- **1b. New cache files, schema and demo**: the v1 schemas with the series namespace and order journal, new file names including `market-demo2.db`, the old-files-unchanged test, and the US-only demo (items 7 and 10).
- **1c. Removal and cleanup**: delete EODHD, sources and FX; UI, history and bar-status cleanup; tests and docs (items 1, 2, 4, 5, 6, 9, 11–13).

After 1c the app is demo-only until Phase 2. **Don't merge release-please's release PR between 1c and Phase 2**, so no demo-only build is published as a release, unless the owner deliberately accepts one.

1. **Delete**:
   - `src/eodhd/`, `src/sources/`, `src/fx/` and their CMake targets.
   - From `src/app/live.*`: `Eodhd*Provider`, `PlanMonitor`, `ExchangeDetailsLoader` (keep `LiveCoordinator`).
   - `resources/aliases.json`.
   - Before deleting `src/sources`, move `parse_alpaca` and its request builder into a holding file (`src/alpaca/alpaca_bars.{hpp,cpp}`, not yet built), for Phase 2.
   - **Before deleting `src/eodhd`, extract what's generic** (see "Shared components"): `RequestPlanner`'s queue, de-duplication, token bucket, retry-after and in-flight limit become `market::RequestScheduler`; `HttpTransport` moves to `swa_market`; `WsManager`'s reconnect and refusal handling becomes `market::ReconnectPolicy`. EODHD-only parts (daily budget, `/user`, plan capabilities, the >100-call confirmation) are dropped. Their existing tests move with them.
2. **`main.cpp`**:
   - Remove `--eodhd`, `--api-key-env`, `--check-plan` and `--base`, the key and plan logic (:106-136, :183-256, :384-407), and `SourceManager` (:156-160, :312-320).
   - Keep `--demo`.
   - Add placeholders for `--alpaca` and `--ib`; Phases 2 and 4 fill them in.
3. **`AppContext`**: drop `planner`, `sources`, `fx`, `request_api_key` and `open_data_sources`. Add slots for the broker and order services, null until later phases. Add the neutral broker types and interfaces from "New interfaces" to `swa_market` now (headers only), so later phases fill them in rather than reshape them.
4. **UI**:
   - Remove the "EODHD API key…", "Data sources…" and "Get EODHD" menus, the budget and plan status labels (`main_window.cpp:59-123, :367-396`), and `apply_plan` and the plan lock-outs (`chart_window.cpp:1044-1067`, `panels.cpp:148-163`, `dialogs.cpp:252`).
   - Remove `ApiKeyDialog`, `DataSourcesDialog`, `TransactionDialog`, `PortfolioSettingsDialog` and the Settings "Data" tab EODHD fields.
   - Remove the gap-key prompts in `chart_window.cpp:918-958, :1969-1985`.
   - Remove the base-currency mode: `CurrencyMode`, `SeriesKey::fx`, the chart toggle, the watchlist base mode, and read-only drawings in base mode (`chart_view.cpp:1761`).
   - The About text names IB and Alpaca, with "not affiliated" lines.
   - **Watchlist table → `ui::LiveTableModel`** (the base is built here; see "Shared components").
   - **Visibility drives demand**: docks, tabs and chart windows register live demand only while visible, and restored chart windows load history when first shown.
5. **History**:
   - Remove `gap_filler_`, `free_window_`, `backfill_from_eodhd`, `eodhd_published_until`, `eodhd_backfilled_until`, `recent_gap_start`, `set_intraday_available`, the unavailable mask, `write_no_trade` use and `kBarPending` placeholders. Without publication lag, every past slot inside final coverage is either a bar or _missing_.
   - Replace the HTTP-status messages with `FetchError` messages from `market::fetch_error_text()`.
   - Keep `rebuild_instrument` and `reload_instrument`.
   - Remove `DelayedBarBuilder` (`history.hpp:218`, `main.cpp:171,198`) and `BarSeries::session_so_far` (`types.hpp:119-123`, `chart_view.cpp:207`).
   - **Adjustment**: remove `AdjustMode` from `SeriesKey`, `ChartConfigDialog` (`dialogs.cpp:562,652`), `ChartWindow` (`chart_window.hpp:193`) and `IndicatorHost` (`indicators.cpp:68-88`, fixed to split-adjusted), and remove `apply_splits` and `apply_dividend_adjustment`. Bars arrive split-adjusted from both IB and Alpaca. Dividend adjustment is a possible future feature (IB `ADJUSTED_LAST`).
   - **`QuoteService::watch()`** opens **no** history for any instrument. It registers live demand with the SessionBar channel, and session OHLC and previous close come from the stream (see "Streams first"). Daily history is fetched only when a chart opens it.
   - **`refresh_tick`** (`history.cpp:1076`) stops re-fetching open intraday series every 5 minutes. Finished minute bars arrive on the FinalBars channel (`LiveBar.final`). They're stored in a series **only when their semantics match it** (same provider, feed, price basis, session scope and adjustment); otherwise they're a live overlay, shown but never persisted (e.g. Alpaca live bars over IB history). `refresh_tick` only reconciles: **per series**, a stream gap (reconnect, refused stream, dropped backlog, a symbol that went quiet) or a correction event triggers an authoritative re-fetch of that range. A healthy connection doesn't by itself prove a series is continuous, and an outage is never recorded as coverage. Every open series reconciles once after the session close.
   - **Typed coverage**: a fetch result is covered, empty, or unavailable; an error is never written as empty coverage.
   - Bar writes from the stream are batched: one transaction per minute for all symbols' final bars.
   - **`LocalApi` and Tools → Data Browser**: slim down to `eod`, `intraday`, `search` and `coverage`. Remove `real_time`, `exchange_symbol_list`, `splits` and `div` (`history.cpp:1487-1621`, `dialogs.cpp:1274`).
6. **Bar status bits**: remove `kBarNoTrade`, `kBarPending`, `kBarDelayed`, `kBarAuction` and the alt-source bits and helpers (`types.hpp:72-85`, `types.cpp:109-119`). Keep the values of the bits that remain. Also clean up their rendering and tooltips, including the EODHD "(delayed …)" string, in `chart_view.cpp:172, 1619-1640`.
7. **Store**: write the fresh v1 schemas above, including `broker_contract` and the TEXT `broker_order_id`. Bulk writes (`write_bars` for several instruments, instrument upserts, FTS rebuild) take a batch and run in one transaction on the thread pool. Delete the old migration lists and the alt-bar, `no_trade`, split, dividend and `api_usage` functions. Add the new database file names.
8. **Market**:
   - Remove `from_details`, `set_details_wanted` and the non-US `builtin_sessions`.
   - Keep `"US"` (09:30-16:00 regular, 04:00-20:00 extended, America/New_York).
   - Add `"USOPT"` (09:30-16:00, no extended hours, overridable per contract through `session_regular`).
   - Add **`UsCalendar`**: NYSE holiday rules for New Year's Day (Saturday not observed back to Friday), MLK Day, Presidents' Day, Good Friday (Easter computus), Memorial Day, Juneteenth (from 2022), Independence Day, Labor Day, Thanksgiving and Christmas, with the Saturday→Friday and Sunday→Monday observance rules. 13:00 early closes: 3 July when a weekday (or the preceding Thursday rule), the day after Thanksgiving, and 24 December. A table of special closures (e.g. 2012-10-29/30, 2018-12-05, 2025-01-09). `calendar_day` rows override the rules (Phase 2 fills them from Alpaca, Phase 5 from IB).
   - **`market::ResourceAllocator`** replaces `eodhd::SubscriptionAllocator` here, because `LiveCoordinator` depends on it and `src/eodhd/` is deleted in this phase.
     - Grants demands against the provider's `pools()` using `stream_cost()` per channel, so one shared pool (IB lines) can't be allocated twice, and small pools (tick-by-tick, historical updates) are separate. Returns granted and overflow.
     - Stable priority order, with hysteresis: a holder keeps its grant unless a strictly higher-priority demand needs it.
     - Pinned entries apply within their priority band only; pinned `Chain` rows may use at most a configurable share of a pool (default 50%).
     - Keeps desired, acknowledged and suspended state per subscription, so a reconnect re-requests only what's needed and never churns the full set.
     - Capacity learning is added in Phase 3 (Alpaca 405) and Phase 5 (IB 101).
   - **`market::SnapshotRotator`**, owned by `LiveCoordinator`: refreshes the overflow through `ILiveProvider::snapshot()` (every 15 s, in batches of `snapshot_batch_max()`), except `Chain` demand, which is never rotated. It also **primes** every newly granted subscription with one batched snapshot. The demo provider implements `snapshot()` so it's exercised from this phase.
   - **`LiveCoordinator`** sends providers `DemandDiff`s only, batched over 150 ms, with per-channel flags (see "Streams first and performance").
   - **`market::FeedThread`**: the demo live feed runs on one from this phase, so the threading is tested before real streams arrive. `LiveBarBuilder` and `HistoryService::on_live_bar` move from `subscribe_direct` to ordered queued delivery on the GUI thread (see "Threading and ownership").
   - **`store::StoreWriter`**: all writes to each database go through it.
   - **`market::BlackScholes`** (`market::bs`): written new here, since `swa_demo` has no option pricing (prices, IV solver, greeks).
   - **`market::symbology`**, **`fetch_error_text`** and **`MarketCalendar::apply_overrides`** (see "Shared components").
   - `InstrumentMaster`: drop aliases and `exchange_symbols` and simplify `resolve()` to a ticker or OCC lookup. Replace `ensure_exchange_master` with `ISymbolProvider::refresh_master()`.
9. **Portfolio**: delete `portfolio::compute`, transactions, CSV and splits. Leave `PortfolioPanel` showing "Connect a broker" until Phase 7.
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
      - `symbology` round-trips: OCC compact ↔ padded, canonical ↔ IB ↔ Nasdaq ACT/CQS forms, dotted tickers.
      - `resolve("AAPL")`, `resolve("BRK.B")` and `resolve("AAPL261218C00250000")`.
      - The `underlying_id` NULL binding.
      - `ResourceAllocator`: a shared pool across stocks and options never over-allocated; separate small pools; priority with hysteresis; pinned chain rows capped and unable to starve a chart or ticket; reconnect re-requests only desired-but-unacknowledged subscriptions.
      - Series namespace: TRADES and MIDPOINT, or SIP and IEX, of one instrument and interval never overwrite each other; mismatched streamed bars stay a live overlay.
      - Old files (`market.db`, `market-demo.db`, `user.db`) present at start-up are left byte-for-byte unchanged.
      - Generations: a late callback or replayed hub value from a previous generation is rejected.
      - `LiveCoordinator`: a burst of demand changes within 150 ms becomes one `DemandDiff`; unchanged demands are never re-sent; channel changes appear as `changed`; a hidden dock releases its demand.
      - `SnapshotRotator` primes new subscriptions once.
      - `QuoteService`: watching a stock opens no history; session fields come from SessionBar events.
      - `refresh_tick`: no fetch for a series with an unbroken stream; a stream gap triggers one gap fetch.
      - `LiveTableModel`: 1,000 updates within 100 ms produce one `dataChanged`.
      - `SnapshotRotator`: batching, per-priority intervals, capacity 0 sends everything to snapshots.
      - `RequestScheduler` and `ReconnectPolicy` with an injectable clock (the moved EODHD planner tests, rewritten against the generic rules).
      - `apply_overrides`: a disagreeing day is written and logged; an agreeing one isn't.
12. **Docs**:
    - Rewrite `docs/decisions/0009-…` as the accepted record of this plan: the actual phase order, account scope, no-FX behaviour, contract-id storage in `broker_contract`, streams first, and the order journal. Mark it accepted only once it matches.
    - Mark 0007 superseded, and the publication-lag, `no_trade` and calendar parts of 0008 superseded.
    - Remove EODHD from the README, NOTICE, THIRD_PARTY_NOTICES and `.github/FUNDING.yml` (affiliate link).
    - Update `requirements-traceability.md`.
    - Update 0002: streaming connections run on a `FeedThread` (decode off the GUI thread); REST stays on the GUI thread.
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

## Phase 2: Alpaca stock data (history, live, symbols, calendar) on Linux and macOS

Goal: a real data provider on Windows, Linux and macOS. Charts, watchlist and live bars work against
Alpaca SIP.

1. **Linux build**
   - CI already builds and tests on Linux; keep it green in every phase.
   - What CI doesn't cover is running on the owner's Linux desktop: check the six `_WIN32` branches in `scripting.cpp` (the indicator build pipeline, finding GCC/Clang, CMake and Ninja), then run `--demo` and `--build-indicators` there.
   - Add a `buildlinux.sh` (like `buildmac.sh`) for local builds.
2. **macOS build and desktop run** (owner's M4 Mac mini, Apple Silicon, arm64)
   - CI already builds and tests on macOS (`macos-latest`, which is Apple Silicon) with **Homebrew Qt**, because the prebuilt Qt 6.8 links the removed AGL framework (`ci.yml`). Homebrew's Qt version moves ahead of the 6.8.3 used elsewhere, so record the Qt version used on the Mac in 0009 and keep code within Qt 6.8 APIs.
   - Check `buildmac.sh` builds natively (arm64 only; no universal binary needed for a local build) with AppleClang from the Xcode Command Line Tools and Homebrew CMake and Ninja.
   - Check the `__APPLE__`/`_WIN32` branches in `scripting.cpp`: finding AppleClang, CMake and Ninja (Homebrew installs to `/opt/homebrew/bin`, which a Finder-launched app doesn't have on its `PATH`), the plugin suffix (`cached_module` and `prebuilt_module` both use `.so` on macOS; confirm the plugin CMake produces that name), and loading plugins with `dlopen`. Then run `--demo`, `--build-indicators` and `--prebuilt-indicators` on the Mac.
   - Data directories resolve under `~/Library/Application Support/ShareWatchingApp`; user scripts and the cache files land there.
   - Desktop checks CI can't do: Retina (HiDPI) chart rendering and `--screenshot` output size; menus and shortcuts (Cmd vs Ctrl); ADS docking and floating chart windows across Spaces and full screen.
   - **App Nap and sleep**: with the window hidden or minimised, macOS may throttle timers and network activity. While streams are active the app holds an activity assertion (`NSProcessInfo beginActivityWithOptions`, through a small platform helper), so heartbeats and `SnapshotRotator` keep running. After sleep and wake, streams reconnect through `ReconnectPolicy` and the gap is reconciled.
   - Signing and notarisation aren't needed for local builds and are out of scope for this phase; distribution packaging stays a future item.
3. **Secrets on Linux and macOS** (`base::SecretStore`)
   - Add a QtKeychain backend for non-Windows platforms (libsecret on Linux, Keychain on macOS). QtKeychain is BSD-licensed, which CONTRIBUTING allows. Windows keeps Credential Manager.
   - On macOS, the first read after a rebuild may show Keychain's "allow access" prompt, because an unsigned local build has a new code identity each time. Document "Always Allow" and confirm the key still loads after a rebuild.
   - Fallback when no Secret Service is running: read Alpaca's standard `APCA_API_KEY_ID` and `APCA_API_SECRET_KEY` environment variables. Otherwise keep the key for the session only, with a visible note. Never write it to a plain file.
4. **`swa_alpaca`**
   - Key ID and secret go in `SecretStore` (`broker_alpaca_key_id`, `broker_alpaca_secret`). Settings → Brokers → Alpaca has the key fields, the plan (Basic or Algo Trader Plus) and the rate limit, all declared through the registry (item 9).
   - **Feeds follow entitlements.** Basic gives real-time **IEX** stocks and **indicative** options; Algo Trader Plus gives **SIP** and **OPRA**. The stock feed choice offers only what the plan includes; a 409 (insufficient subscription) at stream auth or a 403 on REST marks that feed not entitled and shows it, instead of failing silently. A feed change opens a new series (see schema), so IEX and SIP bars never mix.
   - **Endpoint matrix** (recorded in 0009 with hosts, paging and limits): market data (bars, snapshots, option snapshots) on `data.alpaca.markets`; assets, calendar and option contracts on the Trading API host (`api.alpaca.markets`, or `paper-api.alpaca.markets` for paper keys); streams on `stream.data.alpaca.markets`.
   - Publishes `BrokerStatusTopic{"alpaca"}`; the shared status-bar widget shows "Alpaca: connected · sip".
   - All REST calls go through `market::RequestScheduler` over `market::HttpTransport`, configured with the plan's published limit (a registry setting, default 200 per minute, raised for Algo Trader Plus) and 429 → pause until the rate-limit reset header. No Alpaca-specific limiter.
   - One `AlpacaPager` helper, configured per endpoint from the matrix (request parameter, response field, maximum page size, or no paging at all, e.g. `/v2/assets` returns one list).
   - Error mapping to `FetchError`, keeping distinct causes distinct: 401 → bad credentials (`Auth`); 403 or stream 409 → feed not entitled (`NotEntitled`); 422 → invalid parameters (`Other`, logged as a bug); an empty result or an unknown-symbol message → `UnknownSymbol`; 429 → `Pacing`; network failure → `Disconnected`. (`FetchError` gains `Auth`.) User text comes from `fetch_error_text()`.
   - **Budget for active work**: the scheduler keeps part of the rate limit (default 20%) for interactive requests (opening a chart or chain), so background work and diagnostics can't use it all.
   - Build `market::BrokerContractCache` and `base::InflightMerger` here (Alpaca is their first user; see "Shared components").
5. **`AlpacaHistoryProvider : IHistoryProvider`**
   - Stock bars with `feed=sip&adjustment=split&limit=10000`, paged (`page_token`). It uses its own `market-alpaca.db`. Pages are parsed on the thread pool and each is written in one transaction.
   - Requests for several symbols with the same interval and range (e.g. restoring a layout) use the multi-symbol bars endpoint.
   - It reuses `parse_alpaca`, **saved in Phase 1 before `src/sources` is deleted**, and generalised. Stock and option bars share the JSON shape, so this one parser will also serve option bars when option charts are added (Future phases):
     - Take the bar length from the `SourceInterval` (not a fixed 1 minute); map daily timestamps through `daily_bar_time`.
     - **Don't drop** the in-progress bar (the old `finish_bars` did). `HistoryService` marks it provisional.
   - Extended hours are included, as with IB.
   - **Splits** (provider-neutral, in `HistoryService`, so IB reuses it in Phase 5): re-fetch the **newest stored final daily bar** for its exact date and compare closes, **at most once per instrument per day** (not on every open). A single close difference isn't enough to invalidate: a ratio beyond 1% must be confirmed by corporate-action evidence (Alpaca's corporate actions endpoint) or by two stored bars showing the same ratio. Then that instrument's series are cleared and `rebuild_instrument` runs. `fetch_splits` is removed from the interface.
6. **`AlpacaLiveProvider : ILiveProvider`**
   - The SIP WebSocket runs on a `FeedThread` with `Content-Type: application/msgpack`, decoded by `market::msgpack` (built here).
   - **Channels per demand** (see "Streams first and performance"):
     - Trades → `trades` (corrections and cancels come with it: applied to the forming bar, or a closed bar is marked for re-fetch).
     - Quotes → `quotes`, only for demands that show bid/ask.
     - SessionBar → `dailyBars`; the previous close comes from one multi-symbol stock snapshot call when symbols are first subscribed.
     - FinalBars → `bars` + `updatedBars`, published as `LiveBar.final`. Stored as final only in the matching series (Alpaca, same feed, trades, extended, split); otherwise a live overlay. An `updatedBars` message authoritatively replaces the stored bar; a correction or cancel for a stored bar triggers a re-fetch of that minute.
   - `apply(DemandDiff)` sends incremental `subscribe`/`unsubscribe` messages only for what changed.
   - **Pools**: `stock_symbols` (unlimited on Algo Trader Plus, 30 on Basic, from the registry plan setting); `option_quotes` is added in Phase 3. Snapshots cost no pool units (REST). `snapshot()` calls the multi-symbol stock snapshots endpoint (and, from Phase 3, option snapshots); `snapshot_batch_max()` is the endpoint's symbol limit; results are per symbol. Overflow and priming go through the shared `SnapshotRotator`; the provider has no polling loop.
   - **Connection limit**: Alpaca's docs say the number of connections *to a single endpoint* depends on the subscription, and for most subscriptions it is **1**. A second connection gets `[{"T":"error","code":406,"msg":"connection limit exceeded"}]`. So the Windows and Linux instances can't both stream stocks, and neither can another tool using the same account. The limit is per endpoint, so one stock stream (`v2/sip`) and one option stream (`v1beta1/opra`) can run side by side.
     - Map 406 to `FeedStatusTopic` "Alpaca stream in use elsewhere" and put `ReconnectPolicy` in its "refused: retry slowly" state (e.g. 60 s). While refused, the provider reports stock capacity 0, so `SnapshotRotator` keeps the watchlist fresh with no extra code.
     - Also handle 402 (auth failed → `Auth`), 405 (symbol limit exceeded → capacity learning and overflow to snapshots), 407 (slow client → gap marked, reconnect, reconcile) and 409 (insufficient subscription → feed not entitled).
     - The exact limit for the owner's plan isn't published per plan; a two-connection test in this phase confirms it and goes into 0009.
   - Reconnect through `market::ReconnectPolicy` and resubscribe the current demand set.
7. **Symbols** (provider-neutral)
   - The master list comes from Nasdaq Trader's public symbol directory (`nasdaqlisted.txt`, `otherlisted.txt`), downloaded on first run and then daily. Parse pipe-delimited rows; skip test issues; ETF flag → `kind`. The parser lives in `swa_market` so IB uses it unchanged.
   - The exact ACT/CQS symbol forms are confirmed from the file spec; `market::symbology` converts them to the canonical `BRK.B`.
   - Alpaca's `/v2/assets` (active US equities) is the fallback if the files can't be fetched, and a cross-check for tradability.
   - Typed search: local FTS, then any registered provider's remote search for misses (none for Alpaca; IB adds `reqMatchingSymbols` in Phase 5).
   - _Check the Nasdaq files' terms of use in this phase._
8. **Calendar**: fetch `/v2/calendar` for the coming months daily and pass the days to `MarketCalendar::apply_overrides("alpaca", days)`.
9. **`BrokerRegistry` and provider selection** (see "Adding a broker later")
   - Registry entries for Demo and Alpaca. Alpaca's key ID, secret, feed and rate limit are declared as registry settings fields, and Settings → Brokers is built from them. IB adds its entry in Phase 4 without touching the dialog.
   - `--alpaca` on the command line; Settings → Brokers → "Use for": stock history / live stocks / option chain, each listing the registered entries that provide it. Only Alpaca (and Demo) exist until Phase 4.
   - Default as in the architecture section: IB when configured, otherwise Alpaca.
10. **Tests**:
   - Paging and parsing on synthetic JSON (multi-page, in-progress bar kept, daily timestamps).
   - Error mapping keeps auth, entitlement, invalid-parameter and unknown-symbol cases apart; the scheduler's Alpaca configuration (rate, 429 pause, interactive reserve) through the fake `HttpTransport`.
   - Pager: each endpoint's paging from the matrix, including unpaged endpoints.
   - Entitlement: a Basic plan never subscribes SIP; a 409 marks the feed not entitled; switching IEX → SIP opens a new series.
   - WebSocket auth, subscription changes and the 406 refusal against the generalised `FakeWsServer`; while refused, the watchlist is refreshed by `SnapshotRotator`.
   - Nasdaq file parser on a synthetic sample (test issues skipped, ETF flag, dotted symbols).
   - Parsing a synthetic `/v2/calendar` response into `CalendarDay`s (the override logic is tested once, in Phase 1).
   - Split check: a synthetic ratio change triggers the rebuild; a normal day doesn't.
   - `SecretStore` environment-variable fallback.
   - `msgpack` decoder: every type used by the streams, truncated input, nested maps and arrays.
   - Channel mapping: a watchlist-only symbol subscribes `trades` + `dailyBars`, not `quotes`; opening a ticket adds `quotes`; closing it removes them; a `DemandDiff` produces one incremental message.
   - Stream bars: `bars` and `updatedBars` stored only in the matching series; `updatedBars` replaces a stored bar; a correction arriving after a bar was stored triggers a re-fetch; a mismatched series gets an overlay only; `refresh_tick` sends nothing while the series' stream is unbroken, and one gap fetch after a slow reconnect.
   - Split probe: at most one per instrument per day; a single differing close without evidence doesn't invalidate.
   - **`[perf]` budget test** (see "Streams first and performance"), run in CI on all three platforms.

**Exit criteria**:

- On Windows, **Linux and macOS** (M4 Mac mini): AAPL 1m, 5m, 1h and 1d charts load from Alpaca with extended hours.
- Reopening a chart sends zero history requests, and an open chart sends none while its stream is unbroken.
- The watchlist streams live, including session high/low/previous close, with no history requests for watched symbols.
- The `[perf]` budget test passes.
- On Linux, the key survives a restart (QtKeychain) or is read from the environment. On macOS, it survives a restart and a rebuild (Keychain).
- On macOS: `--demo`, `--build-indicators` and `--prebuilt-indicators` work when launched from Finder as well as from a terminal; streams keep running with the window hidden for 10 minutes; after sleep and wake they reconnect and the gap is filled.

---

## Phase 3: Options (instruments, chain service, Option Chain window) on demo and Alpaca

Tests: `tests/app/test_options.cpp`, plus `[alpaca][options]`, `[live][options]` and the 200-row `[perf]` case.
Deviations (also in decision 0002): the market cache moves to schema version 2
(`chain_fetch` and `option_oi` tables: the per-day contract cache and open interest survive restarts);
`OptionTick` gains `previous_close`; the chain's contracts come from the history provider (they're cached in
its market db), and its rows stream through the live provider; `--option-chain` opens the window at start-up
(for screenshot smoke tests).

Goal: the full option chain UI, working offline (demo) and on Alpaca. IB plugs in its provider in
Phase 6. Trading actions in the chain are added in Phase 8.

1. **`AlpacaOptionChainProvider : IOptionChainProvider`**
   - `expiries()`: the option contracts endpoint (`/v2/options/contracts`, active, by underlying, paged at the endpoint's maximum page size) grouped by expiry, returning a `ChainSpec` with strikes and every option root with its multiplier (`size`).
   - `contracts(expiry)`: the same endpoint filtered by expiry, returning `QVector<Instrument>` (OCC symbol, which Alpaca already uses in compact form; multiplier; `option_root`; the previous day's open interest). Alpaca's asset ids go to `BrokerContractCache`. The provider stores nothing else; `OptionChainService` does.
2. **Option quotes on Alpaca: streamed** (in `AlpacaLiveProvider`, not the chain provider)
   - A second `FeedThread` connection to the option stream (`v1beta1/opra`), MessagePack only (JSON gets error 412), decoded by the Phase 2 `market::msgpack`. It's a separate endpoint, so it doesn't count against the stock stream's connection limit.
   - Pool `option_quotes` = **1,000 quote subscriptions** on Algo Trader Plus (200 on Basic; real-time OPRA only on Algo Trader Plus, indicative on Basic, labelled as such), from the registry plan setting. `*` isn't allowed for option quotes (413), so subscriptions are always explicit. Error 405 (symbol limit exceeded) lowers the pool through `ResourceAllocator`'s capacity learning (built here; IB reuses it in Phase 5).
   - Quotes → `quotes`; Trades (last, volume) → `trades`, only for rows that show Last or Volume.
   - **IV and greeks are computed locally** from the streamed mid, the underlying's streamed price and time to expiry, with `market::BlackScholes` (a settings value for the risk-free rate; no dividends). Throttled to at most 2 recomputes per second per contract, on the feed thread. Published with `greeks_source = local` and labelled "model (local)" in the chain. Black-Scholes on American options is approximate; the label says so in its tooltip.
   - `snapshot()` (option snapshots endpoint) only primes missing fields of new subscriptions and refreshes overflow beyond the pool.
   - **Greeks cross-check is diagnostics traffic**, not snapshot rotation: a separate low-priority scheduler class with its own small budget, every 60 s for visible rows only, paused when the interactive reserve is under pressure. Differences beyond a threshold are logged (and shown by the Phase 9 compare tool).
   - OI comes from the contracts data (daily).
3. **`OptionChainService`** (`swa_options`)
   - Holds the underlying, class, expiry, strike count and centre.
   - **Default class**: `default_root(spec)`, the one rule for every provider: root equal to the underlying ticker with multiplier 100, never the alphabetically first (this avoids adjusted classes such as `AAPL1`). The window shows a class selector when there is more than one.
   - Stores contracts with `InstrumentMaster::upsert_chain()` and fetches through `InflightMerger`, so concurrent requests are merged. **Keys include provider, feed and option root**: `(provider, feed, underlying, expiry, root)`.
   - **Generations**: changing provider, underlying, expiry or class bumps the chain's generation; results and quotes tagged with an older generation are dropped, and the rows' per-field values are cleared until the new provider delivers. This also catches a late callback after an IB → Alpaca switch on the same expiry.
   - Registers an independent `ChainUnderlying` demand for the underlying's price (used for centring and greeks), not borrowing a chart's or the watchlist's.
   - **Centre** is the strike closest to the underlying's last price (`SnapshotTopic`). Re-centres when the price moves more than 1 strike for 10 s, or when the user presses _Centre_.
   - Visible contracts = strike count × 2 (call and put). They register `Chain` demand, pinned, like any other live demand. **There is no separate refresh mode**: with the provider's option capacity, `ResourceAllocator` decides what streams. Rows beyond it are **not streaming**: shown dimmed with values blank (or their last streamed value, marked stale), and not refreshed by snapshots (owner decision). New rows are still primed once with missing fields. Alpaca (1,000), demo and IB (Phase 6, its line capacity) all stream up to capacity. The strikes dropdown marks counts that exceed the current capacity.
   - The dock registers demand only while visible; switching to another tab releases it.
   - Contract lists are cached by `(provider, feed, underlying, expiry, root)` with `chain_fetched_at` and reused within the trading day.
   - Expiry changes are debounced by 250 ms. A response for an underlying or expiry the user has already left is dropped.
   - Publishes rows as `OptionTickTopic`.
4. **Option Chain window** (`option-chain-panel`, View menu):
   - **Placement** (owner decision, after the side panels became a 15% column): a setting in Settings → Charts, "Option chain opens: Docked below the charts (default) / Floating". Docked means its own dock area under the chart windows, not a tab in the side-panel column, which is too narrow for calls, strike and puts.
   - **Toolbar**:
     - Symbol box with a link-colour button (`ui::LinkButton`, as on charts and panels). **The chain only receives** (owner decision): when a chart or a panel sends a symbol to its colour, the chain follows it (an option symbol is followed by its underlying). **Choosing a colour loads that colour's current symbol at once** (the symbol of the colour's charts; if the colour has no chart, the chain keeps its symbol). The chain never sends symbols and never opens charts. New workspaces start it Red, like the watchlist and portfolio.
     - **Expiry dropdown**: every listed expiry as "Fri 18 Dec 2026 · 14d · M". M = monthly (third Friday), W = weekly. Expired ones are hidden.
     - **Strikes dropdown**: 6, 10, 16, 20, 30, 40, All. Default 10; the last choice is remembered.
     - _Centre_ button, underlying last/change, "streaming N · not streaming M" (from the allocator, the same for every provider), and "IV/greeks: local" or "broker" for the greeks' origin.
   - **Table**: calls on the left, strike in the middle, puts on the right.
     - Default columns per side: Bid, Ask, Last, Volume, OI, IV, Delta.
     - Optional columns: Gamma, Theta, Vega, Change, Mid.
     - Columns are movable and remembered (`remember_columns`).
     - In-the-money cells are shaded, with a separator line at the underlying price carrying the price as a pill.
     - Built on `ui::LiveTableModel` (updates applied at up to 10 Hz in one `dataChanged`), so "All" strikes at full OPRA rates stays smooth.
     - Row heights follow the interface font (`follow_font_row_height`, Settings → Display), like the watchlist.
   - **Interaction** (this phase):
     - Context menu: Add to watchlist. (Charting option contracts is deferred; see Future phases.)
     - Row selection shows the contract in a footer ("AAPL 18 Dec 26 250 C · ×100").
     - Buy/Sell (double-click Bid/Ask, context menu Buy…/Sell…) are added in Phase 8.
5. **Options elsewhere**:
   - Watchlist accepts OCC symbols (and "Add to watchlist") and has optional IV and Delta columns. Option rows display as "AAPL 18 Dec 26 250 C" (OCC code in the tooltip), and an optional Source column shows the feed, "delayed" or the snapshot age. Option rows never open history (see the Phase 1 `QuoteService` change). They take the same live path as stocks (streamed or rotated).
   - **Clicking an option row in the watchlist sends its underlying ticker** to the charts in the watchlist's colour (owner decision), so the link colours never open a chart of a contract. The chart's symbol search leaves options out. Option contract charts stay deferred (Future phases).
6. **Demo**: synthetic chains for each demo underlying. Weekly and monthly expiries for 8 weeks; strikes every 1/2.5/5 depending on price. Black-Scholes prices and greeks on the underlying's existing `price_at()` path (`demo.cpp:226`), with bid/ask spreads, so the chain works offline.
7. **Tests**:
   - Expiry labels (monthly detection, days to expiry across DST).
   - Centring and re-centre debounce.
   - Strike-count window at both ends of the strike list.
   - Expiry debounce and stale-response drop; per-day contract cache; concurrent fetches merged.
   - `default_root` on synthetic specs (standard plus adjusted roots, alphabetical traps).
   - `upsert_chain`: underlying stored first, `option_root` and multiplier kept.
   - Alpaca contracts and option snapshot parsing on synthetic JSON.
   - Chain rows within and beyond capacity (pinned rows stream, the rest show as not streaming and are never rotated); new rows are primed once.
   - Alpaca option stream against `FakeWsServer` in MessagePack: auth, explicit subscriptions, 405 lowering capacity.
   - Local greeks: `BlackScholes` IV solver and greeks against hand-computed values; recompute throttle; each greek carries its own time and origin.
   - Hiding the dock releases its demand.
   - **Switch gate**: switch the chain provider twice on the same expiry with requests in flight; inject delayed callbacks, a snapshot older than a stream tick, and an alternate option class. No stale provider's value is shown as current or used by any check.
   - Greeks cross-check stays within its diagnostics budget and pauses under interactive load.
   - UI test: the dock shows 2 × N rows with the expected columns in demo.
   - UI tests: the chain follows symbols sent to its colour (an option symbol by its underlying) and never sends; choosing a colour loads that colour's symbol; a watchlist option row sends the underlying; the placement setting docks the chain below the charts or floats it.
   - `[perf]`: the budget test gains a 200-row chain at full update rate.

**Exit criteria**:

- In demo and on Alpaca (Windows, Linux and macOS), the AAPL chain loads for a chosen expiry.
- Strike count and expiry change live.
- Greeks, IV and OI fill in; Alpaca rows stream (status shows "streaming N").

---

## Phase 4: Clean-room IB client (`src/ib/`)

Written fresh in C++. IB's public pages do not document the wire format, so message layouts come from a
loopback capture of the owner's own Python app against paper TWS and from `ib_async` (BSD-2-Clause) as a
reference, as the owner decided on 2026-12-09 (0009, "Phase 4 Step 0"). Nothing is copied from IB's SDK.
Unit tests use a scripted fake server with hand-written frames; no recorded IB traffic is committed.

**Two targets, one boundary (decision 0010).** The protocol is split from the adapters so the protocol core
can be extracted into its own repository and released independently if that ever pays off. We don't extract
it now: the adapters lean on `RequestScheduler`, `ReconnectPolicy`, `FeedThread` and
`BrokerContractCache`, the size of the core depends on what Step 0 finds, and one maintainer would carry two
release pipelines. Revisit after Step 0 and Phase 5.

- **`swa_ibproto`** (`src/ibproto/`, namespace `ibproto`) holds `ib_wire`, `ib_messages`, `ib_errors` and
  `ib_connection`. It depends on Qt Core and Qt Network only. No `swa_base`, `swa_hub` or `swa_market`
  types cross its API: instruments, bars and errors use plain structs defined in the target
  (`ibproto::Contract`, `ibproto::Bar`, `ibproto::Error`). It owns no threads, timers or reconnects; the
  caller says which thread the `Connection` lives on. Its tests (`[ibproto]`) need only `FakeIbServer`.
- **`swa_ib`** (`src/ib/`) holds `IbClient` (puts a `Connection` on a `market::FeedThread`, applies
  `market::ReconnectPolicy`, the heartbeat and `BrokerStatusTopic`), `ib_pacer`, `ib_contracts`, and from
  Phase 5 the providers, account and orders. It converts between `ibproto` structs and the `swa_market`
  types. Nothing in `swa_market` or above includes an `ibproto` header except through `swa_ib`.
- A CMake check fails the build if `swa_ibproto` links anything other than Qt.

**Step 0: go/no-go spike, before the adapter design is committed.** A fake server only confirms the
client's own assumptions, not compatibility with current TWS/Gateway. So first, on a supported **paper**
TWS or Gateway build, prove that the permitted public references are enough for the chosen protocol
version and messages: the handshake, one contract-details request, one historical-data request, and one
order preview (`whatIf`). Record in 0009 the source of every message layout used (provenance) and
anything that isn't publicly documented. If the clean-room constraint prevents a message the plan needs,
stop and re-scope with the owner (for example: drop that feature, or reconsider the SDK decision) before
writing the rest of `src/ib/`.

| File                     | Responsibility                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| ------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ib_wire.{hpp,cpp}` (`swa_ibproto`) | Framing. 4-byte big-endian length prefix; fields are NUL-terminated ASCII. `FieldWriter` and `FieldReader` (int, double, `Decimal` as a string to `double`, bool, empty = unset, `DBL_MAX`/`INT_MAX` sentinels for unset). Handshake: `"API\0"` + length-prefixed `"v<min>..<max>"`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| `ib_connection.{hpp,cpp}` (`swa_ibproto`) | `QTcpSocket` wrapper: connect, version negotiation, `startApi(clientId)`, wait for `nextValidId` and `managedAccounts`, request-id allocator, dispatch table from incoming message id to a typed callback. Fail-closed on bad frames (emits `protocolError`). No threads, timers or reconnect logic |
| `ib_client.{hpp,cpp}` (`swa_ib`) | Runs a `ibproto::Connection` on a `market::FeedThread` (decoding off the GUI thread; 0002 is updated for streams). Callbacks reach services through the hub or queued connections, so order and account handlers still run on the GUI thread.<br>Reconnects through `market::ReconnectPolicy` (1, 2, 4, 8, 16 s, then every 30 s; a refused version retries every 60 s) and a heartbeat (`reqCurrentTime` every 30 s; 10 s with no reply means reconnect).<br>Publishes `BrokerStatusTopic{"ib"}`                                                                                                                                                                                                                                                                                               |
| `ib_messages.{hpp,cpp}` (`swa_ibproto`) | Encoders and decoders for only the messages we use; the complete request/cancel/callback inventory below is the contract for Phases 4–8 and is checked against the pinned version in Step 0. **Out**: reqMktData/cancelMktData, reqMarketDataType, reqTickByTickData/cancelTickByTickData, reqHistoricalData (incl. keepUpToDate)/cancelHistoricalData, reqHeadTimestamp/cancelHeadTimestamp, reqContractDetails, reqMatchingSymbols, reqSecDefOptParams, reqMarketRule, reqPositions/cancelPositions, reqAccountUpdates (subscribe/unsubscribe), reqAccountSummary/cancelAccountSummary, reqPnL/cancelPnL, reqPnLSingle/cancelPnLSingle, reqExecutions, reqAllOpenOrders, reqCompletedOrders, reqIds, placeOrder, cancelOrder, reqCurrentTime. **In**: tickPrice, tickSize, tickString, tickGeneric, tickOptionComputation, tickSnapshotEnd, tickReqParams, marketDataType, tickByTickAllLast, error, nextValidId, managedAccounts, contractDetails(+End), historicalData(+End), historicalDataUpdate, headTimestamp, symbolSamples, securityDefinitionOptionParameter(+End), marketRule, position(+End), updateAccountValue, updatePortfolio, updateAccountTime, accountDownloadEnd, accountSummary(+End), pnl, pnlSingle, execDetails(+End), commissionReport, openOrder(+End), orderStatus, completedOrder(+End), currentTime. **Malformed, unknown-layout or oversize frames fail closed**: the connection is dropped and reconnected, never partially parsed |
| `ib_errors.{hpp,cpp}` (`swa_ibproto`) | Classifies error codes (connectivity, informational, pacing, order, entitlement) and gives user text; `swa_ib` maps the class to `FetchError`, broker state or order state. Covers at least: 1100/1101/1102 (connectivity), 2104/2106/2158 (data farm OK, informational), 502/504 (not connected), 101 (max tickers), 162 (historical data error or pacing), 165, 200 (no security definition), 201/202 (order rejected or cancelled), 321 (request validation, e.g. read-only API), 354 (not subscribed), 10167/10168 (delayed data), 10197 (competing live session), 399 (order warning). **Each code is checked against IB's published list while implementing**                                                                                                                                                                                                                          |
| `ib_pacer.{hpp,cpp}` (`swa_ib`) | **IB's rules for the shared `market::RequestScheduler`**, not a separate queue. Outgoing messages: a 45-per-second bucket (IB's limit is 50). Historical requests (priorities from `market::RequestPriority`): no identical request within 15 s; no more than 5 per contract per 2 s; at most 60 per rolling 10 minutes; at most 40 open at once.<br>Error 162 with a pacing message triggers a 60 s pause and a re-queue                                                                                                                                                                                                                                                                                                                                                                                           |
| `ib_contracts.{hpp,cpp}` (`swa_ib`) | Resolves an `Instrument` to a contract with `reqContractDetails` (`STK`/`SMART`/`USD` with `primaryExch`; `OPT` by OCC `localSymbol`; symbol forms from `market::symbology`). Stores `con_id`, `min_tick`, `market_rule_id`, `trading_class`, `liquidHours` and `timeZoneId` through `market::BrokerContractCache` (broker "ib"); `option_root` and `session_regular` also go on the `instrument` row. Concurrent requests for one contract are merged by `base::InflightMerger`                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |

**Server version**: negotiate a **narrow** range, ideally a single version.

- It must support `Decimal` sizes, UTC `endDateTime` and every message above, and sit below IB's protobuf transition.
- That keeps the `serverVersion >= X` field branches in `placeOrder`, `openOrder`, `contractDetails` and `execDetails` to one known layout.
- Require a modern TWS/Gateway (10.19 or later; the exact minimum is fixed from IB's docs).
- **Pinned version matrix**: the TWS/Gateway builds tested on paper are listed in 0009. On connect, a server version outside the supported range is refused with a clear message (fail closed), not tried.
- The pinned version and the minimum TWS build go into 0009.
- If IB later requires protobuf, add it then (protobuf is BSD-3, which is allowed).

**Connection settings** (declared as IB's `BrokerRegistry` fields): host (127.0.0.1), port (7497 = TWS paper; 7496 TWS live; 4002/4001
Gateway), client id (default 17), auto-connect on start. The Settings → Brokers page shows the
TWS-side requirements: _Enable ActiveX and Socket Clients_ on, _Read-Only API_ off (only for
trading), 127.0.0.1 trusted.

- **Loopback by default.** The IB API connection is unencrypted, and a TWS trusted-IP entry isn't encryption. A remote host is allowed only through a protected transport the owner sets up (e.g. an SSH tunnel that ends on the TWS machine's loopback), and only with an explicit opt-in on the Brokers page. **Over a remote connection, trading is disabled** unless the owner separately approves that transport for trading. Each app instance needs its own client id.

**Tests** (`[ib]`):

- A `FakeIbServer` built on `QTcpServer` speaks the framing with hand-written scripted replies. `[ibproto]` tests (framing, handshake, decoding, dispatch, fail-closed) run against it with no `swa_*` dependency; `[ib]` tests cover `IbClient`, the pacer and the contract cache.
- Cases: handshake and version negotiation; framing over split and merged TCP reads; decoding unset sentinels; reconnect after the server drops; heartbeat timeout; error routing by request id; IB's scheduler rules (15 s identical, 5 per contract per 2 s, 60/10 min, 162 pause) with an injectable clock. The scheduler and reconnect mechanics themselves are tested once, in Phase 1.

**Exit criteria**: Step 0 passed and its provenance recorded; `swa_ibproto` builds with Qt only (Step 0 runs against TWS paper on Windows; the Mac repeats the handshake against the macOS build of TWS or Gateway, and both builds go in the version matrix). Tests pass on Windows, Linux and macOS. On Windows **and the Mac mini**, `ShareWatchingApp --ib` against TWS **paper** on loopback connects and logs the server version and accounts. The status bar shows "IB: connected · paper DU•••123". An unsupported server version or a malformed frame is refused. If the owner chose the remote route, the Linux machine connects through the protected tunnel, data only.

---

## Phase 5: IB stock data (history, live, symbols, calendar)

Provisional choices and measurements as built: decision 0009, "Phase 5 as built".

1. **`IbHistoryProvider : IHistoryProvider`**
   - `fetch(in, iv, from, to)` becomes `reqHistoricalData(end=to, duration, barSize, whatToShow, useRTH=0 for stocks / 1 for options, formatDate=2)`. Bars outside `[from, to)` are trimmed.
   - `endDateTime` is sent as **UTC `yyyyMMdd-HH:mm:ss`**, with one documented exception: `keepUpToDate=true` requests must leave it **empty**.
   - `whatToShow` is TRADES for stocks. Option charts (and with them MIDPOINT history) are deferred; the series namespace keeps its `price_basis` column so they can be added later without a schema change.
   - Interval sizes: 1m → "1 min", 5m → "5 mins", 1h → "1 hour", 1d → "1 day".
   - Starting `max_range_days`: M1 = 30, M5 = 180, H1 = 730, D1 = 10950 (the longest paper TWS accepted, 0009 measurements; first guess 7/30/180/3650). Error 162 "too large" halves the segment.
   - `reqHeadTimestamp` runs once per instrument and is stored in `instrument.earliest_t`. Ranges before it are recorded as covered and empty, so they are never requested.
   - Daily bars come back as `yyyyMMdd`. Map them with `MarketCalendar::daily_bar_time`.
   - The newest bars are provisional, as today (`kFinaliseMs`).
   - **Splits**: we expect IB TRADES history to be split-adjusted (to verify). The provider-neutral newest-stored-daily-bar check from Phase 2 applies unchanged.
   - **RTVolume caveat** (recorded in 0009): `233` is sampled (about 250 ms) and misses some odd-lot prints. Forming bars built from it are approximate; the active chart uses tick-by-tick instead, and finished bars come from `keepUpToDate` (FinalBars), not from a periodic historical refresh. Since 2026-12-15 trades come from RT Trade Volume (`375`) and tick-by-tick "Last", which leave out the trades IB's own bars leave out, and IB's keepUpToDate bar is the one a chart shows (0009, "IB trades filtered like IB's own bars").
2. **IB pools for `ResourceAllocator`**: `lines` (shared by stock and option `reqMktData`, plus `keepUpToDate` and snapshots if Phase 5 measures that they hold lines), `tick_by_tick` (a small separate pool), and any limit measured for concurrent historical updates. Capacity learning from error 101 applies to `lines`; see the next item.
3. **`IbLiveProvider : ILiveProvider`**
   - Granted instruments get `reqMktData` (generic tick `375` RT Trade Volume for stocks; `233` RTVolume until 2026-12-15), always with `regulatorySnapshot=false` (regulatory snapshots are billed per request).
   - Published as `TradeTopic` (from RT Trade Volume) and `QuoteTopic` (bid/ask ticks), so `LiveBarBuilder` and `QuoteService` work unchanged.
   - **SessionBar** from the same subscription: ticks 14 (open), 6 (high), 7 (low), 9 (previous close) and 8 (volume) fill the session fields. No history for watched symbols.
   - **Active chart symbol**: `reqTickByTickData(Last)` (AllLast until 2026-12-15: it adds combo, derivative and average-price trades) replaces RT Trade Volume, so every trade reaches the forming bar; a print IB marks unreported adds volume only. IB allows only a few tick-by-tick subscriptions (the number and whether they use lines are measured in this phase); the rest stay on RT Trade Volume.
   - **FinalBars**: charted intraday series use `reqHistoricalData(keepUpToDate=true)` (empty `endDateTime`) after their initial load. `historicalDataUpdate` messages update the forming bar; when an update arrives for a **later** bar time, the previous bar is finalised and published as `LiveBar.final`, and any late update for an already-finalised bar is ignored. On an error that ends the subscription (bust, reconnect, pacing), the request is restarted and the gap reconciled. Whether `keepUpToDate` uses a market data line is measured in this phase; if it does, it costs a `lines` unit.
   - `snapshot()` sends one-off `reqMktData` snapshots for the batch `SnapshotRotator` hands it (stocks now, options in Phase 6), published marked "snapshot". **Snapshot requests always send an empty generic tick list**: IB refuses snapshots with generic ticks (error 321). Values a snapshot doesn't carry (e.g. open interest) show "—". This rule is stated here once and applies to options too.
   - **Capacity**: the `lines` pool size comes from the IB registry field "market data lines" (default 100), editable in Settings → Brokers (e.g. after buying a Quote Booster). `BrokerStatusTopic` carries "lines 64/100".
   - **Reallocating**: `apply(DemandDiff)` touches only changed lines: send their `cancelMktData` first, wait about 200 ms, then the new `reqMktData`.
   - **Snapshots and lines**: IB snapshots are per contract (`snapshot_batch_max()` = 1), so a 400-contract overflow is 400 requests, not one. If a snapshot holds a line until `tickSnapshotEnd` (measured in this phase), `snapshot_cost()` returns a `lines` unit and `SnapshotRotator` stays within its snapshot budget; each snapshot has a deadline (e.g. 11 s) after which it's cancelled and marked failed. Real per-field ages are shown; no fixed interval is promised.
   - **Learning from error 101**: lower the capacity for this session at once. Persist the lower value only when no cancels went out in the previous 1 s (so a transient 101 during churn doesn't ratchet it down), and never persist below 10.
   - **Entitlement**: `reqMarketDataType` sets the market data type for the **session**, affecting later requests, so delayed fallback is modelled at the adapter/session level, not per instrument. On 354 or 10167 for an instrument, the adapter marks that instrument not entitled; whether to switch the session to delayed-when-unavailable (type 3) is decided after measuring its effect on existing real-time subscriptions in this phase. Delayed values are always labelled "delayed" and are never eligible for live order checks.
4. **Symbols**
   - The master list is the Nasdaq Trader list from Phase 2, unchanged (`market-ib.db` gets its own copy).
   - Typed search: local FTS first, then `reqMatchingSymbols` (1 per second) for misses.
   - Contracts are resolved lazily (Phase 4 contract cache).
5. **Calendar**: on first contract resolution each day, parse `ContractDetails.liquidHours` for SPY into `CalendarDay`s and pass them to `MarketCalendar::apply_overrides("ib", days)`. Each market database has its own `calendar_day`, so IB's days never compete with Alpaca's.
6. **Defaults**: once an IB connection is configured, the "Use for" defaults switch to IB (stock history on the next restart, live stocks at once). An explicit Alpaca choice is kept.
7. **Measure, then decide** (record results in 0009). Use the Alpaca history cached since Phase 2 as a baseline for each:
   - Does IB omit empty intraday bars? If yes, the "runs under 15 minutes are quiet" rule applies to all stock intervals.
   - Volume units (compare a known day's volume; check `ContractDetails` size multiplier).
   - Maximum durations per bar size.
   - Tick-by-tick subscription limit and line use; `keepUpToDate` line use; whether snapshots hold a line.
   - Split adjustment.
8. **Tests**:
   - `FakeIbServer` scripts for history segmentation, trimming, head timestamp, the pacing back-off and the 162 halving.
   - `keepUpToDate`: empty `endDateTime`; `historicalDataUpdate` rollover finalises the previous bar; a late update for a finalised bar is ignored; restart after an ending error.
   - **Pool gate** (simulated): 100 shared lines, mixed stocks and options, a 400-contract expiry, slow and missing snapshot completions, and a reconnect. Checks: the combined budget is never exceeded, no starvation of charts or an open ticket, truthful quote ages, and no repeated full-demand churn.
   - `ResourceAllocator` capacity learning from 101 (no persisting during churn, floor of 10).
   - Live ticks into TradeTopic, QuoteTopic and then 1-minute bars.
   - `snapshot()` for a rotated batch: requests carry no generic ticks.
   - Parsing `liquidHours` into `CalendarDay`s.
   - Provider defaults: IB configured → IB; explicit Alpaca choice kept.

**Exit criteria**:

- Against TWS paper, on Windows **and the Mac mini** (loopback): AAPL 1m, 5m, 1h and 1d charts load with extended hours.
- Reopening a chart sends zero historical requests.
- The watchlist streams live.
- Exceeding the capacity shows watchlist rows as snapshot rows rather than errors.

---

## Phase 6: IB option chain provider

Goal: the Phase 3 chain window runs on IB, streaming within the line capacity.

The chain provider follows "Use for: option chain" and switches at once. As built: decision 0009, "Phase 6 as built".

1. **`IbOptionChainProvider : IOptionChainProvider`**
   - `expiries()` uses `reqSecDefOptParams(underlying conId)`, filtered to exchange SMART, returning every trading class as an option root. The default class comes from the shared `default_root()` (Phase 3).
   - `contracts(expiry)` sends one `reqContractDetails` with `OPT`, the expiry, and strike and right left blank. That returns every contract for the expiry (300–600 on SPY, QQQ or NVDA, taking seconds). It returns them as `QVector<Instrument>` (OCC symbol, multiplier, `option_root`, `session_regular`) and puts the IB details in `BrokerContractCache`. Storage, the per-day cache, merging, debounce and stale-response drop are `OptionChainService`'s (Phase 3).
2. **Option quotes on IB** (in `IbLiveProvider`)
   - `snapshot()` covers options with the Phase 5 snapshot rule; snapshots still deliver tickPrice, tickSize and tickOptionComputation.
   - Generic ticks for **streaming** option contracts: `100,101,106` (open interest via generic 101 → tick sizes 27/28). _Verify against TWS in this phase._ Snapshot-only rows show OI as "—".
   - Greeks and IV come from `tickOptionComputation` (IB's model), published with `greeks_source = broker`. Bid/ask/last from tickPrice. Prior close (tick 9) gives the change.
   - Nothing changes in `OptionChainService`: IB reports a non-zero capacity, so pinned chain rows stream up to it. With **"All" strikes**, rows beyond capacity are not streaming, shown by the existing "streaming N · not streaming M" note.
3. **Tests**:
   - `FakeIbServer` scripts: `reqSecDefOptParams` filtering to SMART and returning all classes, a large `contractDetails` burst mapped to `Instrument`s and cache entries.
   - Option snapshot batches carry no generic ticks.
   - OI from generic 101 when streaming, "—" when snapshot-only.

**Exit criteria**:

- On TWS paper, on Windows **and the Mac mini**: the AAPL chain loads for a chosen expiry; strike count and expiry change live; greeks, IV and OI fill in.
- Switching the chain provider between IB and Alpaca while running works.

---

## Phase 7: Broker portfolio (IB)

As built: decision 0009, "Phase 7 as built".

On Windows and the Mac mini, the app connects to TWS or Gateway on loopback. On Linux, the panel stays
"Connect a broker" unless TWS or Gateway runs on that machine (IB's Linux build, on loopback) or the app
reaches one through a protected connection (Alpaca positions are read in the Alpaca plan, A1).

1. **`IbAccount : IBrokerAccount`**
   - Sources (chosen to respect IB's subscription limits):
     - `managedAccounts` for the account list. **Accounts are never added by hand**: they're whatever the current IB login exposes. IB Gateway and TWS log in as either paper or live (the owner picks at login), never both, so the app shows the accounts of that login only (e.g. the two linked live accounts, or the paper account) and classifies them by account ID. (Accounts seen on an earlier login are Settings → Trading's concern, Phase 8.)
     - `reqPositions` for positions and average cost in every account. This feeds the "All" view.
     - `reqAccountUpdates(account)` for the **selected** account. One stream gives `updatePortfolio` (market price, market value, average cost, unrealised and realised P&L per position) and the account values. IB allows only one account at a time; changing the selector switches it.
     - **One** `reqAccountSummary` subscription with all tags (IB allows 2 across all clients). Cancelled on disconnect.
     - `reqPnL(account)` for daily P&L, one subscription **per account** so the All view has every account's day P&L.
     - `reqPnLSingle` for per-position day P&L, capped at 50 subscriptions. Beyond that the Day P&L column shows "—" with a tooltip.
     - `reqExecutions` on connect, then `execDetails` and `commissionReport` live. IB returns today's executions (or as many days as TWS's trade log keeps); nothing is stored in this phase, so that is all the Transactions tab shows until the Phase 8 journal.
     - **Fills from outside the app**: whether `execDetails` arrives live for orders entered in TWS or by another client, without the Master API client ID, is checked in this phase and recorded in 0009. If it doesn't, `IbAccount` asks for executions again whenever a `position` update changes a quantity.
   - Publishes `PositionsTopic`, `AccountSummaryTopic` and `ExecutionsTopic` in the neutral `Position` and `Execution` types. **Conversions happen here**:
     - IB's option average cost is per contract (already × multiplier), so `IbAccount` divides by the multiplier before publishing.
     - `Position::symbol` is the app's own symbol: the ticker (`BRK B` → `BRK.B`) or the compact OCC symbol (from the padded `localSymbol`), so `BrokerPortfolioService` resolves it with `InstrumentMaster::resolve()`, which also handles an option not yet stored.
     - Positions other than stocks, ETFs and options (cash FX, futures, bonds, ...) are published with IB's values only: no live mark, no Chart.
   - **Paper vs live** (IB's rule, inside `IbAccount`; the neutral contract is a `PaperFlag` per account):
     - It comes from the account ID only, never from the port. Paper is `DU…` (confirmed on the wire); `DF…` is still to confirm and stays Unknown until it is. Live is `U` followed by digits (0009, Phase 4).
     - If a live ID is seen on a paper port (7497/4002), or a paper ID on a live port (7496/4001), the account is published as `PaperFlag::Unknown`, which refuses trading, with a loud warning. The check applies only on these default ports; `IbClient::classify_account()` doesn't make it yet, `IbAccount` adds it.
     - The flag is shown everywhere.
   - **Message layouts**: `position`, `updatePortfolio`, `pnl`, `pnlSingle`, `execDetails` and `commissionReport` were never seen on the wire (`ib_async` only, 0009). A read-only check in `[.ib-live]` prints what arrives from a paper account with positions and a fill, and the result goes in 0009.
2. **`BrokerPortfolioService`** (`swa_portfolio`, rewritten)
   - Merges brokers (Alpaca later) and accounts. It only sees the neutral types and never branches on the broker id.
   - Uses each broker's values as reported. No local cost-basis computation and no FX.
   - **Currency per monetary field.** Every amount (position values, P&L, account summary) carries its currency. The owner's accounts are all USD, so no per-currency grouping UI is built (owner decision). The safety rule stays: if the "All" view ever holds accounts in different currencies, the summary totals show "mixed currencies" instead of a sum, and cross-currency ratios show "—".
   - **Live marks between IB's updates**: `updatePortfolio` and the account summary update only about every 3 minutes. Each position is marked to market from the live quote stream (positions register Portfolio demand), using the broker's average cost:
     - **Portfolio demand asks for quotes**: `default_channels(PortfolioDemand)` becomes Trades + Quotes + SessionBar, since the mark starts from the mid (an option's last trade is often stale). On IB this costs no extra line.
     - **Mark basis**: mid when both sides are fresh, else last if fresh, else no live mark (the broker's value stays). Freshness limit is a setting (default 15 s); the mark's age and basis show in a tooltip.
     - **Delayed data never marks.** A quote from a delayed feed (IB market data type 3, shown by `FeedStatusTopic` "delayed") arrives on time but is 15–20 minutes old, so it gives no live mark and the broker's value stays. The Phase 5 measurements found the paper account has only delayed stock data for the API (10089); there, only options (real-time) get live marks.
     - **Signed math**: market value = qty × mark × multiplier with signed qty (shorts negative); unrealised = (mark − avg_cost) × qty × multiplier, in the position's currency.
     - Shown as "live mark"; IB's values replace them when they arrive. This isn't local cost-basis calculation.
   - Optional values a broker doesn't supply (day P&L, realised, commission) show "—".
3. **PortfolioPanel** (rewritten)
   - Account selector (All / each, with a PAPER badge).
   - Summary: Net liq, Cash, Buying power, Day P&L, Unrealised, Realised, Maint. margin.
   - **Positions** columns: Symbol, Description, Type (Stock/Call/Put), Expiry, Strike, Qty, Avg cost, Last, Mkt value, Unrealised, Unrealised %, Day P&L, Realised ("% of net liq" was dropped at the owner's request, 2026-12-14). The existing Unrealised % colouring is reused. Built on `ui::LiveTableModel`.
   - **Choosing columns** (owner request, 2026-12-14): both tabs let the user show, hide and order their columns (`ui::ColumnChooser`): the header's right-click menu (a tick per column, "Columns…", "Reset columns"), a ⚙ button at the end of the tab bar for the tab that is showing, and dragging a header. "Columns…" is a dialog with a ticked, draggable list. The layout (order, hidden columns, widths the user set) is saved per tab by column name in the user settings `portfolio_positions_layout` and `portfolio_transactions_layout`, so a column added later appears after the one before it. At least one column other than Account stays shown. Account stays a view column: the All view shows it, and the user's choice for it is kept apart. The Positions layout from before this change (`portfolio_columns`) is not read: order and widths start again once.
   - **Transactions** tab (keeps the current tab name): the executions the broker returns (IB: today's, or as many days as TWS keeps), with commission where the broker reports it.
     **Moved** (owner request, 2026-12-16): the Transactions tab is now in the Orders window, after its order tabs, next to a second Positions tab (the Portfolio panel keeps its own). Both show the account chosen in the Orders window and leave the Portfolio panel's view as it is; the Transactions columns keep their `portfolio_transactions_layout` setting, the Orders window's Positions have their own (`orders_positions_layout`).
   - The Account column appears only in the All view. Live marks are a small blue dot after the value (tooltip: mark basis and age).
   - Context menu: Chart, Add to watchlist. **Close position…** and **Trade…** need the order ticket and are added in Phase 8 (item 5).
4. **Tests**: scripted positions, summary and P&L into the panel (offscreen); IB option average cost converted to per-point in `IbAccount`; IB symbols converted to the app's (`BRK B`, padded OCC); a non-stock, non-option position shown with broker values only; missing optional values show "—"; account filter; day P&L for every account in the All view; reconnect re-subscribes; the mismatched-port case publishes `PaperFlag::Unknown`; live marks follow quotes between broker updates and are replaced by the broker's values; short stock and short option marks have the right sign; a stale quote gives no live mark; a delayed quote gives no live mark; Portfolio demand includes quotes; a position change re-requests executions when live `execDetails` didn't come; the All view with a USD and a non-USD account shows "mixed currencies" instead of summed totals and cross-currency ratios as "—".

**Before the exit run** (Phase 7 places no orders): on TWS paper, open by hand a long and a short stock position and a long and a short option position.

**Exit criteria**: on TWS paper, on Windows **and the Mac mini** (after the Phase 4 macOS Gateway run is recorded), positions and the account summary match TWS's Portfolio window; fills appear when an order fills in TWS; the account and execution message layouts and the outside-fills result are recorded in 0009.

---

## Phase 8: Single-leg trading (limit and market)

As built: decision 0009, "Phase 8 as built".

Paper trading is accepted in this phase. **Live enablement is a separate step** (item 9) that needs
the crash and dispatch gates below and the owner's explicit sign-off.

1. **`OrderRequest`**: broker, account, instrument (with its exact `BrokerContract`), side (BUY/SELL), quantity, type (LMT/MKT), limit price, TIF (**DAY only** in this phase), `order_ref` (a UUID, the app's own id for the order; sent to IB as `orderRef`, and to brokers with a client order id field as that).
   - **Neutral contract additions** (in `swa_market` / `swa_hub`, so `OrderService` stays broker-neutral):
     - `Execution` gains `broker_order_id` and `perm_ref` (strings: the broker's permanent order reference, IB's permId, Alpaca's order id), so fills of orders without the app's `order_ref` (entered in TWS) can be matched; `cum_qty` (the order's cumulative filled quantity at this execution: IB's `cumQty`, Alpaca's `filled_qty`; `OrderService` uses it to recognise one fill reported under two ids, and it has to be cumulative for that); and `corrects`, the exec id a correction replaces, which the broker module works out from its own id scheme (IB: same id up to the last period).
     - The positions payload says whether it is **complete**: loaded for the current connection (IB: after `positionEnd`), with that connection's generation and the time. An empty list is otherwise ambiguous ("no position" or "not loaded yet": `IbAccount` clears everything on a disconnect and publishes nothing until the reload finishes).
     - Quote payloads (`QuoteEvent`, `OptionTick`, `QuoteSnapshot`) carry a **delayed** flag, set by the provider from the market data type (IB 3/4). A delayed snapshot can't otherwise be told from a real-time one; today only streaming lines report "delayed" (`FeedStatusTopic`).
     - `IOrderRouter::trading_blocked()` reports why trading is unavailable on its connection, if it is (IB: a remote host, `IbClient::trading_allowed()`; TWS's Read-Only API, error 321; TWS not connected to IB, error 1100).
     - `IOrderRouter::status_gates_trading()` (default true): whether the broker's `BrokerStatusTopic` state is the connection orders depend on. IB's is, so `OrderService` refuses orders while it isn't `connected`. Alpaca's status is the market-data stream's, so its router returns false and is gated by its own account read and trade-updates stream.
     - `BrokerInstance::router()` (next to Phase 7's `account()`); `OrderService` routes each order by its broker id (see "Adding a broker later").
2. **`OrderJournal`** (`swa_trading`; tables `order_op`, `order_event`, `order_current`, `order_preview`, created in `user2.db` v1 in Phase 1; this phase changes them through a migration)
   - **Intent before transmit.** Every place, amend or cancel becomes an `OrderOp` with a new `op_id`, committed to `order_op` before it's queued for dispatch, with `StoreWriter::run()` (it waits for the commit: milliseconds, the one deliberate wait on the GUI thread); everything else in the journal is posted. If the commit fails, nothing is sent. `dispatched_at` is written after the socket write; an op without it after a crash is "maybe sent".
   - **Append-only.** Broker statuses, open/completed-order snapshots, executions and commissions are appended to `order_event`. `order_current` derives the state; cumulative fills come from executions, so late or duplicate notifications never lose or double a partial fill.
     - Executions are merged idempotently by `exec_id`, **and corrections replace what they correct**: an execution whose `corrects` names an earlier exec id replaces it. The journal follows the field and never parses ids (IB's rule, same id up to the last period, lives in `IbAccount`). The v1 `order_current` would count both; the migration adds `corrects` and sums only executions nothing replaced.
     - Executions come from each broker's `ExecutionsTopic` (for IB, `IbAccount`, Phase 7, which also sees the answers to the router's own `reqExecutions`). Routers publish orders only.
   - **Identities** are scoped to the connection profile and account, and keep the broker's ids once known (IB: client id, order id, permId).
   - **Unknown is durable.** An order that can't be proven filled, cancelled or rejected stays Unknown across restarts, visible in the Orders dock, and blocks a duplicate of itself (same instrument, side, account) until the owner resolves it. Missing evidence is never read as Cancelled or as safe to resend. Nothing is ever resent automatically.
   - Previews go to `order_preview` only; they never appear as working orders.
3. **`IbOrderRouter : IOrderRouter`**
   - **Order ids**: from `nextValidId`, incremented locally; on every connect the floor is raised above every order id of this client observed (open orders, statuses and executions). Order ids are per client id, so another client's ids (seen in Master-client mode) are not in this client's id space: they don't raise the floor, and they are written `c<client>:<id>` everywhere (orders and executions alike, one rule in `ib::order_id_text`), so an execution of another client's order 12 is never credited to this app's order 12. **Previews use up an id too.** Request ids come from the same counter (`Connection::next_request_id`), so the floor is raised on that one counter.
   - `capabilities()`: LMT and MKT, DAY, preview yes, whole shares only, `modify_keeps_id` true, commission reported.
   - `resolve()` returns the exact `BrokerContract` (conId, deliverable, multiplier, trading class) from the Phase 4 contract cache, with the `TickLadder` built from `reqMarketRule` for the SMART `market_rule_id`. **Adjusted or non-standard contracts are declined for trading in v1**: an OCC string and multiplier don't prove the deliverable.
   - `preview` sends `placeOrder` with `whatIf=true`. IB's `OrderState` message gives initial and maintenance margin change, equity with loan, and min/max commission. `DBL_MAX` fields (common outside hours or on paper) are treated as unset and shown as "N/A"; they don't fail the preview.
   - `dispatch(op)`: place, amend or cancel. Order messages use a **dedicated lane** of the outgoing message bucket: ahead of market data, never de-duplicated, never retried, never replayed after a reconnect. An op whose `connection_generation` no longer matches is refused, not sent.
     - **The bucket is built in this phase**, as the shared `market::MessageBucket`. Today the only rate limit (45 a second) is `RequestScheduler`'s, for paced requests; market data, account requests and everything else go straight to `Connection::send`, so a chain refresh can send dozens of messages at once. `IbClient` sends every message through one bucket (under IB's 50 a second), with orders first.
   - **Amend** re-sends the **complete** last-sent order under the same id (`OrderService` keeps the full last `OrderRequest`). `totalQuantity` is the total (filled + remaining): the new total must be greater than the filled quantity, and the field reads "Total quantity (X already filled)".
   - Status comes from `orderStatus`/`openOrder`. **The router maps** PendingSubmit, PreSubmitted, Submitted, PendingCancel, Cancelled, ApiCancelled, Filled and Inactive to the neutral `OrderState`, and publishes `OrderUpdate` with the raw IB status kept in `broker_status`. IB order ids become strings in `OrderHandle`.
   - **Errors are statuses too** (`ib_errors` already classifies them), keyed by the order id in the error frame:
     - 201 (rejected) → Rejected, and 202 (cancelled) → Cancelled, with IB's text as the message;
     - 399 and 10349 (warnings) → the order stays live; the text is shown;
     - 321 (TWS's *Read-Only API* setting, on by default) → refused with that reason, and Test connection on the Brokers page says to untick it;
     - 1100 (TWS lost its connection to IB) → no dispatch until 1101 or 1102, then `reconcile()` (1101 also means market data must be requested again).
   - `reconcile()` after every reconnect and on start-up: `reqAllOpenOrders`, `reqCompletedOrders` (completed orders, where the server supports it), and `reqExecutions`. Each source's retention limit is recorded in 0009; an op outside every source's window stays Unknown.
   - Orders entered in TWS appear read-only (only the app's client id can modify them).
   - **Streaming TWS orders**: the Brokers page recommends setting TWS's *Master API client ID* to the app's client id, so status for orders from other clients streams to the app without the downsides of client id 0. Whether it includes orders typed manually in TWS is checked in this phase and recorded in 0009.
4. **`OrderService`** (`swa_trading`)
   - **State machine** on the neutral `OrderState` only: Draft → Previewed → Submitting → Working → PartiallyFilled → Filled | Cancelled | Rejected | **Unknown**, plus PendingCancel, and PendingReplace → Replaced for amends.
     - Brokers that keep the id on amend (IB) go Working → PendingReplace → Working.
     - Brokers that replace (`modify_keeps_id` false) mark the old order Replaced and follow `replaced_by` to a new order, linked by `order_op.replaces_ref`. Built now and tested through `DemoBroker` in replace mode. Alpaca uses this path, and two shared rules were added for it (0013, "Review fixes"): a replacement the broker never took is Rejected and undoes the change on the order it replaced, and a replaced event without a ref keeps the link set at send time. IB keeps its id on modify (`modify_keeps_id` true), so neither rule runs for IB.
     - `OrderService` never reads broker statuses or branches on the broker id.
   - No acknowledgement within 10 s means _Unknown_ (see item 2).
   - **Confirmation is bound, expiring and re-checked at dispatch.** The confirmation and every acknowledged warning are bound to the exact payload hash, the connection generation, the account and its `PaperFlag`. They expire after 30 s. Immediately before `dispatch()`, `validate()` runs again against current quotes, positions, working orders, account and generation; any change in the binding, an expired confirmation or a new refusal stops the op, and the ticket asks again. This applies to **amends as well as new orders**.
   - **Safety**: every rule below lives in **`OrderService::validate(op) → issues`**, the only validator. Each issue is a refusal, or a warning that needs an acknowledgement. The ticket shows the issues and sends acknowledgements back; it checks nothing itself. **Superseded by 0014 (the shown part):** the ticket no longer lists the issues; it shows one status line (a warning with its acknowledge box, else the trading state) and the Submit button's tooltip (refusals while disabled, notices while enabled).
     - Trading is **off** by default. It is enabled per account in Settings → Trading, which lists the accounts the connected brokers expose (see Phase 7), and live accounts need a separate checkbox from paper accounts. Accounts seen on an earlier login but not on the current one are listed greyed out, "not on the current IB login", so their settings are kept. That checkbox stays unavailable until live enablement is signed off (item 9).
     - Only accounts the broker module classifies as Paper or Live can trade; `validate()` reads `PaperFlag` only and refuses `Unknown`. The classification is the module's (IB: the prefixes recorded in 0009, checked against the port).
     - A router that reports trading unavailable on its connection (a remote IB host, Read-Only API, TWS not connected to IB) refuses every order with the reason.
     - Per-order limits: maximum quantity (default 10 contracts / 500 shares) and maximum notional (default $10,000), editable in Settings. Above them, `validate()` refuses the order, and the ticket links to the setting. **Superseded by 0014:** the refusal appears only in the Submit tooltip and no longer links to Settings → Trading; the one remaining link is the status line's "Trading not enabled for this account".
     - **Notional** is an estimate, labelled so: limit orders use quantity × limit × multiplier.
     - **Market orders** use `price_for(side, Strict)` on **live** accounts: a fresh, finite, positive executable-side quote from a real-time stream (not marked delayed, not a snapshot older than the freshness limit), not crossed. Missing, stale, delayed or crossed quotes refuse the order; there is no fallback to last or mid. Paper accounts may use `Estimate`. Market orders are regular session only. For options, the bid/ask spread is shown as a **notice** (highlighted when over 10% of the mid), with no acknowledgement: wide spreads are normal for 0DTE and at the open (owner decision). **Changed by 0014 (the highlight):** on the ticket the spread notice appears only in the Submit tooltip; a highlighted (wide) spread is shown as a caution line in the confirmation, as is a limit more than 5% through the market.
     - **Covered closes** (same instrument, opposite side) are measured against a fresh, reconciled position (the positions payload is complete for the current connection) **minus all working, pending and Unknown closing orders** for it. While positions aren't complete, nothing counts as a close. A close for no more than that quantity is **never blocked by the quantity or notional limits**, on paper and live, and needs no acknowledgement (owner decision, overriding the follow-up review's live restriction). The netting rule, the fresh-position requirement and the dispatch-time re-check remain, so two closes can't together exceed the position as the app knows it. Residual risk, accepted by the owner: a position changed outside the app between the last update and dispatch.
     - Option quantities must be whole contracts of at least 1. Share quantities must be whole numbers in this phase.
     - Limit price must sit on the contract's `TickLadder`. The ticket uses a `QDoubleSpinBox` subclass whose `stepBy()` follows the ladder's tiers.
     - Quantity, order type and TIF are checked against the router's `BrokerCapabilities`.
     - A **notice**, with no acknowledgement, when the limit is more than 5% through the opposite side of the market (`price_for(opposite side, Estimate)`); it trips often on 0DTE and at the open (owner decision). Notices are shown but never block Submit; warnings that need acknowledgement remain for the duplicate guard.
     - The same order (instrument, side, quantity, price) within 5 s asks before sending.
     - Logs mask account numbers (last 3 characters). Order data goes only to the broker.
5. **Order Ticket dialog**
   - **Redesigned after the owner's mockup review: see decision 0014.** It differs from the list below in these places: the checks (refusals, notices, passes) are no longer listed on screen (one status line and the Submit tooltip instead), there are no per-field quote ages (the last price's age only), the limit refusal no longer links to Settings → Trading, configurable quantity buttons were added, and Submit/Amend are named "Buy…", "Sell…" and "Modify…".
   - Account (combo with a PAPER/LIVE badge).
   - Contract (read-only, with live bid/ask/mid and each field's age, and "delayed" when the quote is: on the paper account, IB's stock data for the API is delayed, 10089). The ticket registers its own `Ticket` demand (Quotes + Trades) while open.
   - Side, with "opens"/"closes"/"adds" shown from the current position.
   - Quantity (contracts or shares; no share-equivalent line).
   - Every field change re-runs `OrderService::validate()`; the ticket lists the refusals, warnings (with an acknowledge box) and notices (no box) it returns, plus the checks that passed in green. Submit is disabled while a refusal or an unacknowledged warning remains. **Superseded by 0014:** nothing is listed on screen; the passed checks in green are gone, notices show only in the Submit tooltip, and the warning's acknowledge box sits in the status line.
   - **A floating, non-modal window** (owner decision) that can stay open beside the chain; one ticket at a time, and a new entry point reuses it. The dispatch-time re-check covers anything that changed while it was open.
   - Type and TIF list only what `BrokerCapabilities` allows (Limit / Market and DAY in this phase). Limit price spin box stepping by the ladder, with Bid / Mid / Ask buttons.
   - **Preview** (shown only when `capabilities().preview`; IB whatIf): estimated cost (quantity × price × multiplier), commission range, margin change, buying power after, and warnings.
   - **Submit** is coloured by side (green for Buy, red for Sell) and opens a separate confirmation dialog. It summarises everything, with the account and its LIVE (red) or PAPER (blue) status at the top, a countdown to the 30 s expiry, and an explicit "Place order" button coloured by side. If the re-check fails at dispatch it says plainly that nothing was transmitted. There are no hot keys or one-click orders.
   - Entry points: the option chain, the Watchlist and chart context menus "Trade…", and Portfolio "Trade…" and "Close position…" (moved from Phase 7).
     - **Chain actions added here**: double-click Bid opens the ticket as **Sell** at the bid; Ask opens it as **Buy** at the ask. Context menu Buy…/Sell…. (The double-click entry was removed by the Quick Trade plan: a click loads Quick Trade, and the ticket is on the right-click menu. Decision 0017 D1.)
     - Trading entry points appear only when an order router is available (IB connected). With Alpaca data only, e.g. on Linux without IB, they're hidden.
   - **Every ticket opens through `IOrderRouter::resolve()`**, whichever provider supplied the chain or quotes. The router finds its exact contract by symbol (IB: OCC `localSymbol`) and returns the `BrokerContract`; an untradable, ambiguous or adjusted result refuses the ticket with the reason. This also covers the mixed case, Alpaca data with IB orders. The quotes shown and used for checks come from the active quote provider and are labelled with it and their age.
6. **Orders dock** (`orders-panel`)
   - Tabs: Working, Filled, Cancelled/Rejected (today), and **Unknown** (until resolved, across restarts), with an amber banner while any exist. Unknown rows show what's known (recorded, sent or not, which sources were checked) and two actions: **Check again** (`reconcile()`) and **Mark resolved…** after a confirmation, with no reason required (owner decision); the journal records the manual resolution as an `order_event` with source `local`.
   - An account selector (as in Portfolio) instead of an Account column.
   - Columns: Time, Account, Symbol, Side, Qty, Type, Limit, Status, Filled, Avg fill, Commission, Source (this app / outside the app, e.g. TWS). Status shows the neutral state, with the broker's raw status in the tooltip.
   - Actions: Modify (price/quantity; named "Modify…" since 0014, it was "Amend…") and Cancel. _Cancel all working_ cancels only **app-owned, cancellable orders in the selected account**, one by one, after confirmation; it never uses a broker-wide cancel (`reqGlobalCancel`).
   - Built on `ui::LiveTableModel`.
   - **Refresh** button (`reconcile()`), also run when the dock is shown: the fallback when the Master API client ID isn't set, since `reqAllOpenOrders` is a one-off snapshot.
7. **Demo broker**: `DemoBroker : IBrokerAccount, IOrderRouter`. Paper fills: limit orders fill when the synthetic bid/ask crosses the limit; market orders fill at `price_for(side, Estimate)`. It feeds positions, summary and fills, so the whole trading UI runs offline and in tests.
   - It has a **replace mode** (`modify_keeps_id` false, new UUID on amend, no commission, no preview), so the UI and `OrderService` are exercised against a non-IB broker model before one exists.
   - It can inject faults for tests: delayed and duplicated status and execution events, dropped acknowledgements, and a crash point.
8. **Broker conformance suite** (`tests/app/broker_conformance.hpp`, since only `tests/app` builds app tests; see "Adding a broker later"), run against `DemoBroker` in both modes and against `IbOrderRouter`/`IbAccount` over `FakeIbServer`.
9. **Tests and gates**:
   - State machine on neutral states (partial fills, Unknown → reconciled, PendingReplace under both amend models); IB status mapping tested separately in `swa_ib`.
   - Safety rules (each refusal and warning) as `validate()` unit tests, with no UI, including:
     - live market order with no, stale, delayed or crossed quote (refused); paper with an estimate (allowed);
     - covered close counting working, pending and Unknown closes; two concurrent closes can't together exceed the position;
     - a covered close above the limits allowed without acknowledgement on paper and live; a close above the netted position refused;
     - through-the-market and spread notices never block Submit;
     - an unrecognised account type or `PaperFlag::Unknown` (refused);
     - an order type or fractional quantity the broker's capabilities don't allow (refused).
   - **Dispatch gate** (no new order or amend is sent): after switching account or session, after losing real-time quotes, after a reconnect (generation change), after the confirmation expired, or when a limit is exceeded while queued. A partial fill during an amend; Cancel all with app-owned and external orders present (only app-owned ones cancelled).
   - **Crash gate** (process killed and restarted): after the intent commit, after the socket write, and after a fill but before its local commit. In each case: no duplicate transmit, no lost known fill, and no unresolved order silently disappears (it shows as Unknown until reconciled).
   - Idempotent merge: duplicate and late executions and statuses; `exec_id` uniqueness; a corrected execution (same id prefix, new suffix) replaces the original instead of adding to it.
   - IB errors as statuses: 201 → Rejected, 202 → Cancelled, 399 keeps the order live, 321 and 1100 block dispatch with the reason; 1102 runs `reconcile()`.
   - A remote IB connection refuses every order; a delayed quote (stream or snapshot) refuses a live market order; a close while positions aren't complete is not treated as covered.
   - The outgoing limit: a burst of market data requests stays under the rate, and an order queued behind it goes first.
   - Order-id floor raised above observed ids after a reconnect.
   - `whatIf` with `DBL_MAX` fields; previews never become working orders.
   - Tick-ladder validation and the spin box stepping across a tier boundary.
   - Duplicate guard.
   - The confirmation dialog is required: no order goes out without it, checked through the router fake.
   - A UI flow in demo: chain → ticket → preview → confirm → fill → position appears → Close position.
   - UI test: double-click Ask in the chain opens a Buy ticket at the ask; trading actions are hidden with no order router. (Since 0017 D1: a double-click opens no ticket, tested in `[trading][ui]`.)
   - Every ticket goes through `resolve()`; an Alpaca-sourced contract resolves through IB's cache; an untradable or adjusted contract refuses the ticket.
   - The ticket hides Preview and limits Type/TIF according to capabilities (demo replace mode).

**Exit criteria (paper)**:

- On **TWS paper**, on Windows **and the Mac mini**: buy 1 option contract with a limit order; amend it; cancel it; buy at market during RTH; close the position.
- The crash gate's kill-and-restart run is repeated on the Mac mini (macOS process termination and SQLite file locking differ from Windows).
- On the Mac mini: put it to sleep with a working paper order; on wake the app reconnects, `reconcile()` runs, and the order's state matches TWS. App Nap doesn't delay order or execution events while the window is hidden.
- Every state is shown correctly, the journal matches, and TWS shows the same orders.
- The conformance suite, the dispatch gate and the crash gate pass for `DemoBroker` (both modes) and IB.
- The order message layouts not yet seen on the wire (`orderStatus`, `completedOrder`) are confirmed with the first paper orders and recorded in 0009; the Phase 7 result on fills from TWS decides what the Brokers page says about the Master API client ID.
- Live accounts stay unavailable.

**Live enablement (separate step)**: after a paper-trading run, the owner reviews the journal and the gate results and signs off explicitly. Before signing off, a **read-only connection to the live login** (no order) confirms that its account ids classify as Live (`U` and digits is the owner's knowledge, not yet seen on the wire) and whether the API gets **real-time** stock data there. Paper gets only delayed data (10089), and IB downgrades to delayed while another live session is active (10197); then every live stock market order is refused, by design. **The sign-off is a configuration setting, not in the UI** (owner decision): a key such as `trading.live_signed_off` in a config file in the data directory, read at start-up and never written by the app. Only when it's set does the "enable live trading" checkbox become available.

---

## Phase 9: IB-vs-Alpaca comparison (dropped)

**Dropped by the owner on 2026-12-15. Nothing was built.** This phase was to add Tools → Compare data sources:
history, live, chain and reference data from both providers, through a `CompareService`, with pass/fail against
thresholds agreed first. Its report was to decide whether Alpaca can be cancelled. The decision no longer needs it:

- **Cost.** Alpaca's real-time plan (Algo Trader Plus: SIP and OPRA) costs about $100 a month. The IB real-time data
  the owner uses costs $4.50 a month at the owner's commission level. The Alpaca plan is monthly, so cancelling it can
  be undone the next month if IB falls short.
- **IB real-time data works.** The owner bought IB real-time market data for the API and checked it on 2026-12-15
  (around #75). The Phase 5 measurements that need real-time data are still to run (0009, "Phase 5 measurements");
  they belong to Phase 5, not to a comparison.
- **Wide chains aren't needed.** The owner day trades on narrow chains, so IB's market-data lines (about 100; the 101st
  was refused on 2026-12-12) are enough. The chain comparison's main question, IB at the widest chain, no longer
  matters.
- **Several planned metrics couldn't be measured fairly on IB.** IB's bid and ask ticks carry no time of their own (the
  adapter stamps the arrival time), and tick-by-tick trades are timed in whole seconds. A quote and trade lag
  comparison would have been one-sided.
- **The tool cost more than the decision is worth.** Streaming both providers at once needs a delivery path that keeps
  the compared provider's ticks out of the charts and the market cache (`LiveBarBuilder` doesn't filter by provider),
  plus shared connections (Alpaca allows one stream per endpoint) and a line budget. All of that for a one-off
  decision.

**What decides instead** (the owner, outside the app):

1. **Linux data.** IB Gateway is installed on the Linux machine but not yet checked in market hours. IB allows one
   logged-in session per username, so either:
   - Linux logs into its own Gateway only when the other machines don't (one machine at a time); or
   - Linux reaches the Gateway on the Windows or Mac machine through an SSH tunnel to loopback
     (`ssh -N -L 4001:127.0.0.1:4001 …`), with its own client ID in Settings → Brokers (each app instance needs its
     own). Through a tunnel the app sees 127.0.0.1, so the remote data-only rule (Phase 4) doesn't apply. Whether
     Linux can trade is then up to Settings → Trading on that machine. Each app keeps its own order journal, so one
     machine's orders show as outside orders on the other.
2. **Cancel the Alpaca data plan** once Linux has IB data, and set Alpaca's "Market data plan" to Basic in Settings →
   Brokers. The Alpaca account and its trading API keep working on Basic, with less data: IEX stock data (at most 30
   streamed symbols) and the indicative option feed. The app also refuses live Alpaca market orders without SIP or
   OPRA (0013); limit orders still go.

Older text that mentions the Compare tool records what was planned at the time; this section supersedes it. That
covers review items 2.8 and 5.3 and the follow-up's "Decision to drop Alpaca" below, the mockup's Compare row, and the
Compare screen in `docs/mockups/new-ui.html`.

---

## Future phases (not in this plan, but kept possible)

- **Alpaca parity** (built: see `docs/alpaca-trading-plan.md`, phases A0 to A3; A4 options and A5 live gates are there too). The plan's original wording was `AlpacaAccount : IBrokerAccount` and `AlpacaOrderRouter : IOrderRouter`. Following "Adding a broker later": extend the Alpaca registry entry to provide account and orders, report capabilities (no preview, fractional shares, `modify_keeps_id` false, no commission), map Alpaca statuses, and pass the conformance suite. Deviation: the shared changes listed under "Adding a broker later" were needed (see there and 0013).
- **Other brokers**: the same recipe, in a new `swa_<id>` module.
- Stop, stop-limit and bracket orders: planned in `docs/bracket-orders-plan.md` (B0 to B10, decision 0018).
- GTC and outside-RTH; multi-leg (IB BAG / Alpaca mleg).
- Several chain windows; IV and greeks exposed to NTF indicator scripts.
- **Option contract charts** (deferred by the owner after the UI review): Alpaca option bars (from February 2024), IB TRADES/MIDPOINT with the automatic MIDPOINT fallback, a "Chart contract" chain action. The series namespace already has `price_basis` for it.
- Alpaca account and orders over Alpaca's `trade_updates` stream (no polling): built in the Alpaca plan.

## Verification (overall)

- **Every phase**: `cmake --build build`; `build\bin\ntf_tests.exe`; `build\bin\swa_tests.exe` (offscreen); `ShareWatchingApp --demo` smoke test with `--screenshot`.
- **CI** builds and runs both test suites on Linux, macOS and Windows for every pull request. From Phase 2 on, also run the demo smoke test and the Alpaca checks on the owner's Linux desktop and M4 Mac mini.
- **Alpaca checks** (Phases 2–3): against the owner's Alpaca account with the SIP and OPRA feeds, on Windows, Linux and macOS.
- **Performance**: the `[perf]` CI load test (from Phase 2) runs on every platform; the GUI benchmark runs on the M4 Mac mini before each phase is accepted. Each phase that adds a stream or a tick-driven table extends both. A phase that breaks either isn't done.
- **Streams first**: each phase's live checks confirm zero *redundant backfill* for covered ranges while streams are unbroken; split probes, stream bootstrap and session-end reconciliation are counted separately in the request log.
- **Trading gates** (Phase 8): the dispatch gate and crash gate pass before paper acceptance; live enablement needs the owner's explicit sign-off afterwards.
- **Live checks** against **TWS or IB Gateway paper** (port 7497/4002) on loopback: the checklist in each phase's exit criteria, on Windows and the Mac mini (Phases 4–8). Never against a live account until Phase 8 is accepted.
- **Recorded in 0009 during the work**: the IB Step 0 provenance and pinned version matrix, the Alpaca endpoint matrix, the GUI benchmark's Mac mini configuration, CPU limit and per-phase results, the TWS/Gateway builds tested on Windows and macOS, completed-order and execution retention, chosen server-version range, IB error codes used, measured max durations, the empty-bar behaviour, volume units, split-adjustment confirmation, the OI tick behaviour, the tick-by-tick limit, `keepUpToDate` and snapshot line use, the Master API client ID scope, and the `[perf]` results per platform.
- **Commits**: one or more per phase, each passing the tests, with Conventional Commit prefixes (release-please).

## Risks and things to verify

| Risk                                                                                             | Mitigation                                                                                                |
| ------------------------------------------------------------------------------------------------ | --------------------------------------------------------------------------------------------------------- |
| IB protocol drift (protobuf)                                                                     | Cap the negotiated max version; add protobuf when needed; minimum TWS/Gateway version documented          |
| Claims about IB behaviour (split-adjusted TRADES, empty bars, OI ticks, volume units, durations) | Explicit measurement steps in Phases 5–6, against the Alpaca baseline; results recorded in 0009           |
| Unknown market-data line limit                                                                   | Learned from error 101; snapshots for overflow; usage shown in the status bar                             |
| IB daily restart, competing session (10197)                                                      | Reconnect with back-off; clear status; orders reconciled after reconnect                                  |
| Sending a wrong or duplicate order                                                               | Trading off by default, paper first, limits, confirmation dialog bound to payload/account/generation and re-checked at dispatch, no automatic re-send, append-only journal, live enablement only after owner sign-off |
| Crash between intent and broker acknowledgement                                                  | Intent committed before transmit; `dispatched_at`; Unknown is durable and blocks duplicates; reconcile from open orders, completed orders and executions; crash gate |
| Clean-room IB client can't be built from public references                                       | Step 0 go/no-go spike on paper TWS before the adapter design; stop and re-scope with the owner if it fails |
| Shared IB line pool over-allocated, or overflow starves important rows                           | Provider-declared pools and costs; pin caps per band; budget-aware fair rotation; pool gate in Phase 5 |
| Stale values from a previous provider or generation                                              | Generations on requests and payloads; replay rejection; per-field origin and age; switch gate in Phase 3 |
| Incompatible bars mixed in one series (TRADES/MIDPOINT, SIP/IEX, live vendor ≠ history vendor)   | Series namespace in the schema; live overlay for mismatched streamed bars; typed coverage |
| Remote IB connection is unencrypted                                                              | Loopback by default; protected transport plus explicit opt-in; data-only unless separately approved |
| Nasdaq Trader file terms or format changes                                                       | Parser tolerant to added columns; fallback to Alpaca `/v2/assets`, then IB search                         |
| App never run on a Linux desktop (CI only compiles and tests)                                     | Linux desktop run in Phase 2: `--demo`, `--build-indicators`, the `_WIN32` branches in `scripting.cpp`    |
| App never run on the Mac desktop; Homebrew Qt newer than 6.8.3                                   | macOS desktop run in Phase 2 (Finder launch `PATH`, plugin suffix, Retina, App Nap, sleep/wake); Qt version recorded; code kept to Qt 6.8 APIs |
| No Secret Service on the Linux desktop                                                           | `APCA_*` environment variables, else session-only key with a visible note; never a plain file             |
| Alpaca stream limit: usually 1 connection per endpoint (406)                                     | Clear "in use elsewhere" status, slow back-off, REST snapshot fallback; documented in Settings → Brokers   |
| Alpaca option history only from February 2024                                                    | `earliest_t` marks older ranges covered and empty; IB history for older contracts                         |
| Very wide chains on IB ("All")                                                                   | Not-streaming rows beyond the line limit. The owner day trades on narrow chains, so this doesn't decide dropping Alpaca (Phase 9, dropped) |
| Full SIP/OPRA rates overwhelm the GUI or the hub                                                 | `FeedThread` decoding, per-channel subscriptions, throttled delivery, `LiveTableModel`; `[perf]` budget test; batch topics if it fails |
| Local Black-Scholes greeks differ from broker models (American exercise, dividends)              | Labelled "model (local)"; 60 s cross-check against Alpaca's snapshot greeks (the Phase 9 comparison was dropped) |
| IB stream features with unknown limits (tick-by-tick, `keepUpToDate`, snapshot lines)            | Measured in Phase 5; allocator demands and reserves set from the results                                   |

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
| 2.4 QuoteService pacing for options    | **Accepted, and extended (streams first).** No watched instrument opens daily history: session OHLC and previous close come from the SessionBar stream channel. On IB, 100 watchlist symbols would otherwise use about 17 minutes of the 60-per-10-minute pacing budget. `QuoteSnapshot` gains bid/ask |
| 2.5 Dotted tickers                     | **Accepted.** No `.` splitting; all forms converted in `market::symbology`. The exact ACT/CQS forms are confirmed from the file spec when writing the parser                                                                                         |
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
| 6 Housekeeping                         | **Accepted.** 0009 becomes "accepted" in Phase 1; the `aliases.json` bundle step is removed; DCO dropped (owner: not needed)                                                                                                                                   |

### Points the review didn't raise that I'd still flag to the owner

- **The IB claims to verify all sit in Phases 5–6**, before any trading code depends on them: split-adjusted TRADES, empty-bar behaviour, OI ticks, volume units, maximum durations, and the paper prefixes. Both the review and the plan hedge on these, so the measurements matter.
- **Phase 8 is the only phase that can lose money.** I suggest the owner signs off on it separately after a paper-trading run, before live accounts can be enabled at all.
- **Phase order changed after the review**: Alpaca stock data (Phase 2) and the option chain on demo and Alpaca (Phase 3) now come before the IB work (Phases 4–6), so the app runs on Linux early. This also moved `ResourceAllocator` into Phase 1 (it was a latent gap: `LiveCoordinator` depended on the deleted EODHD allocator), the Nasdaq parser and the split check into Phase 2 as provider-neutral code, and QtKeychain from "future" into Phase 2.
- **Broker extensibility was tightened after the reorder**: neutral broker types (`BrokerContract`, `TickLadder`, `BrokerCapabilities`, `PaperFlag`, `Position`, `Execution`, `OrderUpdate`) in `swa_market`; broker ids moved off `instrument` into `user2.db` `broker_contract`; string order ids and `replaces_ref` in the order journal (originally `order_log`); a neutral order state machine with both modify models; a `BrokerRegistry` that builds Settings → Brokers; and a conformance suite every broker must pass. See "Adding a broker later".
- **Duplicate code removed from the plan**: one request scheduler (extracted from the EODHD planner instead of being rewritten twice), one reconnect policy, one snapshot rotator in place of five polling loops (which also removed the chain's "refresh mode" and `IOptionChainProvider::snapshot()`), one order validator, and single homes for symbol formats, calendar overrides, chain storage, the default option class, the contract cache and quote-side pricing. See "Shared components".
- **Streams first and performance**: every live value now has a stream as its primary source (Alpaca option stream with local greeks, stream-finished minute bars, session OHLC from the stream instead of daily history, IB tick-by-tick and `keepUpToDate`, TWS orders via the Master API client ID, live portfolio marks). Snapshots only prime, fill overflow and reconcile. Streams decode on `FeedThread`s, subscriptions are per channel and applied as batched diffs, hidden panels release demand, tick-driven tables are models, bulk SQLite writes are transactional, and a `[perf]` budget test gates every phase from Phase 2.

---

## Response to the follow-up review (`docs/ib-alpaca-trading-plan-follow-up-review.md`)

I checked its code references (`stores.cpp:34-38` keys bars and coverage by instrument and interval; `main.cpp:138`
already opens `market-demo.db`; `hub.cpp:80` replays the last value; `LiveBarBuilder` and `HistoryService` use
`subscribe_direct`) and they're accurate. I agree with all of it; it caught real defects in my revisions, most
seriously that per-kind capacity let IB's shared line pool be allocated twice.

| Review item | Response |
|---|---|
| 1. Recoverable uncertain submissions | **Accepted.** Append-only `order_op`/`order_event` journal and `order_current` view; intent committed before transmit (fail closed); `dispatched_at`; identities scoped to profile/account with client id, order id and permId; order-id floor above observed ids; reconcile from open orders, completed orders and executions with recorded retention; durable Unknown; previews separate; idempotent merges by `exec_id`. Crash gate in Phase 8 |
| 2. Validation at dispatch | **Accepted.** Confirmation bound to payload hash, connection generation, account and `PaperFlag`, expiring after 30 s, re-validated immediately before dispatch for places and amends; order lane never retried or replayed; strict executable-side quotes for live market orders (no last/mid); notional labelled an estimate; covered closes net of working/pending/Unknown closes; live above-limit exemption disabled in v1; app-owned cancel-all only; unrecognised account types refused. Dispatch gate and owner sign-off before live |
| 3. Subscription pools | **Accepted.** `ResourceAllocator` over provider-declared pools and costs; pin caps within bands; budget-aware, fair rotation with per-symbol results and deadlines; priming only missing fields; real per-field ages; desired/acknowledged/suspended state; IB delayed fallback modelled per session and measured first. Pool gate in Phase 5 |
| 4. Series identity and bar authority | **Accepted.** `series` namespace (feed, price basis, session scope, adjustment) for bars, coverage, negative cache and bounds; streamed bars stored only into matching series, else a live overlay; per-series gap and correction reconciliation; `keepUpToDate` with empty `endDateTime`, `historicalDataUpdate` rollover and restart; typed coverage; "zero history requests" redefined; split probes rate-limited and evidence-based |
| 5. Provider-switch invalidation | **Accepted.** Provider, feed and root in cache and in-flight keys; generations on requests and deliveries; replay rejection; per-field origin and age; exact broker contract identity, with adjusted contracts declined for trading in v1; explicit ticket and chain-underlying demands. Switch gate in Phase 3 |
| 6. Clean-room go/no-go | **Accepted.** Phase 4 Step 0 on paper TWS with provenance; complete request/cancel/callback inventory; pinned version matrix; fail-closed frames; stop-and-re-scope rule; loopback default with remote data-only unless a protected transport is approved |
| 7. Feed-thread ownership and overload | **Accepted.** "Threading and ownership" section: owner thread per component, queued cross-thread calls, generations on shutdown; `subscribe_direct` consumers moved to ordered queued delivery; lossy vs ordered delivery; bounded queues with gap marking and trading pause; `StoreWriter`; CI load test separated from a reference-machine GUI benchmark |
| 8. Demo cache file and Phase 1 increments | **Accepted.** `market-demo2.db` and an old-files-unchanged test; Phase 1 split into 1a/1b/1c; no release between 1c and Phase 2; ADR 0009 updated to match before acceptance |
| P3 Separate IB project? | **Split inside the repo, not into one.** `swa_ibproto` (protocol core, Qt only) and `swa_ib` (adapters); extraction to its own repository is revisited after Step 0 and Phase 5 (decision 0010) |
| P2 Alpaca feed/endpoint matrix | **Accepted.** Feeds tied to entitlements (IEX/indicative on Basic); endpoint matrix with hosts and per-endpoint paging; auth vs entitlement vs invalid-parameter vs unknown-symbol errors; greeks cross-check as budgeted diagnostics; interactive reserve |
| P2 Portfolio valuation | **Accepted.** Currency per monetary field; no cross-currency sums or ratios in All; mark basis, freshness and signed multiplier math defined |
| P2 Decision to drop Alpaca | **Accepted.** Thresholds agreed before collection; matched sessions and timestamp tolerance; labels for sampled data and local greeks; sample sizes and line displacement reported; one expiry is a smoke test |

---

## Decisions from the UI mockup review (`docs/mockups/new-ui.html`)

All ten screens approved, with these changes (already applied above):

| Area | Decision |
|---|---|
| Status bar | Account numbers masked; Live/Chain/History segment, Unknown-orders segment and details popup accepted |
| Settings → Brokers | Tab of the existing Settings dialog; "Use for" on that page; Test connection per broker |
| Accounts | Never added by hand: the accounts of the current broker login. IB Gateway/TWS log in as paper **or** live; the app shows only that login's accounts and classifies them by ID |
| Live sign-off | A configuration setting outside the UI |
| Option chain | No snapshot rotation for chain rows (not-streaming rows instead; priming and watchlist overflow kept); greeks-origin label; price pill on the separator; option contract charts deferred to Future phases |
| Watchlist | Readable option names and a Source column |
| Portfolio | Live-mark dot and All-only Account column; no per-currency UI (mixed currencies show "mixed", never a sum); tab named "Transactions" |
| Order ticket | Floating window; no share-equivalent line; covered closes up to the held quantity never blocked by limits, paper or live; through-the-market and spread are notices without acknowledgement; Submit coloured by side |
| Confirmation | Heading coloured paper/live; Place order button coloured by side; countdown; "nothing was transmitted" wording |
| Orders dock | Unknown banner, Check again, Mark resolved without a reason; account selector |
| Compare | Dialog; pass/fail per metric |

Two of these override the follow-up review's item 2 at the owner's direction: the live covered-close exemption (now
allowed, with netting and dispatch re-check kept) and acknowledgement of the through-the-market and spread warnings
(now notices).

