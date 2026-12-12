# Runtime model

What the program holds in memory, who owns it, which thread writes it, and how each object relates to the SQLite
stores. This file is the companion to [`docs/data-model/orm.json`](data-model/orm.json), which defines what is stored.
Entity names used here are the `orm.json` names. The tables and fact types are not repeated here.

**Status:** audit of `origin/main` at `b12624c`, 2026-12-11. Schema unchanged since `8bca147` (checked with `git diff`).
Line numbers refer to that commit.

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
| `Instrument` | `src/base/types.hpp:52` | `Instrument` (`Option` subtype when `kind = option`) | yes, in `market-<provider>.db` | `id` is local to that file (see §1.2 and §4.4). `code` is the symbol. |
| `BrokerContract` | `src/market/broker.hpp:42` | `BrokerContract` | yes, `user2.db` | Written through `market::BrokerContractCache` (`src/market/registry.hpp:136`). `ladder`, `standard`, `multiplier` and `message` have no column (Open: how they are restored; check `IbContracts::to_row`, `src/ib/ib_contracts.cpp:41`). |
| `TrackedOrder` (the in-memory "Order") | `src/trading/order_service.hpp:74`; held in `orders_` at `:259` | `Order` (the `order_current` view) | derived | The view is not the same state rule as memory (§4.4). |
| `OrderOp` | `src/market/broker.hpp:185` | `OrderOp` | yes, `order_op` | `deadline` and `still_valid` are runtime only. `request` is stored in `payload_json`. |
| `OrderUpdate` | `src/market/broker.hpp:135` | `OrderEvent` (`source` = status) | yes | `app_owned`, `refused`, `change_refused`, `warning_only` are not columns. `app_owned = false` is written to `raw_json.outside` (`src/trading/journal.cpp:209`). |
| `Execution` | `src/market/broker.hpp:94` | `OrderEvent` subtype `Execution` (`source` = execution) | yes | `received` is runtime only (not bound by `append_execution`). `side` and `symbol` go to `raw_json`. |
| (no struct) `OrderEvent` | none | `OrderEvent` | yes | The events are `OrderUpdate` (status) and `Execution` (fills). Commissions are a separate event row. |
| `JournalOrder` | `src/trading/journal.hpp:52` | none | no | Built at start-up by `OrderJournal::load` from `order_op` and `order_event`. Transient. |
| `Position` / `PositionList` | `src/market/broker.hpp:63`, `:82` | none | no | Ephemeral: a broker's list, not stored. |
| `AccountSummary` | `src/market/broker.hpp:250` | none | no | Ephemeral. |
| (no struct) `QuoteTick` | none | none | no | Nearest: `hub::QuoteEvent` (`src/hub/hub.hpp:57`, one update) and `hub::QuoteSnapshot` (`:95`, aggregated). Stored form: `Bar` via `HistoryService`. |
| `MarketQuote` | `src/market/broker.hpp:229` | none | no | A copy made for order checks (§3). |
| `OptionTick` | `src/hub/hub.hpp:123` | none | no | Option market data. Open interest is stored separately (`option_oi`). |
| (no struct) `GuardrailState` | none | `Setting` rows | limits: yes; checks: no | Nearest: `OrderService::Limits` (`src/trading/order_service.hpp:111`), per-account switches (`enabled_`, `:272`), and the `Issue` results of `validate()`. Persisted as `Setting` keys `trading_max_contracts`, `trading_max_shares`, `trading_max_notional`, `trading_market_quote_max_age_s`, `trading_enabled`, `trading_accounts_seen` (`src/trading/order_service.cpp:91-98`, `:109-114`). The live sign-off is in `trading.ini`, outside SQLite (`orm.json` observation 7). |

The brief names `OrderEvent`, `Order`, `QuoteTick` and `GuardrailState` as structs. None of these exists under that name.
The table gives the nearest real type for each.

### 1.1 Canonical primary keys

| In-memory object | Canonical key | Other identifiers | Rule |
|---|---|---|---|
| `Instrument` | `(kind, code)`, where `code` is the ticker or, for an option, the OCC symbol. Compared case-insensitively (`COLLATE NOCASE`). | `InstrumentId` (local to one store file) | Rule: persist and compare by `(kind, code)`. An `InstrumentId` is a handle valid only in the store that issued it. It must not be stored across stores or sent to another process. §4.4 shows the journal breaks this. |
| `BrokerContract` | `(broker, symbol)` as the cache key | the broker's `ref` (IB `conId`, Alpaca asset id) | `ref` is only meaningful for its own broker. Never compare `ref` across brokers. |
| `TrackedOrder` ("Order") | `order_ref`: the app's UUID, stable across amends (`src/market/broker.hpp:169`) | `broker_order_id`, `perm_ref`; `"ext:<broker>:<id>"` for orders from outside the app (`order_service.hpp:75`) | A replace that creates a new broker order gets a new `order_ref`, linked through `replaces` / `replaced_by` (`order_service.hpp:98`, set at `order_service.cpp:1137`). |
| `OrderOp` | `op_id`: UUID, committed to `order_op` before dispatch | `order_ref` + `kind` (place / amend / cancel) | `order_event.op_id` is never written (§4.2). |
| `OrderEvent` | `order_event.id` (rowid) | executions: `(source, exec_id)`, unique by `UNIQUE (source, exec_id)` (`src/store/stores.cpp:78`) | Rule: a status event has no natural key; dedupe only where a unique key exists. |
| `Execution` | `(source = 'execution', exec_id)` | `order_ref` | Broker exec ids are unique per broker. |
| `Position` | `(broker, account, symbol)` | `symbol` is the app's own form: a ticker or compact OCC (`src/market/broker.hpp:65-67`) | Non-stock positions have no instrument; `symbol` is shown only. |
| `AccountSummary` | `(broker, account)` | `AccountSummaryTopic::key()` (`src/market/broker.hpp:265`) | Matches the hub key. |
| `MarketQuote`, `QuoteSnapshot`, `QuoteEvent` | `InstrumentId` (same caveat as `Instrument`) | `code` | Hub topics are keyed by `InstrumentId`. |
| `OptionTick` | `InstrumentId` of the option | OCC `code` | Same caveat. |
| `Setting` | `key` | none | `Setting` is the only persisted home for limits and switches. |

---

## 2. Single source of truth and ownership matrix

| Runtime entity | Owning container | Sole writer thread | Read pattern | Other copies (§5) |
|---|---|---|---|---|
| Order state (`TrackedOrder`) | `OrderService::orders_`, `std::deque` (`order_service.hpp:259`) | GUI thread. Only `OrderService` methods mutate it (`set_state` `order_service.cpp:877`, `on_update` `:1028`, `on_execution` `:1163`), called from hub subscriptions (`:142-150`). | `const` access only: `orders()` returns `const std::deque&`; `order(ref)` returns `const TrackedOrder*` (`order_service.hpp`). | `order_current` view (persisted, derived); `JournalOrder` (start-up only). |
| Order journal rows | `user2.db`, through `StoreWriter` | `StoreWriter` thread (`src/store/stores.hpp:43-68`). The GUI thread waits on synchronous commits (`record_op`, `journal.cpp:177`). | SQL reads on the GUI thread under the store mutex (`journal.cpp:286`, `:402`, `:411`). | none |
| In-flight `OrderOp` | `Draft` → `Confirmation` → `OrderOp` value (`order_service.hpp`) | GUI thread builds it. The router's feed thread receives a copy by `client_.post` (`ib_orders.cpp:386`). | value copy, plus the epoch atomic `epoch_` (`order_service.hpp:234`) | `OrderOp::request` copy; `TrackedOrder::request` (`:78`); `payload_json` |
| Broker positions | IB: `IbAccount::positions_` (`src/ib/ib_account.hpp:119`); demo: `DemoBroker` | Broker callback thread (IB: the feed thread) | hub `PositionsTopic`, read with `hub.last`: the one copy | none. `OrderService` keeps only a fingerprint of the holdings (`holdings_key`), for the epoch check. |
| Account summaries | IB: `IbAccount::summaries_` (`src/ib/ib_account.hpp:120`) | feed thread | hub `AccountSummaryTopic`, read with `hub.last` | none: the portfolio reads the hub. |
| Executions (broker view) | IB: `IbAccount::execs_` (`src/ib/ib_account.hpp:124`), which merges corrections and commissions before it publishes | feed thread | hub `ExecutionsTopic`, consumed by `OrderService` | `TrackedOrder::executions` (the one copy the app holds, read by the portfolio through `executions_of`); `order_event` rows (stored). |
| Last value of any topic | `DataHub` last-value cache (`src/hub/hub.hpp:354`), under `DataHub::m_` (`:386`) | whichever thread publishes | `hub_.last(topic)` | none |
| Stock quote state | `history::QuoteService` (`src/history/history.hpp:230`) | GUI thread (its subscriptions deliver on its own context) | hub `SnapshotTopic`, read with `hub.last` | none: the portfolio reads the snapshot when it makes a mark (`inputs_of`), and the order checks read it too. |
| Instrument metadata | `InstrumentMaster` (`src/market/market.hpp:147`), backed by the market store | GUI thread (`resolve`); `StoreWriter` (inserts) | by-value copies | `HistoryService::instruments_` (`history.hpp:193`, kept on purpose: see D5); `OptionChainService::underlying_`; `OrderTicket::in_`; watchlist `Row::in`. The portfolio keeps none (it asks the master). |
| Limits and account switches | `OrderService::limits_`, `enabled_` (`order_service.hpp:272`) | GUI thread (`set_limits` `order_service.cpp:109`, `set_account_enabled`) | getters | `Setting` rows (persisted) |
| Contract cache | `market::BrokerContractCache` (`src/market/registry.hpp:136`), backed by `broker_contract` | GUI thread for `get`; `StoreWriter` for `put` | `get()` | `IbContracts::pending_` (`src/ib/ib_contracts.hpp:76`), in-flight only |

### 2.1 Order state is derived only from OrderOp and OrderEvent

**Rule:** the in-memory order state is a function of the journal's `order_op` and `order_event` rows, and nothing else
changes it. The state after a restart must equal the state the running app had.

**Status: partly true.**
- **Verified:** only `OrderService` mutates `TrackedOrder`. UI code gets `const` access (see the table above). No UI
  file writes an order. Broker adapters only publish `OrderUpdate` and `Execution` on the hub (for example
  `ib_orders.cpp:636`, `demo_broker.cpp:231` and `:393`), and never touch `TrackedOrder`.
- **Verified:** the rule for how a state moves is one function, `fold_state` (`src/trading/journal.hpp:44`). The live path
  and `OrderJournal::load` both call it.
- **Not true:** `TrackedOrder` holds fields that no event carries: `pending_amend`, `amend_waiting`, `pending_cancel`,
  `before_change`, `net_floor`, `maybe_sent`, `resolved`, `status_filled`, `checked`, `replaces`, `replaced_by`
  (`order_service.hpp:74-105`). Some are transient and reset on restart; some are not reconstructed from the journal.
- **Resolved for readers:** `OrderJournal::current` replays the events with `fold_state`, so the state the Orders dock checks is the app's state. The `order_current` view still holds the last reported status (§4.4(b)).

**Enforcement required (Rule):**
1. One `apply(TrackedOrder&, event)` function, called by the live path and by the journal replay.
2. Every field of `TrackedOrder` is either derived from events, or listed here as runtime-only and reset on restart.
3. A test that replays a recorded event sequence and asserts that `order_current.state` equals `TrackedOrder.state`.

Items 1 and 3 are not implemented. They are the consolidation work in §5.

---

## 3. Thread affinity and synchronization

| Thread | What runs on it | Primitive | Rule |
|---|---|---|---|
| **GUI thread** (Qt main) | `OrderService`, `OrderJournal` (caller), `QuoteService`, `BrokerPortfolioService`, all panels and dialogs. `IbOrderRouter` answers return here by `Qt::QueuedConnection` (`ib_orders.cpp:374`). | none needed: one thread owns these objects | Never wait on another thread longer than one commit. `OrderJournal::record_op` waits on the writer (`journal.cpp:177`), the one blocking call on this thread. |
| **Feed thread** (`market::FeedThread`, `src/market/live_alloc.cpp:235-250`; one per provider, e.g. `IbClient::feed_`) | The IB connection (`ibproto::Connection`), `IbAccount` callbacks, `IbOrderRouter` write closures (`client_.post`, `ib_orders.cpp:386`), and the `still_valid` check (`transmit_check`, `order_service.cpp:621`). | `std::atomic`: `IbOrderRouter::read_only_`, `link_down_` (`ib_orders.hpp:91`); `IbClient::state_`, `running_` (`ib_client.hpp:87-89`); `OrderService::epoch_` (`order_service.hpp:234`). `std::mutex m_` per class: `IbClient` (`ib_client.hpp:94`), `IbAccount` (`ib_account.hpp:114`), `IbOrders` (`ib_orders.hpp:93`). | Rule: a feed thread never reads `OrderService` or `TrackedOrder`. It reads copies and atomics only. `transmit_check` captures a copy of the quote and the epoch (`order_service.cpp:621-640`). |
| **Store writer** (`StoreWriter::loop`, `src/store/stores.cpp:160-176`) | every SQL write for one store file | `std::mutex q_m_` + `std::condition_variable cv_` (queue, `stores.hpp:63-64`); `std::recursive_mutex& db_m_` (the connection lock, shared with readers, `stores.hpp:62`) | The writer swaps the queue under `q_m_`, releases it, then takes `db_m_` to run the batch. |
| **Readers of a store** | GUI thread: the journal and the stores | `UserStore::m_` (`stores.hpp:283`), the same recursive mutex the writer takes as `db_m_` | Rule: call `flush()` or `run()` before taking the store lock, never inside it. `OrderJournal::load` and `current` do this (`journal.cpp:283-286`, `:398-411`). |
| **Hub** (`DataHub`) | subscriptions and the last-value cache | `std::mutex m_` (`hub.hpp:386`); per-subscription `s->m` (`hub.cpp:165-236`) | The ordered path appends under `s->m`, releases it, then queues the drain with `invokeMethod(..., Qt::QueuedConnection)` (`hub.cpp:158-190`). No subscriber callback runs under `m_`. |
| **Worker pool** (`QtConcurrent::run`) | history fetch (`history.cpp:289`), demo loads (`demo.cpp:229`), parsing | `HistoryService::m_` (`history.hpp`); `DemoMarket::mu_` (`demo.hpp:124`, recursive) | Results come back to the GUI thread through queued calls. |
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

- **Current behaviour (verified).** `OrderUpdate::app_owned = false` (`broker.hpp:144`) produces a `TrackedOrder` whose
  `order_ref` is `"ext:<broker>:<id>"` (`order_service.hpp:75`). It lives in memory only. `append_update` still writes the
  event with `raw_json.outside = true` (`journal.cpp:209`). On load, `load()` reads events only for orders that have an
  `order_op` row (`journal.cpp:329-338`), so those events are never read back. They are absent from `order_current`.
- **Restart (verified).** `reconcile()` (`broker.hpp:312`) asks the broker again, so outside orders come back from the broker,
  not from the journal.
- **Decision (Rule):** outside orders stay out of `order_op`. An `order_op` row is a commit made before this app transmits,
  and an outside order was never transmitted by this app. Keep this, and state it as a design note rather than a defect
  (orm observation 5 should say so).
- **Risk control (Open):** `available_to_close` subtracts "every working, pending and Unknown closing order"
  (`order_service.hpp`, the declaration comment). Outside orders are in `orders_`, so they probably count. Check with a test
  before relying on it.

### 4.2 Amend and cancel attribution (`order_event.op_id` is never written)

- **Current behaviour (verified).** `record_op` commits the `OrderOp` with its `op_id` before dispatch
  (`journal.cpp:177-199`). `mark_dispatched` records the transmit (`journal.cpp:195`). Until the broker answers, the change is
  carried in memory: `pending_amend` (`order_service.hpp:93`), `pending_cancel`, `amend_waiting`, with an ack timer
  (`arm_ack_timer`, `ack_timeout`). `before_change` holds the state to return to.
- **Why the broker cannot supply `op_id`.** Broker answers identify an order by `broker_order_id` or `perm_ref`, not by
  our `op_id`. A refusal does name which change it refers to: `OrderUpdate::refused` is `Cancel` or `Unspecified`
  (`broker.hpp:155`).
- **Rule.** Match an answer to its change by `(order_ref, kind)`, using `refused` where the broker gives it. `op_id` is the
  journal's key for the op, not a value the broker returns.
- **Restart (verified).** An `order_op` row with `dispatched_at` NULL means the process may have died around the transmit.
  `JournalOrder::last_op_dispatched` is false (`journal.hpp:66`), and `TrackedOrder::maybe_sent` is set.
- **Replace (verified).** For a broker that replaces rather than amends (Alpaca), `OrderOp::replaces_ref`
  (`broker.hpp:195`) links the new order to the one it replaces.
- **Resolution.** Write `op_id` only in `append_update`, for an event that answers one specific pending change. The
  caller that knows the pending change is `undo_pending` / the ack path (`order_service.cpp:981`). Until then the column
  stays NULL and observation 4 stays open.

### 4.3 Cross-provider instrument identity (watch items and positions)

- **Facts (verified).** `instrument.id` is `INTEGER PRIMARY KEY` in each `market-<provider>.db` (`stores.cpp:23`), so the
  same ticker can have a different id in each file. `user2.db` is shared by all providers.
- **Watch items.** `watch_item` stores the symbol. `instrument_id` is not used as a key (orm observation 1). Rows load by
  `master->resolve(symbol)`.
- **Positions.** `Position::symbol` is the app's own form, which `InstrumentMaster::resolve` (`portfolio.hpp`, `resolve`)
  maps to an instrument. A position with no instrument (cash, futures, bonds) is shown with the broker's values only
  (`broker.hpp:67-68`).
- **Rule.** Canonical identity is `(kind, code)`. An `InstrumentId` is a local handle, re-resolved from `code` at every
  boundary: restoring an order from the journal, hub payloads read after a store change, and live positions.

### 4.4 Restored orders carry a stale instrument id, and the state disagrees with the view

These two findings are new. They are not in `orm.json` yet. Both come from reading the code, not from a run.

**(a) Instrument id restored from the journal. Fixed on `fix/restore-instrument-by-code` (not yet merged).** Restored orders
are resolved by code and kind against the current store: `OrderService::current_request` and `Env::current_instrument`,
set from `main.cpp`. The constructor reads the journal before any environment exists, so `set_env` re-resolves the
restored orders. A symbol the store doesn't know keeps no id: its quote is absent, and an amend is refused with
`order.instrument`. Tests: "a restored order takes the instrument the current store knows, by code" and "a restored
order the current store doesn't know keeps no instrument id and can't be amended".

Original finding: `request_to_json` stores `in["id"] = r.instrument.id`
(`journal.cpp`, `request_to_json`). `request_from_json` restores it unchanged (`r.instrument.id = in["id"]`).
`load_journal` copies `j.request` into the `TrackedOrder` without resolving the instrument against the current master
(`order_service.cpp:1255`). Quote lookups key on `instrument.id`: `OrderService::quote` (`order_service.cpp`) reads
`hub_.last(OptionTickTopic{in.id})` or the stock topic, and `transmit_check` uses it for live market orders. So a restored
order whose stored id now names another instrument, after a provider switch or a rebuilt cache, can be checked against
the wrong quote. Fix: resolve `j.request.instrument` by `code` in `load_journal`. Keep the stored id only as a hint, and mark
the order if the resolve fails. **Not reproduced.**

**(b) In-memory state versus `order_current`. Fixed for readers.** The view takes the latest state-bearing event (`src/store/stores.cpp`, the `order_current` view). The order state is the fold of the events (`fold_state`). `OrderJournal::current` now replays the events, so it agrees with the app: the test "the journal reports an order's state as the app holds it, also after a late status" checks this for a late status after a fill. The view itself is unchanged and still reports the last status; nothing reads its state any more.
(`src/store/stores.cpp:98-112`: `ORDER BY e.id DESC LIMIT 1`). Memory uses `fold_state`, which keeps a final state
against a later non-error status, and lets broker evidence outrank a Rejected that came from an error
(`journal.hpp:33-39`). So after `filled`, a late `working` status shows as `working` in the view and as `filled` in memory.
**Not reproduced.** The test in §2.1 would show it.

---

## 5. Duplicate state audit

Scope: every struct, container and cache that holds one of these facts, found by search across `src/`. The list is what the
search found; it is not a claim that no other copy exists.

Priority: **P1** = a copy can disagree and change a decision (order checks, netting); **P2** = a copy can show a stale
value; **P3** = a copy that is allowed but should be documented.

| # | Fact | Copies (file:line) | Keep | Consolidation plan | Priority |
|---|---|---|---|---|---|
| D1 | Broker positions | copies removed: `OrderService::Broker::positions` and the portfolio's `Broker::positions`. Both read `hub.last(PositionsTopic)`. | hub `PositionsTopic` | the order service keeps a fingerprint (`holdings_key`) for the epoch check | **P1: done** |
| D2 | Executions | portfolio `Broker::executions` removed; the portfolio reads `OrderService::executions_of`. | `TrackedOrder::executions` | `IbAccount::execs_` (broker-internal) and the journal. Behaviour change: the Transactions tab now also shows this year's executions loaded from the journal at start, not only this session's. | **P2: done** |
| D3 | Account summaries | portfolio `Broker::summaries` removed; `account_summary` reads `hub.last(AccountSummaryTopic)`. | hub `AccountSummaryTopic` | `IbAccount::summaries_` (broker-internal) | **P2: done** |
| D4 | Stock price | the portfolio's stock `MarkInputs` copy removed; `inputs_of` reads `SnapshotTopic` when it makes a mark. The snapshot subscription is only the trigger. | `QuoteService` → `SnapshotTopic` (commit `8aabce2`) | options keep `Feed::in`: an option has no snapshot, so its ticks are merged | **P2: done** |
| D5 | Instrument metadata | portfolio `resolved_` removed (`resolve` asks the master each time). **Kept on purpose:** `HistoryService::instruments_`. It is also the set of instruments with an open series, and `on_live_bar` reads it on the hot path under the history lock. Replacing it needs a membership set and master lookups outside that lock. | `InstrumentMaster` | `HistoryService::instruments_` (open-series membership); the ticket and chain snapshots | **P3: partly done** |
| D6 | Order request | `OrderOp::request` (`broker.hpp:189`); `TrackedOrder::request` (`order_service.hpp:78`); `payload_json` (`journal.cpp`); `JournalOrder::request` (`journal.hpp:56`) | `payload_json` (bound by `payload_hash`) and `TrackedOrder::request` (what was sent) | no change beyond §4.3(a). | **P3** |
| D7 | Order state | `OrderJournal::current` replays the events (`load(0, ref)`), so it matches the app. `on_execution`'s fill transition goes through `fold_state`. Local transitions (`set_state`, dispatch, timeouts) still assign state directly, and each one is journaled, so the replay covers them. | `TrackedOrder` (in memory); the journal's events | `order_current` (last status, not read for state) | **P1: partly done** |
| D8 | Limits and switches | `OrderService::limits_` and `enabled_`; `Setting` rows (`order_service.cpp:91-114`) | `Setting` (persisted) and the service (in memory) | not a duplicate: the setting is the stored form, read once at start-up and written on change. | none |
| D9 | Latest quote per instrument | consumers read `SnapshotTopic` through `hub.last` (done with D4). | `QuoteService` aggregate, published on the hub | hub last-value cache (generic) | **P2: done** |
| D10 | Broker contract | `BrokerContractCache` (`registry.hpp:136`); `IbContracts::pending_` (`ib_contracts.hpp:76`) | the store row | not a duplicate: no in-memory map of contracts was found; `pending_` holds in-flight lookups only. | none |

**Status (after the change that implements this plan):**
- **P1:** D1 done. D7 partly: the journal replays for `current()` and the fill transition uses `fold_state`; local transitions still assign directly, and are journaled.
- **P2:** D2, D3, D4 and D9 done.
- **P3:** D5 partly (the portfolio is done; history's map is kept, see the row). D6 unchanged. The outside-order wording is done (orm observation 5).
- **Not done:** §4.2, writing `op_id` on the event that answers a pending amend or cancel. It needs the answering event to carry the op id, and no change here adds that.

Each step is a separate change, and each one updates this file and `orm.json` in the same change.
