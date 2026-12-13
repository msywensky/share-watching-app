# Runtime model

What the program holds in memory, who owns it, which thread writes it, and how each object relates to the SQLite
stores. This file is the companion to [`docs/data-model/orm.json`](data-model/orm.json), which defines what is stored.
Entity names used here are the `orm.json` names. The tables and fact types are not repeated here.

**Status:** audit of `main` at `7c90276`, 2026-12-12. The schema migrations in `src/store/stores.cpp` are unchanged since
`8bca147` (no diff). Line numbers refer to `43f12e1` (refreshed 2026-12-13 with the stock order entry fixes, PRs #51 to #54;
`docs/USER_JOURNEYS_FINDINGS.md` DOC-06).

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
| `TrackedOrder` (the in-memory order state) | `src/trading/order_service.hpp:77`; held in `orders_` at `:294` | `Order` (the `order_current` view) | derived | The view is not the state the app uses (§4.4(b)). No code queries it; the journal replays `order_op` and `order_event` instead. |
| `OrderOp` | `src/market/broker.hpp:189` | `OrderOp` | yes, `order_op` | `deadline` (`src/market/broker.hpp:202`) and `still_valid` (`:206`) are runtime only. `request` is stored in `payload_json`. |
| `OrderUpdate` | `src/market/broker.hpp:138` | `OrderEvent` (`source` = status) | yes | `app_owned`, `refused`, `change_refused`, `warning_only` are not columns. `app_owned = false` is written to `raw_json.outside` (`src/trading/journal.cpp:209`) on status and local events only: an outside order's execution and commission rows (`append_execution`) carry no marker, and are known by the `ext:` prefix of their `order_ref` (DOC-04). |
| `Execution` | `src/market/broker.hpp:97` | `OrderEvent` subtype `Execution` (`source` = execution) | yes | `received` is runtime only (not bound by `append_execution`). `side` and `symbol` go to `raw_json`. |
| (no struct) `OrderEvent` | none | `OrderEvent` | yes | The events are `OrderUpdate` (status) and `Execution` (fills). Commissions are a separate event row (`source` = commission). |
| `JournalOrder` | `src/trading/journal.hpp:52` | none | no | Built by `OrderJournal::load` (`src/trading/journal.cpp:284`) from `order_op` and `order_event`. Transient. |
| `Position` / `PositionList` | `src/market/broker.hpp:63`, `:85` | none | no | Ephemeral: a broker's list, not stored. |
| `AccountSummary` | `src/market/broker.hpp:254` | none | no | Ephemeral. |
| (no struct) quote tick | none | none | no | The nearest types are `hub::QuoteEvent` (`src/hub/hub.hpp:57`, one update) and `hub::QuoteSnapshot` (`:95`, aggregated). The stored form is `Bar`, written through `HistoryService`. |
| `MarketQuote` | `src/market/broker.hpp:233` | none | no | A copy made for order checks (§3). |
| `OptionTick` | `src/hub/hub.hpp:123` | none | no | Option market data. Open interest is stored separately (`option_oi`). |
| (no struct) guardrail state | none | `Setting` rows | limits and switches: yes; check results: no | The nearest types are `OrderService::Limits` (`src/trading/order_service.hpp:118`), the per-account switches `enabled_` (`:310`), and the `Issue` results of `validate()`. Persisted as `Setting` keys `trading_max_contracts`, `trading_max_shares`, `trading_max_notional`, `trading_market_quote_max_age_s`, `trading_enabled` and `trading_accounts_seen`: read at start-up (`src/trading/order_service.cpp:147-156`), written by `set_limits` (`:174-189`), `set_account_enabled` (`:270`) and `remember_account` (`:292`). The live sign-off is in `trading.ini`, outside SQLite (`orm.json` observation 7). |

### 1.1 Canonical primary keys

| In-memory object | Canonical key | Other identifiers | Rule |
|---|---|---|---|
| `Instrument` | `symbol` (`Instrument::code`), unique per store file and case-insensitive (`COLLATE NOCASE`, `src/store/stores.cpp:23`), with `kind` stored alongside | `InstrumentId` (`src/base/types.hpp:20`, a `qint64`, local to one store file) | Rule: persist and compare by the symbol and kind. An `InstrumentId` is a handle valid only in the store that issued it. It must not be stored across stores or sent to another process. §4.3 and §4.4 show where the journal breaks this. |
| `BrokerContract` | `(broker, symbol)` as the cache key | the broker's `ref` (IB `conId`, Alpaca asset id) | `ref` is only meaningful for its own broker. Never compare `ref` across brokers. |
| `TrackedOrder` | `order_ref`: the app's UUID, stable across amends (`src/market/broker.hpp:173`) | `broker_order_id`, `perm_ref`; `"ext:<broker>:<id>"` for orders from outside the app (`order_service.hpp:78`) | A replace that creates a new broker order gets a new `order_ref`, linked through `replaces` / `replaced_by` (`order_service.hpp:101`). The link is set when the replacement is sent (`order_service.cpp:787`) and when the broker reports it (`:1263`). |
| `OrderOp` | `op_id`: UUID, committed to `order_op` before dispatch | `order_ref` + `kind` (place / amend / cancel) | `order_event.op_id` is never written (§4.2). |
| `OrderEvent` | `order_event.id` (rowid) | executions: `(source, exec_id)`, unique by `UNIQUE (source, exec_id)` (`src/store/stores.cpp:78`) | Rule: a status event has no natural key; dedupe only where a unique key exists. |
| `Execution` | `(source = 'execution', exec_id)` | `order_ref` | Broker exec ids are unique per broker. |
| `Position` | `(broker, account, symbol)` | `symbol` is the app's own form: a ticker or compact OCC (`src/market/broker.hpp:65-67`) | Non-stock positions have no instrument; `symbol` is shown only. |
| `AccountSummary` | `(broker, account)` | `AccountSummaryTopic::key()` (`src/market/broker.hpp:269`) | Matches the hub key. |
| `MarketQuote`, `QuoteSnapshot`, `QuoteEvent` | `InstrumentId` (same caveat as `Instrument`) | `code` | Hub topics are keyed by `InstrumentId`. |
| `OptionTick` | `InstrumentId` of the option | OCC `code` | Same caveat. |
| `Setting` | `key` | none | `Setting` is the only persisted home for limits and switches. |

---

## 2. Single source of truth and ownership matrix

| Runtime entity | Owning container | Sole writer thread | Read pattern | Other copies (§5) |
|---|---|---|---|---|
| Order state (`TrackedOrder`) | `OrderService::orders_`, `std::deque` (`order_service.hpp:294`) | GUI thread. Only `OrderService` members mutate it: the apply paths `set_state` (`order_service.cpp:989`), `on_update` (`:1151`) and `on_execution` (`:1295`), called from hub subscriptions (`order_service.cpp:219-229`); and `send` (`:733`), its dispatch callback (`:831`), `ack_timeout` (`:1027`), `restore_pending` (`:1065`), `undo_pending` (`:1104`), `on_warning` (`:1126`), the reconcile callback (`:1367`), `mark_resolved` (`:1393`), `set_env` (`:164`, re-resolving instruments) and `add_order` (`:921`) from `load_journal` (`:1419`) and `restore` (`:1434`) (DOC-08). | `const` access only: `orders()` returns `const std::deque<TrackedOrder>&`; `order(ref)` returns `const TrackedOrder*` (`:915`). | `order_current` view (persisted, derived; no code reads it); `JournalOrder` (start-up and replay only). |
| Order journal rows | `user2.db`, through `StoreWriter` | `StoreWriter` thread (`src/store/stores.hpp:43-68`). The GUI thread waits on synchronous commits (`record_op`, `journal.cpp:177`) and on `flush()` before each read (`load`, `current`, `op_count`; DOC-07). | SQL reads on the GUI thread under the store mutex (`OrderJournal::load`, `journal.cpp:285-286`; `OrderJournal::current`, `:411`). | none |
| Order fingerprints and pending signals (journey findings batch 2) | `OrderService::order_keys_` (`QHash` of order ref to the bytes of `order_key`: every field validation, the cancel rule and the netting read) and `executions_pending_`; `OrdersPanel::counts_pending_` | GUI thread: `OrderService::changed` and `load_journal` write the fingerprints; `schedule_executions_changed` and `OrdersPanel::schedule_counts` set and clear the flags | `changed` compares the fingerprint before it bumps the epoch, so a message, a check's sources or an unchanged echo no longer refuses an op at the router (DEF-05). The flags merge a burst into one `executions_changed` or one tab recount per event-loop turn (PERF-03, PERF-05) | none: derived from `orders_`, rebuilt at each change; runtime only, reset on restart |
| In-flight `OrderOp` | `Draft` → `Confirmation` → `OrderOp` value (`order_service.hpp:48`, `:56`) | GUI thread builds it. IB: the router's feed thread receives a copy in a `client_.post` closure (`ib_orders.cpp:386`). Alpaca: the order lane holds the copy and runs the check on the GUI thread (`alpaca_trading.cpp:195-216`, `:952-958`); the demo checks it inside `dispatch` (`demo_broker.cpp:136-145`). | value copy, plus the epoch atomic `epoch_` (`order_service.hpp:269`), bumped by every change validation reads: orders, holdings, an account's switch, the live sign-off and, since DEF-10, a changed trading limit (`OrderService::set_limits`) | `OrderOp::request` copy; `TrackedOrder::request` (`:81`); `payload_json` |
| Broker positions | IB: `IbAccount::positions_` (`src/ib/ib_account.hpp:119`); demo: `DemoBroker::holdings_` (`src/demo/demo_broker.hpp`) | Broker callback thread (IB: the feed thread) | hub `PositionsTopic`, read with `hub_.last` (`order_service.cpp:317`, `portfolio.cpp:142`): the one copy | none. `OrderService::Broker` keeps only a fingerprint of the holdings (`holdings_key`), for the epoch check. |
| Account summaries | IB: `IbAccount::summaries_` (`src/ib/ib_account.hpp:120`) | feed thread | hub `AccountSummaryTopic`, read with `hub_.last` (`portfolio.cpp:203`) | none: the portfolio reads the hub. |
| Executions (broker view) | IB: `IbAccount::execs_` (`src/ib/ib_account.hpp:124`), which merges corrections and commissions before it publishes | feed thread | hub `ExecutionsTopic`, consumed by `OrderService` | `TrackedOrder::executions` (the one copy the app holds, read by the portfolio through `executions_of`, `order_service.cpp:1489`); `order_event` rows (stored). |
| Last value of any topic | `DataHub` last-value cache, read by `DataHub::last` (`src/hub/hub.hpp:354`) and `last_any` (`src/hub/hub.cpp:136`), under `DataHub::m_` (`hub.hpp:386`) | whichever thread publishes | `hub_.last(topic)` | none |
| Stock and option price state | `history::QuoteService` (`src/history/history.hpp:231`); an option's price fields come from its `OptionTickTopic` while held (decision 0012) | GUI thread (its subscriptions deliver on its own context) | hub `SnapshotTopic`, read with `hub_.last` (`order_service.cpp:376`, `portfolio.cpp:348`) | none: the portfolio reads the snapshot when it makes a mark (`inputs_of`), and the order checks read it too. Greeks stay on `OptionTick`. |
| Instrument metadata | `InstrumentMaster` (`src/market/market.hpp:139`, `resolve` at `:147`), backed by the market store | GUI thread (`resolve`); `StoreWriter` (inserts) | by-value copies | `HistoryService::instruments_` (`history.hpp:193`, kept on purpose: see D5); `OptionChainService::underlying_` (`src/options/options.hpp:154`); `OrderTicket::in_` (`src/ui/order_ticket.hpp:139`); watchlist `Row::in` (`src/ui/panels.hpp:59`). The portfolio keeps none (it asks the master). |
| Limits and account switches | `OrderService::limits_` (`order_service.hpp:305`) and `enabled_` (`:310`) | GUI thread (`set_limits`, `order_service.cpp:174`; `set_account_enabled`, `:270`) | getters | `Setting` rows (persisted) |
| Contract cache | `market::BrokerContractCache` (`src/market/registry.hpp:136`), backed by `broker_contract` | GUI thread for `get`; `StoreWriter` for `put` (`UserStore::put_broker_contracts`) | `get()` | `IbContracts::pending_` (`src/ib/ib_contracts.hpp:76`), in-flight only |
| Alpaca account and positions (A1) | `trading::AlpacaAccount` (`src/alpaca/alpaca_trading.hpp`): `info_` and `positions_` (`std::optional`; `positions_` is set only by a complete read of both endpoints), `number_` (the last successful account number, kept across failed reads), and the 30 s `refresh_` timer (running only while trading is on for the account) | GUI thread: the REST scheduler's completions (`AlpacaAccount::reload`), `set_trading_enabled` from `main.cpp` | `info()`, `complete_positions()`, `held()` | hub `PositionsTopic{alpaca}` and `AccountSummaryTopic{alpaca, account}`, published from the same copy. Nothing persists them: a restart starts with no complete list. |
| Alpaca account list and paper flags (A1) | `AlpacaLiveProvider::accounts_` (`src/alpaca/alpaca_providers.hpp`, guarded by `m_`) | GUI thread: `AlpacaLiveProvider::set_accounts`, called from the account's completion | hub `BrokerStatusTopic{alpaca}.accounts`, which `OrderService::paper_of` reads | none. The live provider is the topic's only publisher, so its status and the account list can't overwrite each other. |
| Alpaca order lane (A0) | `trading::AlpacaOrderLane::queue_` and `tokens_` (`src/alpaca/alpaca_trading.hpp`) | GUI thread: `send` and `pump`; the transport's answers return there (`QNetworkReply::finished`) | none outside the lane | none. Each queued request is answered once, including when the lane is destroyed. |
| Alpaca contract lookups (A2) | `trading::AlpacaOrderRouter::merger_` (`base::InflightMerger`, lock-guarded) and `cache_` (`market::BrokerContractCache` over the user store) | GUI thread: `resolve`; the REST answers return there. `cache_->put` goes through the user store's writer | none outside the router | `broker_contract` (alpaca, symbol): raw facts only, a day's freshness. A 404 or a failed request is never stored. A destroyed router answers its waiters with a refusal and stores nothing. |
| Trade-updates connection (A0) | `trading::AlpacaTradeStream`: `ws_`, `reconnect_timer_` and `reconnect_` (feed thread); `running_` (GUI thread) | feed thread (`FeedThread` `alpaca-trade-updates`) | frames go to the owner's `Callbacks::frame` on the feed thread | none yet. The router (A3) marshals the frames to the GUI thread before it reads them. |
| Alpaca order router state (A3) | `trading::AlpacaOrderRouter::generation_` (connection generation, `quint64`), `listening_`, `last_reconcile_`, `seen_execs_` (`QSet<QString>` of execution ids), `filled_hw_` (`QHash` of highest cumulative fill per order id), `refused_` and `reconciling_` (the write gate's two waiting states: Alpaca refused the connection, or a reconcile is still being read), `alive_` (liveness token) | GUI thread: `dispatch`, the lane's `check`/`written` callbacks, `on_frame`, `on_stream_state`, `reconcile`, `publish_*`. The stream's frame and state callbacks run on the feed thread and are marshalled to the GUI thread with `QMetaObject::invokeMethod` (queued) before they touch the router | `OrdersTopic` and `ExecutionsTopic` on the hub, from the GUI thread only. The order service applies them through its one apply rule | Read by the order service's ops (generation check). `seen_execs_` and `filled_hw_` are in memory only: a restart forgets them, and a fill is then published again from reconcile unless its record has a cumulative quantity (plan, Still open 3). Reply callbacks hold a weak reference to `alive_` and return once the router is gone. One reconcile's fills wait in its pass (`reconcile_reads`, a shared `Pass`) until both order reads have answered, and take the app's order ref from those records (journey findings DEF-07); the pass ends with the reconcile. |

### 2.1 Order state is derived only from OrderOp and OrderEvent

**Rule:** the in-memory order state is a function of the journal's `order_op` and `order_event` rows, and nothing else
changes it. The state after a restart must equal the state the running app had.

**Status: partly true.**
- **Verified:** only `OrderService` mutates `TrackedOrder`. UI code gets `const` access (see the table above). No UI
  file writes an order. Broker adapters only publish `OrderUpdate` and `Execution` on the hub (`ib_orders.cpp:636`,
  `demo_broker.cpp:231` and `:393`, and Alpaca's `publish_update` and `publish_execution`, `alpaca_trading.cpp:889`, `:891`)
  and never touch `TrackedOrder`.
- **Verified:** the rule for how a state moves is `fold_state` (`src/trading/journal.hpp:44`, defined at
  `src/trading/journal.cpp:43`). `OrderJournal::load` calls it, and so does the live path in `on_execution`
  (`order_service.cpp:1352`) and in `on_update` (`:1189`). The live path also sets states directly in `set_state`.
- **Not true:** `TrackedOrder` holds fields that no event carries: `pending_amend`, `amend_waiting`, `pending_cancel`,
  `before_change`, `net_floor`, `maybe_sent`, `resolved`, `status_filled`, `checked`, `replaces`, `replaced_by`
  (`order_service.hpp:77-113`). Some are transient and reset on restart; some are not reconstructed from the journal.
- **Resolved for readers:** `OrderJournal::current` replays the events with `fold_state` (`journal.cpp:411`), so the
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
| **GUI thread** (Qt main) | `OrderService`, `OrderJournal` (caller), `QuoteService`, `BrokerPortfolioService`, all panels and dialogs. `IbOrderRouter` answers return here by `Qt::QueuedConnection` (`ib_orders.cpp:374`). | none needed: one thread owns these objects | Never wait on another thread longer than one commit. The blocking calls on this thread (DOC-07): `OrderJournal::record_op` waits on the writer (`journal.cpp:177`), and `load`, `current` and `op_count` flush it first (`flush()` is `StoreWriter::run`; `journal.cpp:285`, `:411`, `:424`). `load` runs at start-up, on "Show earlier orders" and when a broker reports an app order that isn't in memory (`OrderService::restore`). |
| **Feed thread** (`market::FeedThread`, `src/market/live_alloc.cpp:233-250`; one per provider, e.g. `IbClient::feed_`, `src/ib/ib_client.hpp:73`) | The IB connection (`ibproto::Connection`), `IbAccount` callbacks, `IbOrderRouter` write closures (`client_.post`, `ib_orders.cpp:386`), the `still_valid` check for IB (`transmit_check`, `order_service.cpp:708`; Alpaca and the demo run it on the GUI thread), and the Alpaca trade-updates connection (`AlpacaTradeStream`, A0; the frames are handed to the owner on this thread and marshalled from there). | `std::atomic`: `IbOrderRouter::read_only_`, `link_down_` (`ib_orders.hpp:91`); `IbClient::state_`, `running_` (`ib_client.hpp:87-88`); `OrderService::epoch_` (`order_service.hpp:269`). `std::mutex m_` per class: `IbClient` (`ib_client.hpp:94`), `IbAccount` (`ib_account.hpp:114`), `IbOrderRouter` (`ib_orders.hpp:93`). | Rule: a feed thread never reads `OrderService` or `TrackedOrder`. It reads copies and atomics only. `transmit_check` captures a copy of the quote and the epoch (`order_service.cpp:708-731`). |
| **Store writer** (`StoreWriter::loop`, `src/store/stores.cpp:160-176`) | every SQL write for one store file | `std::mutex q_m_` + `std::condition_variable cv_` (queue, `stores.hpp:63-64`); `std::recursive_mutex& db_m_` (the connection lock, shared with readers, `stores.hpp:62`) | The writer swaps the queue under `q_m_`, releases it, then takes `db_m_` to run the batch. |
| **Readers of a store** | GUI thread: the journal and the stores | `UserStore::m_` (`stores.hpp:283`), the same recursive mutex the writer takes as `db_m_` | Rule: call `flush()` or `run()` before taking the store lock, never inside it. `OrderJournal::load` and `current` do this (`journal.cpp:285-286`, `:411`). |
| **Hub** (`DataHub`) | subscriptions and the last-value cache | `std::mutex m_` (`hub.hpp:386`); per-subscription `s->m` (`hub.hpp:282`) | The ordered path appends under `s->m`, releases it, then queues the drain with `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` (`hub.cpp`, `DataHub::deliver`, about lines 158-190). No subscriber callback runs under `m_`. |
| **Worker pool** (`QtConcurrent::run`) | history fetch (`history.cpp:289`), demo loads (`demo.cpp:229`), parsing | `HistoryService::m_` (`history.hpp:172`); `DemoMarket::mu_` (`demo.hpp:124`, recursive) | Results come back to the GUI thread through queued calls. |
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

- **Current behaviour (verified).** `OrderUpdate::app_owned = false` (`broker.hpp:147`) produces a `TrackedOrder` whose
  `order_ref` is `"ext:<broker>:<id>"` (`order_service.hpp:78`). It lives in memory only. `append_update` still writes the
  event with `raw_json.outside = true` (`journal.cpp:209`). On load, `OrderJournal::load` reads events only for orders that
  have an `order_op` row (`journal.cpp:328-332`, `:349`), so those events are never read back. They are absent from `order_current`.
- **Restart (verified).** `reconcile()` (`broker.hpp:325`, on `market::IOrderRouter`) asks the broker again, so outside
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
- **Risk control (closed):** `available_to_close` (`order_service.cpp:349-360`) subtracts every working, pending and Unknown
  closing order, outside orders included: a sell working in TWS holds back the shares it may sell. Test: "covered closes
  count working, pending and Unknown closes and skip the size limits", section "a working close entered outside the app
  counts too" (`tests/app/test_trading.cpp:118`; DOC-10).

### 4.2 Amend and cancel attribution (`order_event.op_id` is never written)

- **Current behaviour (verified).** `record_op` commits the `OrderOp` with its `op_id` before dispatch
  (`journal.cpp:166-193`). `mark_dispatched` records the transmit (`journal.cpp:195`). Until the broker answers, the change is
  carried in memory: `pending_amend` (`order_service.hpp:96`), `pending_cancel`, `amend_waiting`, with an ack timer
  (`arm_ack_timer` at `order_service.cpp:1011`, `ack_timeout` at `:1027`). `before_change` holds the state to return to.
- **Why the broker cannot supply `op_id`.** Broker answers identify an order by `broker_order_id` or `perm_ref`, not by
  our `op_id`. A refusal does name which change it refers to: `OrderUpdate::refused` is `Cancel` or `Unspecified`
  (`broker.hpp:159`).
- **Rule.** Match an answer to its change by `(order_ref, kind)`, using `refused` where the broker gives it. `op_id` is the
  journal's key for the op, not a value the broker returns.
- **Restart (verified).** An `order_op` row with `dispatched_at` NULL means the process may have died around the transmit.
  `JournalOrder::last_op_dispatched` is false (`journal.hpp:66`), and `TrackedOrder::maybe_sent` is set.
- **Replace (verified).** For a broker that replaces rather than amends (Alpaca), `OrderOp::replaces_ref`
  (`broker.hpp:199`) links the new order to the one it replaces.
- **Resolution.** Write `op_id` only in `append_update`, for an event that answers one specific pending change. The
  caller that knows the pending change is `OrderService::undo_pending` (`order_service.cpp:1104`), reached from the ack path.
  Until then the column stays NULL and observation 4 stays open.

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
name another instrument. The quote lookups key on that id (`OrderService::quote`, `order_service.cpp:370`, reads
`hub_.last(hub::SnapshotTopic{in.id})`), so a restored order could be checked against the wrong quote.

The fix re-resolves restored orders by code and kind against the current store: `OrderService::current_request`
(`order_service.cpp:1408`), fed by `Env::current_instrument` (set in `main.cpp:322`). `load_journal` (`:1419`) runs in the
constructor, before any environment exists, so `set_env` (`:164`) re-resolves the restored orders. A symbol the store doesn't
know keeps no id: its quote is absent, and an amend is refused with `order.instrument`. Tests: "a restored order takes the
instrument the current store knows, by code" and "a restored order the current store doesn't know keeps no instrument id and
can't be amended" (`tests/app/test_trading.cpp:1213` and `:1230`).

**(b) The order state and `order_current` can disagree. Fixed for readers.** The view takes the latest state-bearing
event (`src/store/stores.cpp:100-111`: `ORDER BY e.id DESC LIMIT 1`). The app's state is the fold of the events
(`fold_state`, `journal.hpp:44`). After `filled`, a late `working` status shows as `working` in the view and stays
`filled` in the app. `OrderJournal::current` (`journal.cpp:411`) replays the events, so the Orders dock reads the app's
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
| D6 | Order request | `OrderOp::request` (`broker.hpp:193`); `TrackedOrder::request` (`order_service.hpp:81`); `payload_json` (`journal.cpp:173`); `JournalOrder::request` (`journal.hpp:56`) | `payload_json` and `TrackedOrder::request` (what was sent). `payload_hash` is the SHA-256 of `{kind, request, broker_order_id}` as confirmed (a place's request has no `order_ref` yet), checked again at submit (`order_service.cpp:629`, `:666`; `journal.cpp:155-161`): it pins what the user confirmed, not the stored `payload_json`, which adds the new `order_ref` and `replaces_ref` (DOC-03) | no change beyond §4.4(a). | **P3** |
| D7 | Order state | `OrderJournal::current` replays the events (`load(0, ref)`), so it matches the app. `on_execution`'s fill transition goes through `fold_state`, and the state it reaches is journaled as a `local` event (`OrderService::journal_local`), so an order filled by its executions alone replays as filled (`USER_JOURNEYS_FINDINGS.md` DEF-02). Local transitions (`set_state`, dispatch, timeouts) still assign state directly, and each one is journaled, so the replay covers them. | `TrackedOrder` (in memory); the journal's events | `order_current` (last status; no code reads it) | **P1: partly done** |
| D8 | Limits and switches | `OrderService::limits_` and `enabled_`; `Setting` rows (`order_service.cpp:147-156`, `:174-189`, `:276`, `:283`) | `Setting` (persisted) and the service (in memory) | not a duplicate: the setting is the stored form, read once at start-up and written on change. | none |
| D9 | Latest quote per instrument | consumers read `SnapshotTopic` through `hub_.last` (done with D4). | `QuoteService` aggregate, published on the hub | hub last-value cache (generic) | **P2: done** |
| D10 | Broker contract | `BrokerContractCache` (`registry.hpp:136`); `IbContracts::pending_` (`ib_contracts.hpp:76`) | the store row | not a duplicate: no in-memory map of contracts was found; `pending_` holds in-flight lookups only. | none |

**Status at `7c90276`:**
- **P1:** D1 done. D7 partly: the journal replays for `current()` and the fill transition uses `fold_state`; local transitions still assign directly, and are journaled.
- **P2:** D2, D3, D4 and D9 done.
- **P3:** D5 partly (the portfolio is done; history's map is kept, see the row). D6 unchanged.
- **Not done:** §4.2, writing `op_id` on the event that answers a pending amend or cancel. It needs the answering event to carry the op id, and no change here adds that.
- **Not done:** §2.1 enforcement items 1 and 2 (one `apply` function, and every `TrackedOrder` field derived or listed as runtime-only).

Each step is a separate change, and each one updates this file and `orm.json` in the same change.
