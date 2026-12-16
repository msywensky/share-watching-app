# Runtime model

What the program holds in memory, who owns it, which thread writes it, and how each object relates to the SQLite
stores. This file is the companion to [`docs/data-model/orm.json`](data-model/orm.json), which defines what is stored.
Entity names used here are the `orm.json` names. The tables and fact types are not repeated here.

**Status:** audit of `main` at `7c90276`, 2026-12-12. Since `8bca147` the schema migrations in `src/store/stores.cpp` have
gained only the user store's version 3 (`order_op.perm_id` dropped, `stores.cpp:112-117`). Line numbers refer to `e1b08bc`
(refreshed 2026-12-13 with the stock order entry fixes, PRs #51 to #54 and #56; `docs/USER_JOURNEYS_FINDINGS.md` DOC-06). The trade history rows (`swa_trades`, the page, the calendar and the charts: decision 0015, H1 to H8) were checked against `84ace07` on 2026-12-14. The chart overlays' C1 rows (`UnderlyingMark`, decision 0016) were checked
against `4f4a2e3` (`feat/chart-trades-c1`, on `main` at `fc200dc`) on 2026-12-15. The C2 rows (`trades::ChartTrades`, the
recorded underlying on `trades::Fill`, the master's root rule and repair) were checked against `92b5936` (`feat/chart-trades-c2`, on
`main` at `16f14ea`) on 2026-12-15. The C3 rows (`chart::TradeOverlay`, the chart's Trades layer, its lease and account, D12)
were checked against `1e41b8e` (`feat/chart-trades-c3`, on `main` at `e1a15df`) on 2026-12-15.

**Method and limits.** The structs, containers, locks and thread hand-offs were found by search and then read at the cited
lines. Nothing was run against a live broker, and not every `.cpp` was read in full. Claims are marked as one of:
- **Verified**: read in the code.
- **Rule**: a rule this document adopts. The code may not follow it yet; §4 says where it does not.
- **Open**: not established; the check that would settle it is named.

**Maintenance.** Any change that adds, moves or re-owns runtime state updates this file in the same change, as
[`CLAUDE.md`](../CLAUDE.md) requires. Storage changes update `orm.json`.

---

## 1. Runtime-to-ORM mapping and canonical structs

Each live struct is mapped to its `orm.json` entity, or marked ephemeral (not in SQLite).

| Runtime struct | Defined at | ORM entity | Persisted | Notes |
|---|---|---|---|---|
| `Instrument` | `src/base/types.hpp:52` | `Instrument` (`Option` subtype when `kind = option`) | yes, in `market-<provider>.db` | `id` is local to that file (see §1.1 and §4.3). `code` is the symbol (the column is `symbol`). |
| `BrokerContract` | `src/market/broker.hpp:42` | `BrokerContract` | yes, `user2.db` | Written through `market::BrokerContractCache` (`src/market/registry.hpp:136`), which stores the IB contract as `detail_json` (`IbContracts::to_row`, `src/ib/ib_contracts.cpp:41`; `IbContracts::from_row`, `:66`). `ladder`, `standard` and `message` are not stored: `IbOrderRouter::resolve` derives them (`src/ib/ib_orders.cpp:235-252`). |
| `TrackedOrder` (the in-memory order state) | `src/trading/order_service.hpp:77`; held in `orders_` at `:300` | `Order` (the `order_current` view) | derived | The view is not the state the app uses (§4.4(b)). No code queries it; the journal replays `order_op` and `order_event` instead. |
| `OrderOp` | `src/market/broker.hpp:196` | `OrderOp` | yes, `order_op` | `deadline` (`src/market/broker.hpp:210`) and `still_valid` (`:214`) are runtime only. `request` is stored in `payload_json`. |
| `OrderUpdate` | `src/market/broker.hpp:139` | `OrderEvent` (`source` = status) | yes | `app_owned`, `refused`, `change_refused`, `warning_only` are not columns. `app_owned = false` is written to `raw_json.outside` (`src/trading/journal.cpp:212`) on status and local events only: an outside order's execution and commission rows (`append_execution`) carry no marker, and are known by the `ext:` prefix of their `order_ref` (DOC-04). `remaining` (IB's orderStatus, the demo's, and for Alpaca the adapter's `qty` less `filled_qty`, since its order has no such field) is written to `order_event.remaining` for diagnosis and never read; `client_id` is not a column (it reaches `TrackedOrder::client_id`). |
| `Execution` | `src/market/broker.hpp:97` | `OrderEvent` subtype `Execution` (`source` = execution) | yes | `received` is runtime only (not bound by `append_execution`). `side` and `symbol` go to `raw_json`; so does an `UnderlyingMark` for a new live option fill (`raw_json.underlying`, 0016 C1). |
| (no struct) `OrderEvent` | none | `OrderEvent` | yes | The events are `OrderUpdate` (status) and `Execution` (fills). Commissions are a separate event row (`source` = commission). |
| `JournalOrder` | `src/trading/journal.hpp:52` | none | no | Built by `OrderJournal::load` (`src/trading/journal.cpp:297`) from `order_op` and `order_event`. Transient. |
| `FillRow` (trade history) | `src/trading/journal.hpp` (`struct FillRow`) | `OrderEvent` (`Execution` and commission rows) plus the order's first `OrderOp` | no | A read copy built by `OrderJournal::read_fills` (`src/trading/journal.cpp`): one execution or commission row (an execution with the underlying's price recorded with it, `raw_json.underlying`, when there is one: 0016) with the broker, paper flag and `request.instrument.multiplier` of the order's first op that isn't a cancel (by rowid), or for an outside order the broker from its `ext:<broker>:<id>` ref. Every year, every broker, outside orders included. Transient; never written back, and nothing on the order path reads it (docs/trade-history-plan.md H1). |
| `UnderlyingMark` (chart overlays, 0016 C1) | `src/trading/journal.hpp` (`struct UnderlyingMark`) | `Execution` (`raw_json.underlying`) | yes, in the execution's row | The underlying's price at a live option fill: `px`, `basis` (`mid` or `last`), `at` (the quote's time). Made by `OrderService::underlying_mark_for` in `on_execution` (`src/trading/order_service.cpp`) from the hub's `SnapshotTopic` and `FeedStatusTopic` of the underlying, by the rule in `orders::underlying_mark` (nothing from a stale snapshot, a delayed feed or a delayed quote), for a new live option fill only (`Execution::received` set; not a replay, a correction or a repeat). The underlying is the order's own instrument's (`Instrument::underlying`) when this store knows the contract (`id` not 0), else `Env::underlying_of` (`MarketStore::find` lookups only, `main.cpp`: the stored contract's underlying, else the stock its OCC root names by the shared rule, `market::symbology::root_underlying`, C2). Copied into `append_execution`'s writer closure, written on the execution's first row only. Display only: no order check or order state reads it; `read_fills` gives it back as `FillRow::underlying_*`. |
| `Position` / `PositionList` | `src/market/broker.hpp:63`, `:85` | none | no | Ephemeral: a broker's list, not stored. |
| `AccountSummary` | `src/market/broker.hpp:262` | none | no | Ephemeral. |
| (no struct) quote tick | none | none | no | The nearest types are `hub::QuoteEvent` (`src/hub/hub.hpp:57`, one update) and `hub::QuoteSnapshot` (`:95`, aggregated). The stored form is `Bar`, written through `HistoryService`. |
| `MarketQuote` | `src/market/broker.hpp:241` | none | no | A copy made for order checks (§3). |
| `OptionTick` | `src/hub/hub.hpp:123` | none | no | Option market data. Open interest is stored separately (`option_oi`). |
| Live stream reconciliation state | `HistoryService::StreamState` (`src/history/history.hpp`) | none | no | Per open instrument (GUI thread, `on_feed_status`): whether the live feed is streaming, the time it was lost, and whether the current regular session was reconciled once after the first live status during a regular session (never for a synthetic instrument; the exchange is read from `instruments_` under `m_`). Resets with the process; repeated live status and reconnect gap fetches are deduplicated. |
| A chart's live minutes | `HistoryService::LiveMinute` in `Entry::bucket_minutes` (`src/history/history.hpp`) | none (each source stores its own minutes: `LiveBarBuilder` provisional rows, `on_live_bar` a provider's final ones) | no | Per open series, guarded by `m_`: each live minute after the history, as the provider's own bar (IB keepUpToDate, Alpaca, demo) and as `LiveBarBuilder` built it from trades (`hub::LiveBar::from_trades`). `shown()` gives the provider's bar, its close moved by a newer trade (and the high or low that close passes; the trades' own high and low never count) until its final bar, which is shown as it is; trades alone when the provider sent none. Cleared by `Entry::reset_live`. |
| (no struct) guardrail state | none | `Setting` rows | limits and switches: yes; check results: no | The nearest types are `OrderService::Limits` (`src/trading/order_service.hpp:124`), the per-account switches `enabled_` (`:317`), and the `Issue` results of `validate()`. Persisted as `Setting` keys `trading_max_contracts`, `trading_max_shares`, `trading_max_notional`, `trading_market_quote_max_age_s`, `trading_enabled` and `trading_accounts_seen`: read at start-up (`src/trading/order_service.cpp:148-157`), written by `set_limits` (`:175-190`), `set_account_enabled` (`:271`) and `remember_account` (`:293`). The live sign-off is in `trading.ini`, outside SQLite (`orm.json` observation 7). |
| (no struct) trade history fee rates | none | `Setting` rows (F22) | yes, `user2.db` | Keys `trade_history_fee_per_contract.<broker>` and `trade_history_fee_per_share.<broker>`: the fee estimate for a broker that doesn't report commissions (D6 of docs/trade-history-plan.md). Read only by the trade history's `Env::fee_rate` (`src/app/main.cpp`, each rebuild); no order check reads them. An absent, empty or unreadable value is no rate. |
| `trades::Fill`, `trades::Trade` and what the page shows | `src/trades/round_trips.hpp` | none | no | Derived from `FillRow`s by `normalise` and `build_trades`, held by `TradeHistoryService` (§2). Transient. A `Fill` carries its row's recorded underlying (`underlying_px`, `underlying_basis`, `underlying_at`; 0016 C2), or the one of the row a correction replaces when the correction has none. |
| `trades::ChartTrades` (chart overlays, 0016 C2) | `src/trades/chart_trades.hpp` | none | no | One account's trades on one underlying, each a copy of its `Trade` with a `ChartLeg` per leg (its date, whether it is an expiry close or part of a fill through zero, and its fill's recorded underlying), made by the pure function `trades::for_underlying` from `TradeHistoryService::trades()` and `fills()`. Held by no service: from C3 each chart builds its overlay from it on the GUI thread and keeps only that. Transient. |
| `chart::TradeOverlay` (chart overlays, 0016 C3) | `src/chart/chart_types.hpp` (`TradeOverlay`, `OverlayTrade`, `TradeMark`, `TradeLink`, `TradeBadge`, `OpenLine`, `TradeCard`) | none | no | What one chart's Trades layer draws: per trade its id, result colour role and card text; per leg a mark (time, price, side, opening, expiry, above or below, ring, label); the FIFO links, badges and open lines. Made by the pure builder `ui::chart_trades` (`src/ui/chart_trades.hpp`) from a `trades::ChartTrades`, the layer's `TradesConfig` and the Portfolio panel's rows (an open trade's mark and unrealised P&L, read when built, D5 of 0016). Plain data with colour roles, not colours: the view resolves them when painting, so a theme change needs no rebuild. Held by `ChartView::trades_`; transient, never stored. The layer's settings (`TradesConfig`) are stored with the layer (`LayoutTemplate` and `Workspace` JSON). |

### 1.1 Canonical primary keys

| In-memory object | Canonical key | Other identifiers | Rule |
|---|---|---|---|
| `Instrument` | `symbol` (`Instrument::code`), unique per store file and case-insensitive (`COLLATE NOCASE`, `src/store/stores.cpp:23`), with `kind` stored alongside | `InstrumentId` (`src/base/types.hpp:20`, a `qint64`, local to one store file) | Rule: persist and compare by the symbol and kind. An `InstrumentId` is a handle valid only in the store that issued it. It must not be stored across stores or sent to another process. §4.3 and §4.4 show where the journal breaks this. |
| `BrokerContract` | `(broker, symbol)` as the cache key | the broker's `ref` (IB `conId`, Alpaca asset id) | `ref` is only meaningful for its own broker. Never compare `ref` across brokers. |
| `TrackedOrder` | `order_ref`: the app's UUID, stable across amends (`src/market/broker.hpp:180`) | `broker_order_id`, `perm_ref`; `"ext:<broker>:<id>"` for orders from outside the app (`order_service.hpp:78`). A broker order id names the order only together with `client_id`, the API client that placed it (IB; `order_service.hpp:87`; §4.2) | A replace that creates a new broker order gets a new `order_ref`, linked through `replaces` / `replaced_by` (`order_service.hpp:107`). The link is set when the replacement is sent (`order_service.cpp:803`) and when the broker reports it (`:1285`). |
| `OrderOp` | `op_id`: UUID, committed to `order_op` before dispatch | `order_ref` + `kind` (place / amend / cancel) | Every event of the app's order carries the last op recorded for it (`order_event.op_id` from `TrackedOrder::last_op`, `order_service.hpp:90`; §4.2). `order_op.client_id` is the API client the op is sent as (`order_service.cpp:763`). |
| `OrderEvent` | `order_event.id` (rowid) | executions: `(source, exec_id)`, unique by `UNIQUE (source, exec_id)` (`src/store/stores.cpp:78`) | Rule: a status event has no natural key; dedupe only where a unique key exists. |
| `Execution` | `(source = 'execution', exec_id)` | `order_ref` | Broker exec ids are unique per broker. |
| `Position` | `(broker, account, symbol)` | `symbol` is the app's own form: a ticker or compact OCC (`src/market/broker.hpp:65-67`) | Non-stock positions have no instrument; `symbol` is shown only. |
| `AccountSummary` | `(broker, account)` | `AccountSummaryTopic::key()` (`src/market/broker.hpp:277`) | Matches the hub key. |
| `MarketQuote`, `QuoteSnapshot`, `QuoteEvent` | `InstrumentId` (same caveat as `Instrument`) | `code` | Hub topics are keyed by `InstrumentId`. |
| `OptionTick` | `InstrumentId` of the option | OCC `code` | Same caveat. |
| `Setting` | `key` | none | `Setting` is the only persisted home for limits and switches. |

---

## 2. Single source of truth and ownership matrix

| Runtime entity | Owning container | Sole writer thread | Read pattern | Other copies (§5) |
|---|---|---|---|---|
| Order state (`TrackedOrder`) | `OrderService::orders_`, `std::deque` (`order_service.hpp:301`) | GUI thread. Only `OrderService` members mutate it: the apply paths `set_state` (`order_service.cpp:1009`), `on_update` (`:1171`) and `on_execution` (`:1317`), called from hub subscriptions (`order_service.cpp:220-230`); and `send` (`:745`), its dispatch callback (`:849`), `ack_timeout` (`:1047`), `restore_pending` (`:1085`), `undo_pending` (`:1124`), `on_warning` (`:1146`), the reconcile callback (`:1391`), `mark_resolved` (`:1417`), `set_env` (`:165`, re-resolving instruments) and `add_order` (`:939`) from `load_journal` (`:1443`) and `restore` (`:1458`) (DOC-08). | `const` access only: `orders()` returns `const std::deque<TrackedOrder>&`; `order(ref)` returns `const TrackedOrder*` (`:933`). | `order_current` view (persisted, derived; no code reads it); `JournalOrder` (start-up and replay only). |
| Order journal rows | `user2.db`, through `StoreWriter` | `StoreWriter` thread (`src/store/stores.hpp:43-68`). The GUI thread waits on synchronous commits (`record_op`, `journal.cpp:177`) and on `flush()` before each read (`load`, `current`, `op_count`; DOC-07). | SQL reads on the GUI thread under the store mutex (`OrderJournal::load`, `journal.cpp:298-299`; `OrderJournal::current`, `:430`). | none |
| Order fingerprints and pending signals (journey findings batch 2) | `OrderService::order_keys_` (`QHash` of order ref to the bytes of `order_key`: every field validation, the cancel rule and the netting read) and `executions_pending_`; `OrdersPanel::counts_pending_` | GUI thread: `OrderService::changed` and `load_journal` write the fingerprints; `schedule_executions_changed` and `OrdersPanel::schedule_counts` set and clear the flags | `changed` compares the fingerprint before it bumps the epoch, so a message, a check's sources or an unchanged echo no longer refuses an op at the router (DEF-05). The flags merge a burst into one `executions_changed` or one tab recount per event-loop turn (PERF-03, PERF-05) | none: derived from `orders_`, rebuilt at each change; runtime only, reset on restart |
| In-flight `OrderOp` | `Draft` → `Confirmation` → `OrderOp` value (`order_service.hpp:48`, `:56`) | GUI thread builds it. IB: the router's feed thread receives a copy in a `client_.post` closure (`ib_orders.cpp:386`). Alpaca: the order lane holds the copy and runs the check on the GUI thread (`alpaca_trading.cpp:195-216`, `:956-962`); the demo checks it inside `dispatch` (`demo_broker.cpp:136-145`). | value copy, plus the epoch atomic `epoch_` (`order_service.hpp:276`), bumped by every change validation reads: orders, holdings, an account's switch, the live sign-off and, since DEF-10, a changed trading limit (`OrderService::set_limits`). Since Alpaca A4 the request carries `effect` (open or close), which `confirm` decides (`OrderService::position_effect`) and the hash pins; `submit` refuses the op if it would be decided otherwise then. An amend keeps its order's | `OrderOp::request` copy; `TrackedOrder::request` (`:81`); `payload_json` (`request.effect`, written only when decided) |
| Broker positions | IB: `IbAccount::positions_` (`src/ib/ib_account.hpp:121`), with `positions_generation_` (the connection generation the list was requested under, read with the clearing, under `m_`) and `held_execs_` (`:137`: per position, the live fills IB's position messages haven't reflected yet, oldest first, each with its local receipt time and signed quantity; a position message takes off the change it reports, and the list's as-of time stays before the oldest fill left); demo: `DemoBroker::holdings_` (`src/demo/demo_broker.hpp`) | Broker callback thread (IB: the feed thread) | hub `PositionsTopic`, read with `hub_.last` (`order_service.cpp:318`, `portfolio.cpp:142`): the one copy | none. `OrderService::Broker` keeps only a fingerprint of the holdings (`holdings_key`), for the epoch check. |
| Account summaries | IB: `IbAccount::summaries_` (`src/ib/ib_account.hpp:122`) | feed thread | hub `AccountSummaryTopic`, read with `hub_.last` (`portfolio.cpp:203`) | none: the portfolio reads the hub. |
| Executions (broker view) | IB: `IbAccount::execs_` (`src/ib/ib_account.hpp:126`), which merges corrections and commissions before it publishes | feed thread | hub `ExecutionsTopic`, consumed by `OrderService` | `TrackedOrder::executions` (the one copy the app holds, read by the portfolio through `executions_of`, `order_service.cpp:1515`); `order_event` rows (stored). |
| Last value of any topic | `DataHub` last-value cache, read by `DataHub::last` (`src/hub/hub.hpp:354`) and `last_any` (`src/hub/hub.cpp:136`), under `DataHub::m_` (`hub.hpp:386`) | whichever thread publishes | `hub_.last(topic)` | none |
| Stock and option price state | `history::QuoteService` (`src/history/history.hpp:231`); an option's price fields come from its `OptionTickTopic` while held (decision 0012) | GUI thread (its subscriptions deliver on its own context) | hub `SnapshotTopic`, read with `hub_.last` (`order_service.cpp:377`, `portfolio.cpp:348`) | none: the portfolio reads the snapshot when it makes a mark (`inputs_of`), and the order checks read it too, as does `OrderService::underlying_mark_for` (the underlying's price recorded with a live option fill, 0016 C1; display only). Greeks stay on `OptionTick`. |
| Instrument metadata | `InstrumentMaster` (`src/market/market.hpp:139`, `resolve` at `:147`), backed by the market store. An option's underlying, when nothing names it, is the stock the shared root rule names (`market::symbology::root_underlying`, 0016 C2), which the trade engine, the order service's `underlying_of`, the chain service and the Alpaca option stream also use | GUI thread (`resolve`; `repair_option_underlyings` once at start-up in `main.cpp`, before any service holds an instrument); `StoreWriter` (inserts, and the repair's one transaction) | by-value copies | `HistoryService::instruments_` (`history.hpp:193`, kept on purpose: see D5); `OptionChainService::underlying_` (`src/options/options.hpp:154`); `OrderFormCore::in_` (`src/ui/order_form.hpp:153`, one per order form); watchlist `Row::in` (`src/ui/panels.hpp:59`). The portfolio keeps none (it asks the master). |
| Secrets (macOS, Linux) | `g_keychain_cache` and the fallback `g_session_secrets` (`src/base/base.cpp`, behind `base::SecretStore`) | GUI thread: `write`, `read_stored`, `remove` | `SecretStore::read`. A value read from or written to the keychain is cached, so each item is asked for once per run; a failed or missing read isn't cached. A change made outside the app is seen after a restart. Windows reads Credential Manager each time. | `BrokerSettings` values copied into the provider configs and the settings fields. |
| Limits and account switches | `OrderService::limits_` (`order_service.hpp:312`) and `enabled_` (`:317`) | GUI thread (`set_limits`, `order_service.cpp:175`; `set_account_enabled`, `:271`) | getters | `Setting` rows (persisted) |
| Contract cache | `market::BrokerContractCache` (`src/market/registry.hpp:136`), backed by `broker_contract`; `alive_` (a `shared_ptr` each fetch's completion holds weakly, so an answer that arrives after the cache is destroyed is dropped) | GUI thread for `get`; `StoreWriter` for `put` (`UserStore::put_broker_contracts`) | `get()` | `IbContracts::pending_` (`src/ib/ib_contracts.hpp:76`), in-flight only |
| Alpaca account and positions (A1) | `trading::AlpacaAccount` (`src/alpaca/alpaca_trading.hpp`): `info_` and `positions_` (`std::optional`; `positions_` is set only by a complete read of both endpoints), `number_` (the last successful account number, kept across failed reads), and the 30 s `refresh_` timer (running only while trading is on for the account). Since A4: `as_of_` (the published list's `time`: when the read was sent that showed every fill received), `expected_` (the position each fill not yet seen in a read should leave, by symbol, from `expect_fill`, which the router calls for each new stream fill) and `settle_tries_` (re-reads every second, at most 10, until a read shows the fills; past that the list is taken as it is and a warning is logged) | GUI thread: the REST scheduler's completions (`AlpacaAccount::reload`), `set_trading_enabled` from `main.cpp` | `info()`, `complete_positions()`, `held()` | hub `PositionsTopic{alpaca}` and `AccountSummaryTopic{alpaca, account}`, published from the same copy (the summary's day P&L is `equity` less `last_equity`, its unrealised the positions' sum; no realised). Nothing persists them: a restart starts with no complete list. |
| Alpaca account list and paper flags (A1) | `AlpacaLiveProvider::accounts_` (`src/alpaca/alpaca_providers.hpp`, guarded by `m_`) | GUI thread: `AlpacaLiveProvider::set_accounts`, called from the account's completion | hub `BrokerStatusTopic{alpaca}.accounts`, which `OrderService::paper_of` reads | none. The live provider is the topic's only publisher, so its status and the account list can't overwrite each other. |
| Alpaca order lane (A0) | `trading::AlpacaOrderLane::queue_` and `tokens_` (`src/alpaca/alpaca_trading.hpp`) | GUI thread: `send` and `pump`; the transport's answers return there (`QNetworkReply::finished`) | none outside the lane | none. Each queued request is answered once, including when the lane is destroyed. |
| Alpaca contract lookups (A2) | `trading::AlpacaOrderRouter::merger_` (`base::InflightMerger`, lock-guarded) and `cache_` (`market::BrokerContractCache` over the user store) | GUI thread: `resolve`; the REST answers return there. `cache_->put` goes through the user store's writer | none outside the router | `broker_contract` (alpaca, symbol): raw facts only, a day's freshness; the Alpaca chain writes the same option detail (`option_contract_detail`), and an option row without a size is looked up again. A 404 or a failed request is never stored. A destroyed router answers its waiters with a refusal and stores nothing. |
| Trade-updates connection (A0) | `trading::AlpacaTradeStream`: `ws_`, `reconnect_timer_` and `reconnect_` (feed thread); `running_` (GUI thread) | feed thread (`FeedThread` `alpaca-trade-updates`) | frames go to the owner's `Callbacks::frame` on the feed thread | none yet. The router (A3) marshals the frames to the GUI thread before it reads them. |
| Alpaca order router state (A3) | `trading::AlpacaOrderRouter::generation_` (connection generation, `quint64`), `listening_`, `last_reconcile_`, `seen_execs_` (`QSet<QString>` of execution ids), `filled_hw_` (`QHash` of highest cumulative fill per order id), `refused_` and `reconciling_` (the write gate's two waiting states: Alpaca refused the connection, or a reconcile is still being read), `alive_` (liveness token) | GUI thread: `dispatch`, the lane's `check`/`written` callbacks, `on_frame`, `on_stream_state`, `reconcile`, `publish_*`. The stream's frame and state callbacks run on the feed thread and are marshalled to the GUI thread with `QMetaObject::invokeMethod` (queued) before they touch the router | `OrdersTopic` and `ExecutionsTopic` on the hub, from the GUI thread only. The order service applies them through its one apply rule | Read by the order service's ops (generation check). `seen_execs_` and `filled_hw_` are in memory only: a restart forgets them, and a fill is then published again from reconcile unless its record has a cumulative quantity (plan, Still open 3). Reply callbacks hold a weak reference to `alive_` and return once the router is gone. One reconcile's fills wait in its pass (`reconcile_reads`, a shared `Pass`) until both order reads have answered, and take the app's order ref from those records (journey findings DEF-07); the pass ends with the reconcile. Since A4: `open_refs_` (`QHash` of order ref to account, Unknown flag and when the router last published it; GUI thread), the app's orders not yet ended, kept by `publish_update` and replaced by `watch_orders`, which the order service calls when the router is added (the journal's orders) and before each reconcile it asks for, leaving out orders still being sent. Those of the current account that neither order read returns are looked up by client order id within the pass (source `order lookups`). A lookup's "not found" is published as Unknown only for an order not already Unknown and not published since the pass began; a failed lookup leaves the order as it is and doesn't fail the pass. A found record gives its fills their ref; the fills wait for the lookups. The fills are read page by page (`read_fills`, 100 a page, at most 100 pages) into a vector the read's callbacks share and hand to the pass at the end. In memory only. |
| Trade history (H3) | `trades::TradeHistoryService` (`src/trades/trade_history.hpp`): `rows_` (the `FillRow`s read), `watermark_` (the last `order_event.id` read), `normalised_`, `trades_`, `accounts_`, `generation_`, the per-selection `cache_`, `leases_` (how many `Lease`s are held: the page's, and from 0016's C3 each chart's), the flags `dirty_`, `loaded_`, `built_`, `reading_`, `stale_`, `logged_` (skipped rows already logged), `instruments_` (the master's answers by symbol, shared with a worker under its own mutex; cleared on refresh, `set_env`, the clock and `InstrumentMaster::master_updated`), `work_`, `worker_busy_` and `applied_generation_` (one rebuild on a worker at a time; one asked for meanwhile starts when it lands) | GUI thread. From 5,000 rows a rebuild runs on the worker pool over a copy of `rows_` and an `Env` whose GUI-thread functions (`paper_of`, `reports_commission`, `fee_rate`) are resolved before it starts; the result returns by a `QFuture` continuation on the service's thread, and one from an older generation is dropped (the next worker then starts) | const accessors (`trades()`, `fills()`, `accounts()`, `results(selection)`, `month_grid`, `completeness`) for the page; `changed()`, `reading_changed()`, `completeness_changed()` | derived from `order_event` and `order_op` (`read_fills`), rebuilt on change, reset on restart; never read by `OrderService` or any order check (§5 D11). Starts a read only while a lease is held (`lease()`, 0016); a read under way when the last lease goes runs to its end and rebuilds; `executions_changed` while none is held only marks it. The `--demo --demo-trade-history` source is in memory and never written. |
| Trade history page (H5) | `ui::TradeHistoryPanel` (`src/ui/trade_history_panel.hpp`): `lease_` (the service lease, held from show to hide), `kpi_` (the card labels), `DayTradesModel::rows_` (a copy of the day's or week's closed trades), `day_from_` / `day_to_` / `week_` / `week_of_` / `day_chosen_` (the day table's range, a week's clamped to the calendar's month, its Monday, and whether the calendar chose it), `cal_year_` / `cal_month_` (the calendar's month, D10), `cal_override_` (with Whole year, the month Prev and Next moved the calendar to; a new selection or a restore clears it), `PnlCalendarModel::grid_` (H6: a copy of the shown month's `trades::MonthGrid`, rebuilt on each refresh) and its selection (the day table's range); `CumulativeChart::points_`, `CallsPutsChart::cp_` and `TickerChart::rows_` (H7: copies of the selection's `Results` curve, calls and puts, and ticker rows, with each chart's axis; replaced on each refresh), `style_` (a `PnlStyle` from the palette); `ui::TradingPage::fee_contract_` / `fee_share_` (the fee-rate fields) | GUI thread | `kpi(name)`, `day_model()`, `day()`, `calendar_month()`, `completeness_badge()` | derived from `TradeHistoryService::results` and `closing_between`, rebuilt on `changed()`, on a filter change and on a palette change; nothing stored but the page state (H4). Settings → Trading writes `Setting` `trade_history_fee_per_contract.<broker>` and `trade_history_fee_per_share.<broker>` (F22) even without an order service, and closing Settings calls `reload_settings()`. |
| Chart trade overlays (0016 C3) | each `ui::ChartWindow`: `trades_lease_` (a `TradeHistoryService::Lease`, held while its Trades layer is shown and `shown_in_workspace()`), `trades_account_` (the account key, from Setting `chart_trades_account`), `trades_key_` (symbol, account, config, intraday or daily, the generation the service's trades are from (`applied_generation()`, not `generation()`, which moves on while a worker rebuilds) and whether it has loaded: an unchanged key skips the rebuild), `trades_on_symbol_` (the account's trades on the symbol, for the menu's note), `trades_refresh_` (a 1 s single shot: the Portfolio panel's changes refresh an open trade's card), `trades_clock_` (a minute's tick while an open trade is shown: its time held); each `chart::ChartView`: `trades_` (the overlay), `trade_geo_` (the last paint's mark, line, badge and axis-tag geometry, for `trade_at` and the hover pass; dropped when a new overlay changes the drawing, until the next paint), `hover_` (the hovered trade, kept by id across a rebuild), `card_rect_`, `overlay_log_` | GUI thread | `ChartView::trade_overlay()`, `trade_at()`, `hovered_trade()`, `trade_card_text()`; `ChartWindow::trades_layer()`, `trades_account()`, `trades_on_symbol()`, `holds_trades_lease()` | derived from `TradeHistoryService::trades()` and `fills()` (`trades::for_underlying`, then `ui::chart_trades`), rebuilt on the service's `changed()`, a symbol, interval, account or layer config change, and when the layer is shown again; never written. A card-only change (a mark or unrealised P&L) keeps the cached chart image. The account is shared: choosing one writes the setting and `MainWindow` sets it on every chart (O3). |
| Order forms (Quick Trade plan, Q0) | each `ui::OrderFormCore` (`src/ui/order_form.hpp`), a child of its form (the Order Ticket; Quick Trade from Q1): `in_` (the instrument), `contract_`, `contract_broker_`, `resolve_seq_`, `finding_` and `contract_msg_` (the broker contract and its lookup; an answer for an older lookup is dropped), `quote_sub_`, `feed_sub_` and `quote_hold_` (the form's `TicketDemand` on the instrument's snapshot and `QuoteService`'s hold, while the form is shown), `dialog_` (the confirmation dialog, while `send` runs) | GUI thread | the form's getters. `send` takes the form's draft once, when its button is pressed, and submits the `Confirmation` `confirm` returned for it, never a draft rebuilt after the dialog | none stored. The draft lives only inside one `send`; the order goes to `OrderService` and its journal as before. |
| Main window view and chart demand (H4) | `MainWindow::stack_` (a `QStackedWidget`: the dock manager, then `TradeHistoryPanel`), the exclusive Charts / Trade history actions; `ChartWindow::workspace_` (the dock manager) and `demand_key_` (the instrument and channels its `live_demand_` holds); `TradeHistoryPanel`'s wanted filters (`wanted_timeframe_`, `wanted_month_`, `wanted_account_`, `wanted_ticker_`) and splitter sizes | GUI thread | `MainWindow::view()`; `ChartWindow::shown_in_workspace()` (`isVisibleTo` the dock manager and its window shown), so a chart keeps its live demand behind the Trade history view and `update_live_demand` keeps an unchanged subscription; the other panels release theirs on hide as before | none. The view isn't saved (the app starts on Charts); the page's filters are saved with the workspace (`trade_history` in the workspace JSON). |

### 2.1 Order state is derived only from OrderOp and OrderEvent

**Rule:** the in-memory order state is a function of the journal's `order_op` and `order_event` rows, and nothing else
changes it. The state after a restart must equal the state the running app had.

**Status: partly true.**
- **Verified:** only `OrderService` mutates `TrackedOrder`. UI code gets `const` access (see the table above). No UI
  file writes an order. Broker adapters only publish `OrderUpdate` and `Execution` on the hub (`ib_orders.cpp:640`,
  `demo_broker.cpp:233` and `:398`, and Alpaca's `publish_update` and `publish_execution`, `alpaca_trading.cpp:893`, `:895`)
  and never touch `TrackedOrder`.
- **Verified:** the rule for how a state moves is `fold_state` (`src/trading/journal.hpp:44`, defined at
  `src/trading/journal.cpp:43`). `OrderJournal::load` calls it, and so does the live path in `on_execution`
  (`order_service.cpp:1376`) and in `on_update` (`:1211`). The live path also sets states directly in `set_state`.
- **Not true:** `TrackedOrder` holds fields that no event carries: `pending_amend`, `amend_waiting`, `pending_cancel`,
  `before_change`, `net_floor`, `maybe_sent`, `resolved`, `status_filled`, `checked`, `replaces`, `replaced_by`
  (`order_service.hpp:77-119`). Some are transient and reset on restart; some are not reconstructed from the journal.
  `client_id` and `last_op` are: a restart reads them from `order_op` (`journal.cpp:335-343`, `order_service.cpp:1482-1483`).
- **Resolved for readers:** `OrderJournal::current` replays the events with `fold_state` (`journal.cpp:430`), so the
  state the Orders dock checks is the app's state. The `order_current` view still holds the last reported status (§4.4(b)).

**Enforcement required (Rule):**
1. One `apply(TrackedOrder&, event)` function, called by the live path and by the journal replay. **Not implemented:**
   the live path and `OrderJournal::load` each call `fold_state` in their own code.
2. Every field of `TrackedOrder` is either derived from events, or listed here as runtime-only and reset on restart.
   **Not implemented.**
3. A test that replays a recorded event sequence and asserts that `order_current.state` equals `TrackedOrder.state`.
   **Partly implemented:** `test_trading.cpp:1245` ("the journal reports an order's state as the app holds it, also
   after a late status") checks the replay against the app's state for a late status after a fill. It does not read the view.

Items 1 and 2 are the consolidation work in §5.

---

## 3. Thread affinity and synchronization

| Thread | What runs on it | Primitive | Rule |
|---|---|---|---|
| **GUI thread** (Qt main) | `OrderService`, `OrderJournal` (caller), `QuoteService`, `BrokerPortfolioService`, `TradeHistoryService`, all panels and dialogs. `IbOrderRouter` answers return here by `Qt::QueuedConnection` (`ib_orders.cpp:374`). | none needed: one thread owns these objects | Never wait on another thread longer than one commit. The blocking calls on this thread (DOC-07): `OrderJournal::record_op` waits on the writer (`journal.cpp:177`), and `load`, `current` and `op_count` flush it first (`flush()` is `StoreWriter::run`; `journal.cpp:298`, `:430`, `:443`). `load` runs at start-up, on "Show earlier orders" and when a broker reports an app order that isn't in memory (`OrderService::restore`). `OrderJournal::read_fills` (the trade history) also flushes, then holds the store lock for one chunk of at most the rows it is asked for (a rowid range scan, 5,000 rows a chunk, one chunk per event-loop turn), so a `record_op` waits for one chunk at most: 4 ms in H3's measurement over 50,000 rows (decision 0015). Recording the underlying with a live option fill (0016 C1) adds no wait on the user store: `on_execution` reads two hub values (`DataHub::m_`, a leaf), and only for an option fill whose order doesn't name its underlying (an outside order, or a contract this store doesn't know) up to three `MarketStore::find` lookups under the market store's lock, as the UI's lookups do: each may wait for one market-store write, and the journal post waits behind them. The mark then rides the execution's existing `StoreWriter` post. |
| **Feed thread** (`market::FeedThread`, `src/market/live_alloc.cpp:233-250`; one per provider, e.g. `IbClient::feed_`, `src/ib/ib_client.hpp:73`) | The IB connection (`ibproto::Connection`), `IbAccount` callbacks, `IbOrderRouter` write closures (`client_.post`, `ib_orders.cpp:386`), the `still_valid` check for IB (`transmit_check`, `order_service.cpp:720`; Alpaca and the demo run it on the GUI thread), and the Alpaca trade-updates connection (`AlpacaTradeStream`, A0; the frames are handed to the owner on this thread and marshalled from there). | `std::atomic`: `IbOrderRouter::read_only_`, `link_down_` (`ib_orders.hpp:92`); `IbClient::state_`, `running_` (`ib_client.hpp:87-88`); `OrderService::epoch_` (`order_service.hpp:276`). `std::mutex m_` per class: `IbClient` (`ib_client.hpp:94`), `IbAccount` (`ib_account.hpp:114`), `IbOrderRouter` (`ib_orders.hpp:94`). | Rule: a feed thread never reads `OrderService` or `TrackedOrder`. It reads copies and atomics only. `transmit_check` captures a copy of the quote and the epoch (`order_service.cpp:720-743`). |
| **Store writer** (`StoreWriter::loop`, `src/store/stores.cpp:166-182`) | every SQL write for one store file | `std::mutex q_m_` + `std::condition_variable cv_` (queue, `stores.hpp:63-64`); `std::recursive_mutex& db_m_` (the connection lock, shared with readers, `stores.hpp:62`) | The writer swaps the queue under `q_m_`, releases it, then takes `db_m_` to run the batch. |
| **Readers of a store** | GUI thread: the journal and the stores | `UserStore::m_` (`stores.hpp:283`), the same recursive mutex the writer takes as `db_m_` | Rule: call `flush()` or `run()` before taking the store lock, never inside it. `OrderJournal::load`, `current` and `read_fills` do this (`journal.cpp:298-299`, `:430`; `read_fills`). |
| **Hub** (`DataHub`) | subscriptions and the last-value cache | `std::mutex m_` (`hub.hpp:386`); per-subscription `s->m` (`hub.hpp:282`) | The ordered path appends under `s->m`, releases it, then queues the drain with `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` (`hub.cpp`, `DataHub::deliver`, about lines 158-190). No subscriber callback runs under `m_`. |
| **Worker pool** (`QtConcurrent::run`) | history fetch (`history.cpp:289`), demo loads (`demo.cpp:229`), parsing; the trade history's rebuild from 5,000 rows (`TradeHistoryService::rebuild`) | `HistoryService::m_` (`history.hpp:172`); `DemoMarket::mu_` (`demo.hpp:124`, recursive); the trade history's instrument cache mutex (held only to read or insert an answer, never across a store call) | Results come back to the GUI thread through queued calls. The trade history's worker reads the calendar (`MarketCalendar::m_`, the tz database's mutex) and the market store (`MarketStore::m_`) through `Env`, one lock at a time; the service's destructor waits for it. |
| **Process-wide** | log and secrets | `QMutex g_log_mutex`, `g_secret_mutex` (`src/base/base.cpp:35`, `:76`) | leaves; nothing else is taken inside them |

**Lock-order rules (Rule):**
1. A feed thread never takes an `OrderService` or journal lock. It hands data over by a hub publish (which takes
   `DataHub::m_`, a leaf) or reads an atomic.
2. No lock is held while calling into another module's callback.
3. The store lock is never held while waiting on the writer. The writer takes `q_m_` and `db_m_` one after the other,
   never both.
4. **Open:** no code path found holds two of the module mutexes at once. If one is added, its lock order must be written
   here first.

---

## 4. Resolution of the orm.json observations

### 4.1 Outside orders (`raw_json.outside = true`)

- **Current behaviour (verified).** `OrderUpdate::app_owned = false` (`broker.hpp:154`) produces a `TrackedOrder` whose
  `order_ref` is `"ext:<broker>:<id>"` (`order_service.hpp:78`). It lives in memory only. `append_update` still writes the
  event with `raw_json.outside = true` (`journal.cpp:212`). On load, `OrderJournal::load` reads events only for orders that
  have an `order_op` row (`journal.cpp:347-351`, `:368`), so those events are never read back. They are absent from `order_current`.
- **Restart (verified).** `reconcile()` (`broker.hpp:336`, on `market::IOrderRouter`) asks the broker again, so outside
  orders come back from the broker, not from the journal.
- **The app's own orders the restart didn't read (journey findings DEF-08).** A report of an app order that isn't in memory
  (an IB completed order finished before the days a restart reads) is not made an outside order: `OrderService::restore`
  reads that order back from the journal (`journal_.load(0, ref)`, built by `from_journal`, as a restart builds it) and the
  report is applied to it. Only an order the journal doesn't hold becomes an outside order, once.
- **Unknown (journey findings DEF-09).** `unknown_refs_` (the banner and the status bar count) holds the app's own Unknown
  orders only, and `mark_resolved` refuses an outside order. An outside order the broker reports as Unknown (an `Inactive`
  TWS order) is still listed, read-only, in the Unknown tab.
- **Decision (Rule):** outside orders stay out of `order_op`. An `order_op` row is a commit made before this app transmits,
  and an outside order was never transmitted by this app. Keep this, and state it as a design note rather than a defect
  (orm observation 5 should say so).
- **Risk control (closed):** `available_to_close` (`order_service.cpp:350-361`) subtracts every working, pending and Unknown
  closing order, outside orders included: a sell working in TWS holds back the shares it may sell. Test: "covered closes
  count working, pending and Unknown closes and skip the size limits", section "a working close entered outside the app
  counts too" (`tests/app/test_trading.cpp:118`; DOC-10).

### 4.2 Amend and cancel attribution (`order_event.op_id`), and the client an order id belongs to

- **Current behaviour (verified).** `record_op` commits the `OrderOp` with its `op_id` before dispatch
  (`journal.cpp:166-196`). `mark_dispatched` records the transmit (`journal.cpp:198`). Until the broker answers, the change is
  carried in memory: `pending_amend` (`order_service.hpp:102`), `pending_cancel`, `amend_waiting`, with an ack timer
  (`arm_ack_timer` at `order_service.cpp:1031`, `ack_timeout` at `:1047`). `before_change` holds the state to return to.
- **Why the broker cannot supply `op_id`.** Broker answers identify an order by `broker_order_id` or `perm_ref`, not by
  our `op_id`. A refusal does name which change it refers to: `OrderUpdate::refused` is `Cancel` or `Unspecified`
  (`broker.hpp:166`).
- **Rule.** Match an answer to its change by `(order_ref, kind)`, using `refused` where the broker gives it. `op_id` is the
  journal's key for the op, not a value the broker returns.
- **Restart (verified).** An `order_op` row with `dispatched_at` NULL means the process may have died around the transmit.
  `JournalOrder::last_op_dispatched` is false (`journal.hpp:70`), and `TrackedOrder::maybe_sent` is set.
- **Replace (verified).** For a broker that replaces rather than amends (Alpaca), `OrderOp::replaces_ref`
  (`broker.hpp:206`) links the new order to the one it replaces.
- **Resolution (#56; verified).** `order_event.op_id` is the last op the app recorded for the order when the event was
  written: `TrackedOrder::last_op`, set by `send` for the order the op changes (`order_service.cpp:797-816`; a replace sets it
  on both orders) and passed to every journal write (`journal_local` `:1028`, `on_update` `:1199`, `on_execution` `:1362`).
  It names the change that was outstanding or last made, not the one the event answers. Tagging the answer would mean
  deciding, before the journal write, what `on_update` decides only while it applies the update (`amend_landed`,
  `undo_pending`), and the event must be written before anything it causes. Outside orders' events have none. A restart
  reads the last op, and a replace's link to the order it replaces (`journal.cpp:338-343`). Tests: "each event is written
  under the last op the app recorded for its order", "a replaced order writes its events under the replace, which is
  recorded under the replacement".
- **Client (IB; verified).** An IB order id names an order only for the client that placed it. Each op records the client
  it is sent as (`OrderOp::client_id`, from `IOrderRouter::client_id`, `broker.hpp:329`); `TrackedOrder::client_id` comes
  from the placing op, then from the broker's reports (`order_service.cpp:1195`). Two rules use it: `validate_order` refuses
  an amend or cancel of an order placed as another client (`order.client`, `:442`), since the change would reach the new
  client's order with that id; and `match` takes an order-id match only when both sides' clients agree (`:976`). The IB
  router's `c<client>:<id>` form protects only once a reconcile has updated the order. Tests: "each op records the API
  client it was sent as, and a change sent as another client is refused", "an order id reported for another client doesn't
  match an order the broker hasn't named by its permanent reference".

### 4.3 Cross-provider instrument identity (watch items and positions)

- **Facts (verified).** `instrument.id` is `INTEGER PRIMARY KEY` in each `market-<provider>.db` (`stores.cpp:23`), so the
  same ticker can have a different id in each file. `user2.db` is shared by all providers.
- **Watch items.** `watch_item` stores the symbol. `instrument_id` is not used as a key (orm observation 1). Rows load by
  `master->resolve(symbol)`.
- **Positions.** `Position::symbol` is the app's own form, which `InstrumentMaster::resolve` (`src/market/market.hpp:147`)
  maps to an instrument. A position with no instrument (cash, futures, bonds) is shown with the broker's values only
  (`broker.hpp:67-68`).
- **Rule.** Canonical identity is the symbol and kind. An `InstrumentId` is a local handle, re-resolved from the symbol at
  every boundary: restoring an order from the journal, hub payloads read after a store change, and live positions.

### 4.4 Restored orders and the order state

**(a) Restored orders take the current store's instrument. Fixed in `623df85` (merged).** The journal stores the
instrument id in `request_to_json` (`src/trading/journal.cpp:79`, `in["id"]`), and `request_from_json` (`:117`) read it
back unchanged. The id belongs to the store that wrote the journal, so after a provider switch or a rebuilt cache it can
name another instrument. The quote lookups key on that id (`OrderService::quote`, `order_service.cpp:371`, reads
`hub_.last(hub::SnapshotTopic{in.id})`), so a restored order could be checked against the wrong quote.

The fix re-resolves restored orders by code and kind against the current store: `OrderService::current_request`
(`order_service.cpp:1432`), fed by `Env::current_instrument` (set in `main.cpp:322`). `load_journal` (`:1419`) runs in the
constructor, before any environment exists, so `set_env` (`:164`) re-resolves the restored orders. A symbol the store doesn't
know keeps no id: its quote is absent, and an amend is refused with `order.instrument`. Tests: "a restored order takes the
instrument the current store knows, by code" and "a restored order the current store doesn't know keeps no instrument id and
can't be amended" (`tests/app/test_trading.cpp:1213` and `:1230`).

**(b) The order state and `order_current` can disagree. Fixed for readers.** The view takes the latest state-bearing
event (`src/store/stores.cpp:100-117`: `ORDER BY e.id DESC LIMIT 1`). The app's state is the fold of the events
(`fold_state`, `journal.hpp:44`). After `filled`, a late `working` status shows as `working` in the view and stays
`filled` in the app. `OrderJournal::current` (`journal.cpp:430`) replays the events, so the Orders dock reads the app's
state. No code queries the view. Test: "the journal reports an order's state as the app holds it, also after a late status"
(`tests/app/test_trading.cpp:1245`). The view itself is unchanged.

---

## 5. Duplicate state audit

Scope: every struct, container and cache that holds one of these facts, found by search across `src/`. The list is what the
search found; it is not a claim that no other copy exists.

Priority: **P1** = a copy can disagree and change a decision (order checks, netting); **P2** = a copy can show a stale
value; **P3** = a copy that is allowed but should be documented.

| # | Fact | Copies | Keep | Consolidation plan | Priority |
|---|---|---|---|---|---|
| D1 | Broker positions | The order service and the portfolio both read `hub_.last(PositionsTopic)`; neither keeps a copy. | hub `PositionsTopic` | the order service keeps a fingerprint (`holdings_key`) for the epoch check | **P1: done** |
| D2 | Executions | The portfolio's `Broker::executions` is removed; it reads `OrderService::executions_of` through `set_executions_source` (`src/portfolio/portfolio.hpp:123`). | `TrackedOrder::executions` | `IbAccount::execs_` (broker-internal) and the journal. Behaviour change: the Transactions tab now also shows this year's executions loaded from the journal at start, not only this session's. A restart reads every order of the current year and every unfinished one (decision A of `docs/trading-cleanup-plan.md`); until the journey findings' DEF-03 fix it then dropped finished orders older than 3 days, executions included. | **P2: done** |
| D3 | Account summaries | The portfolio's `Broker::summaries` is removed; `account_summary` reads `hub_.last(AccountSummaryTopic)` (`portfolio.cpp:203`). | hub `AccountSummaryTopic` | `IbAccount::summaries_` (broker-internal) | **P2: done** |
| D4 | Stock and option price | The portfolio's `MarkInputs` copy is removed; `inputs_of` reads `SnapshotTopic` when it makes a mark (`portfolio.cpp:345`). The snapshot subscription is the trigger. Options too (decision 0012): `QuoteService` takes an option's prices from its `OptionTickTopic` while held, and the order checks and the ticket read the same snapshot. | `QuoteService` → `SnapshotTopic` (commit `8aabce2`; options: decision 0012) | Greeks and model fields stay on `OptionTick` (not a copy of a price). `Feed::in` keeps only the delayed flag. | **P2: done** |
| D5 | Instrument metadata | The portfolio no longer keeps its own instrument map (`resolve` asks the master each time). **Kept on purpose:** `HistoryService::instruments_` (`history.hpp:193`). It is also the set of instruments with an open series, and `on_live_bar` reads it on the hot path under the history lock. Replacing it needs a membership set and master lookups outside that lock. | `InstrumentMaster` | `HistoryService::instruments_` (open-series membership); the ticket and chain snapshots | **P3: partly done** |
| D6 | Order request | `OrderOp::request` (`broker.hpp:200`); `TrackedOrder::request` (`order_service.hpp:81`); `payload_json` (`journal.cpp:173`); `JournalOrder::request` (`journal.hpp:56`) | `payload_json` and `TrackedOrder::request` (what was sent). `payload_hash` is the SHA-256 of `{kind, request, broker_order_id}` as confirmed (a place's request has no `order_ref` yet), checked again at submit (`order_service.cpp:641`, `:678`; `journal.cpp:155-161`): it pins what the user confirmed, not the stored `payload_json`, which adds the new `order_ref` and `replaces_ref` (DOC-03) | no change beyond §4.4(a). | **P3** |
| D7 | Order state | `OrderJournal::current` replays the events (`load(0, ref)`), so it matches the app. `on_execution`'s fill transition goes through `fold_state`, and the state it reaches is journaled as a `local` event (`OrderService::journal_local`), so an order filled by its executions alone replays as filled (`USER_JOURNEYS_FINDINGS.md` DEF-02). Local transitions (`set_state`, dispatch, timeouts) still assign state directly, and each one is journaled, so the replay covers them. | `TrackedOrder` (in memory); the journal's events | `order_current` (last status; no code reads it) | **P1: partly done** |
| D8 | Limits and switches | `OrderService::limits_` and `enabled_`; `Setting` rows (`order_service.cpp:148-157`, `:175-190`, `:277`, `:284`) | `Setting` (persisted) and the service (in memory) | not a duplicate: the setting is the stored form, read once at start-up and written on change. | none |
| D9 | Latest quote per instrument | consumers read `SnapshotTopic` through `hub_.last` (done with D4). | `QuoteService` aggregate, published on the hub | hub last-value cache (generic) | **P2: done** |
| D10 | Broker contract | `BrokerContractCache` (`registry.hpp:136`); `IbContracts::pending_` (`ib_contracts.hpp:76`) | the store row | not a duplicate: no in-memory map of contracts was found; `pending_` holds in-flight lookups only. | none |
| D11 | Executions (history copy) | `TradeHistoryService::rows_` (`FillRow` copies of the journal's execution and commission rows, every year), and the fills and trades derived from them (`src/trades/trade_history.hpp`) | the journal's `order_event` rows | allowed: a read-only copy for statistics, rebuilt from the journal (by watermark, or all of it on Refresh), never written back. `TrackedOrder::executions` stays the one copy the order path and the Transactions tab use (D2). | **P3** |
| D12 | Trades (chart copy, 0016 C3) | each `ChartView::trades_` (a `chart::TradeOverlay`: one account's trades on the chart's underlying, with their figures and card text) | `TradeHistoryService::trades()` and `fills()` (D11), and for an open trade the Portfolio panel's row | allowed: a display copy, rebuilt from the service on its `changed()` and from the portfolio on its row changes (1 s throttle, only while an open trade is shown); nothing computes its figures again but the average of what is still open, and nothing reads it back. | **P3** |

**Status at `7c90276`:**
- **P1:** D1 done. D7 partly: the journal replays for `current()` and the fill transition uses `fold_state`; local transitions still assign directly, and are journaled.
- **P2:** D2, D3, D4 and D9 done.
- **P3:** D5 partly (the portfolio is done; history's map is kept, see the row). D6 unchanged.
- **Done differently (#56):** §4.2: `op_id` is the last op recorded for the order when the event was written, not the event that answers a pending change (the reason is in §4.2).
- **Not done:** §2.1 enforcement items 1 and 2 (one `apply` function, and every `TrackedOrder` field derived or listed as runtime-only).

Each step is a separate change, and each one updates this file and `orm.json` in the same change.
