# Glossary

Terms that have a specific meaning in this project. Where a term names code, the file is given. Where the meaning is
set by a decision, the decision is named. The data model and runtime terms are defined in
[`data-model/orm.json`](data-model/orm.json) and [`RUNTIME_MODEL.md`](RUNTIME_MODEL.md).

## Trading and orders

- **Acknowledgement.** The broker's answer that it has accepted the order (a status such as Submitted or PreSubmitted).
  Without one within the ack timeout (10 s, `OrderService::ack_timeout_ms_`), the order becomes **Unknown**.
- **Amend.** A change to a working order: a new total quantity or price. Brokers that keep the order id amend it in place.
  Brokers that replace it (Alpaca) create a new order, linked by `replaces` and `replaced_by`
  (`src/trading/order_service.hpp`).
- **Available to close.** The quantity of a position that a new closing order may use: the position's size, minus
  every working, pending and Unknown closing order, and minus closing fills the position list does not yet show
  (`OrderService::available_to_close`).
- **Cancel.** A request to cancel an app-owned order. It needs no confirmation, and it ignores the account's trading
  switch and the live sign-off. It still goes through the journal and the broker's connection checks.
- **Confirmation.** The owner's approval of one draft. It is bound to the payload hash, the connection generation, the
  account and its paper flag, and it expires after 30 s (`kConfirmationMs`). `OrderService::submit` re-checks everything
  against the current state before sending.
- **Connection generation.** A counter the broker bumps on every reconnect and on every session or account switch
  (`market::OrderOp::connection_generation`). An operation from an earlier generation is refused, not replayed.
- **Crash gate.** The test points (`OrderService::CrashPoint`: after the intent, after the transmit) that simulate the
  process dying at each step, so the tests can check what a restart finds.
- **Draft.** An order being prepared: a place, amend or cancel, before it is previewed and confirmed
  (`OrderService::Draft`, `src/trading/order_service.hpp`).
- **Epoch.** A counter the order service bumps on any change that an order's validity depends on: an order, a position,
  an account switch, or the live sign-off. A router compares the epoch at its last look and refuses the operation if it
  changed (`OrderOp::still_valid`).
- **Execution.** A fill reported by the broker (`market::Execution`). A correction names the execution it replaces
  (`corrects`).
- **Intent.** The `order_op` row committed before an operation is handed to the router. If the commit fails, nothing is
  sent (fail closed).
- **Journal.** The append-only `order_op` and `order_event` tables in `user2.db`, and `OrderJournal` (`src/trading/journal.cpp`),
  which writes and reads them. The order state is the fold of its events (`fold_state`, `src/trading/order_state.hpp`).
- **Live market order.** A market order on a live account. It is priced from a quote no older than
  `market_quote_max_age_s` (1 to 15 s, default 5), and the quote must be real-time and fresh (`Strictness::Strict`).
- **Mark resolved.** The owner's statement that an Unknown order is dealt with. It is a local event in the journal, and
  it stops the order from blocking a duplicate. It does not change what the broker did.
- **Netting.** The arithmetic behind "available to close", and the working orders counted against a position.
- **Order reference (`order_ref`).** The app's UUID for an order, stable across amends. An order from outside the app has
  the reference `ext:<broker>:<id>`.
- **Outside order.** An order placed outside the app (in TWS, or by another API client). It is shown read-only
  (`OrderUpdate::app_owned` is false).
- **Preview.** The broker's answer to "what would this cost", from IB's `whatIf` (commission, margin change, equity after
  the order). It is shown in the ticket and not stored (decision 0021, D7).
- **Paper / live (`PaperFlag`).** Whether an account is a paper or a live account. `Unknown` always refuses trading
  (`src/market/broker.hpp`).
- **Live sign-off.** The owner's written consent, in `trading.ini` in the data folder (`[trading] live_signed_off=true`).
  The app reads it and never writes it. Without it, live accounts cannot trade.
- **Reconcile.** Asking the broker for its open orders and positions, to correct the app's view. It runs when a
  connection comes up and on Refresh.
- **Refusal, warning, error.** Three different outcomes from the broker. A warning (`warning_only`) is shown and changes
  nothing. A refusal of an amend or cancel (`change_refused`, `refused`) drops the pending change, and the order keeps its
  state. An error on an order the broker has already acknowledged is treated the same way. Before the acknowledgement, an
  explicit rejection makes the order Rejected, and any other unclassified error makes it Unknown
  (`src/market/broker.hpp`, `src/trading/order_service.cpp`).
- **Strictness.** `Strict` for live market orders (the executable side only, real-time, fresh). `Estimate` for paper
  notionals and notices (the executable side, else the mid, else the last, at any age) (`src/market/broker.hpp`).
- **Trading switch.** The per-account setting in Settings → Trading that allows orders for that account. It is off by
  default.
- **Unknown.** An order state that means the app does not know what the broker did with an order: no acknowledgement in
  time, an unclassified error, or a broker status that could still change. Unknown is not final. It blocks a duplicate of
  the same order until the owner marks it resolved.
- **Order type.** `market::OrderType`: Limit, Market, Stop or StopLimit, stored by IB's codes LMT, MKT, STP and STP LMT
  (`order_type_code`). The ticket offers all four (decision 0014, 2026-12-24), Quick Trade's single orders Limit and Market.
  A stop or stop-limit is also a bracket's stop loss (decision 0018, B1).
- **Position effect.** Whether an order opens or closes a position (`market::PositionEffect`), decided by the order
  service at the confirmation (`OrderService::position_effect`) and bound by its hash. A sale that could leave the
  account short is an open, and an option one shows the uncovered-short warning (Alpaca A4, decision 0013).
- **Short stock (`short.stock`).** The refusal of a stock sale that would open or add to a short position, unless "Allow
  short stock orders" is on in Settings → Trading (`trading_allow_short_stock`, off by default; decision 0013, 9).
- **Store too new (`store.newer`).** The refusal of placing and changing orders when `user2.db` has a newer
  `user_version` than the build knows (`UserStore::newer_than_build`), so an older build never re-sends an order whose
  payload it can't read. Cancelling still works (decision 0018, B10).
- **Order record not read (`journal.unread`).** The refusal of placing and changing orders when a read of the order journal
  broke off (a damaged file), because an open order may be missing from the app. Orders the app could read can still be
  cancelled; any others only with the broker (decision 0021, DE7).

## Brackets and conditional orders

- **Bracket.** Three orders sent as one unit: an **entry**, a **take profit** and a **stop loss**
  (`market::BracketRole`), sharing a `bracket_id`; the exits name the entry as their `parent_ref`. One confirmation hash
  covers the three legs, and the journal records them in one transaction (`OrderJournal::record_ops`). After that each
  leg is an ordinary order (decision 0018).
- **Held exits.** A bracket's exits wait at the broker until the entry fills; then they work as one-cancels-other.
  While the entry may still fill, the exits count once against what can be sold (`OrderService::bracket_exit_hold`,
  `available_without_exits`).
- **Exit pair.** A take profit and a stop loss placed for a position already held, with no entry (decision 0024). Both are
  marked `OrderRequest::exits_only`; one filled cancels the other. It can only close (`OrderService::validate_exits`). A
  single exit gets the same guarantee from `OrderRequest::closes_only`.
- **OCA group.** IB's one-cancels-all group: a bracket's exits are in one, so a fill of one cancels the other.
- **Orphan exit.** An exit whose entry ended unfilled, or whose leg the broker no longer reports. The order service
  cancels it with an ordinary cancel (`OrderService::cancel_orphans`).
- **Bracket flag.** The chart's note on a bracket whose position no longer matches its exits, for example after a sale
  outside the bracket (`OrderService::bracket_flag`).
- **Flatten.** The bracket card's action: it checks it can cancel every order of the bracket, cancels them, waits until
  each is final and the positions include the last fill, then opens the ticket for what the bracket holds. It never
  sends the close itself (D5 of decision 0018).
- **Close warning.** Fifteen minutes before the session closes, a filled bracket whose Day exits will expire is flagged
  on the chart, on its card and in the Orders window (`ui::expiring_brackets`, D6 of decision 0018).
- **Trigger (price condition).** A price on another contract that an order waits for at the broker before it is sent
  (`market::PriceTrigger`: the watched contract, above or below, the level, the method Last or Midpoint, regular hours
  only). IB holds it as an order condition (decision 0018, B9). Only IB offers it (`BrokerCapabilities::conditional_exits`).
- **Option bracket.** A bracket whose entry buys an option to open. Its **exit basis** (`market::ExitBasis`) says what
  the exits watch: **Underlying** (each exit waits for the underlying's price through a trigger, B10) or **Premium**
  (a limit take profit and a stop or stop-limit stop loss on the option's own price, decision 0020). A stock's
  bracket is **Own**. A broker lists the kinds it holds in `BrokerCapabilities::option_bracket_modes`, and one rule
  checks a group's shape everywhere (`market::bracket_shape_problem`).
- **"≈" price.** The option's estimated price at an exit's underlying level: Black-Scholes at the option's implied
  volatility now, at today's time to expiry (`ui::option_estimate`). Display only: no confirmation binds it.
- **Order lines.** The app's orders drawn on a chart (`chart::OrderOverlay`, built by `ui::chart_orders`): a working line
  with a grip can be dragged to modify the order, after a prompt (`ui::OrderMovePrompt`) unless Settings → Trading's
  `chart_order_drag_confirm` is off. The **account chip** chooses whose orders a chart draws.

## Quick Trade

- **Quick Trade.** The compact order form beside the option chain (`ui::QuickTradePanel`, decision 0017). It shares
  the ticket's draft, confirmation and send through `ui::OrderFormCore`.
- **Following.** Quick Trade's and the ticket's limit price tracking the Ask, Mid or Bid until the owner types a price
  (`ui::followed_price`). While following, a quote that isn't live (stale, one-sided, crossed, delayed or a
  snapshot) turns the buttons off (`ui::follow_problem`).
- **Frozen at the press.** The order sent is the one built when BUY or SELL was pressed, with the typed text committed
  and the followed price taken then; nothing typed or quoted while the confirmation is open changes it.
- **Sell rule.** Quick Trade's SELL closes only what is held: a long position, less the working, pending and Unknown
  sells against it, on a complete position list for the current connection (`QuickTradePanel::sell_problem`).
- **TP / SL.** Quick Trade's switch that turns BUY into an option bracket (decision 0020). Its **basis** is **Option
  price** (Premium exits) or **Stock price** (Underlying exits); the rows start at Settings → Trading's percentages and
  follow the entry until typed.

## Trade history and chart trades

- **Fill row.** A read copy of one journal execution or commission row, with its order's broker, paper flag and
  multiplier (`orders::FillRow`, `OrderJournal::read_fills`). Outside orders' fills are included. Nothing on the order
  path reads it.
- **Trade (round trip).** Fills of one broker, account and symbol from a flat position back to flat (`trades::Trade`,
  built by `trades::build_trades`). Its net P&L is after fees.
- **Fee estimate.** A per-contract or per-share fee from Settings → Trading, used for a broker that doesn't report
  commissions (Alpaca) (`trades::FeeRate`).
- **History start (Clear history).** A paper account's start time for the trade history
  (`trade_history_start.<broker>.<account>`): its earlier fills are left out, and nothing in the journal is deleted
  (decision 0015, D18).
- **Lease.** A hold on `TradeHistoryService` (`TradeHistoryService::Lease`): the service reads the journal only while
  the page or a chart's Trades layer holds one.
- **Trades layer.** A chart layer that draws one account's trades on the chart's symbol, an option's on its
  underlying (`chart::TradeOverlay`, built from `trades::for_underlying`; decision 0016).
- **Underlying mark.** The underlying's price recorded with a live option fill (`orders::UnderlyingMark`, in the
  execution's `raw_json.underlying`), so the Trades layer can place an option's fill on the stock's chart.

## Brokers and market data

- **Broker entry (`market::BrokerEntry`).** A provider's registration: its settings fields, how to create it, how to test
  it, and whether it is configured. Settings → Brokers is built from these entries (`src/market/registry.hpp`).
- **Clean-room.** Written from public documentation only. The IB client contains no IB SDK code (see
  `CONTRIBUTING.md` and `THIRD_PARTY_NOTICES.md`).
- **Connect at start.** The IB setting (`auto_connect`) that connects to TWS or Gateway when the app starts, and makes IB
  the default provider for history and live data.
- **Conid.** IB's numeric contract id. It is only meaningful for IB (`BrokerContract::ref`).
- **Delayed data.** Quotes that the provider says are delayed (IB market data type 3 or 4). They never give a live mark
  or a live market order price (`hub::QuoteSnapshot::quote_delayed`).
- **Demand.** A request for live data made by something that is visible: a chart, the watchlist, the ticket, the
  portfolio, or the option chain. Each demand has a priority and channels (trades, quotes, session bars, final bars),
  and the live coordinator grants them within the provider's capacity (`hub::DemandPriority`, `market::DemandDiff`).
- **Feed.** A provider's stream connection. It runs on its own thread (`market::FeedThread`).
- **FieldOrigin.** Where a value came from: a stream, a snapshot, the broker's model, or the local model
  (`hub::FieldOrigin`).
- **Market data lines.** How many symbols IB streams at once. The default is 100, and more come with Quote Booster packs.
  Symbols beyond the lines are refreshed by snapshots (IB setting `market_data_lines`).
- **Market rule and tick ladder.** IB's rule for the price increment at each price level (`reqMarketRule`). The
  `TickLadder` is built from it for each exchange (`market::TickLadder`).
- **OCC symbol.** The standard compact name of an option: root, expiry, right and strike in one string (for example,
  `AAPL261218C00250000`). The app's `Instrument::code` holds it for an option.
- **Option root and trading class.** The root symbol of an option (`Instrument::option_root`). IB's trading class and
  Alpaca's root tell a standard option from an adjusted one.
- **Pool.** A capacity for streams that the allocator divides between demands. A shared pool (such as IB's market data
  lines) is never allocated twice (`market::ResourceAllocator`).
- **Price hold.** A consumer's claim on an instrument's price (`history::QuoteWatch`, from `QuoteService::hold`). The
  price snapshot exists only while something holds the instrument: an order form while it shows it (the ticket, Quick
  Trade, the chart's bracket ticket), each chart's instrument while its series is open, and each portfolio position,
  stock or option (decision 0012).
- **Provider.** An implementation of one of the provider interfaces: `IHistoryProvider`, `ISymbolProvider`,
  `ILiveProvider`, `IOptionChainProvider`, `IBrokerAccount`, or `IOrderRouter` (`src/market/`).
- **Snapshot.** A one-off quote for an instrument that has no stream. `SnapshotRotator` refreshes the snapshots fairly and
  oldest first, with a target age of 15 s (a goal, not a promise). `hub::SnapshotTopic` carries the latest aggregate.
- **SMART.** IB's smart routing destination. The app's stock and option contracts are resolved on SMART
  (`src/ib/ib_contracts.hpp`).
- **Stream first.** Every live value comes from a stream when the provider offers one. Polling and snapshots fill only the
  gaps: overflow beyond capacity, priming a new subscription, and reconciliation after a reconnect.
- **Standard option.** An option whose deliverable is 100 shares of its root (multiplier 100, OCC root). Adjusted or
  non-standard options are declined for trading in v1.
- **Use for.** The Settings → Brokers choice of which registered provider serves each feature: history, live, option
  chain, and so on.

## Store and runtime

- **Coverage.** The time ranges of a series that are already stored, with a status (`covered`, `empty` or `unavailable`).
  `HistoryService` fetches only the ranges that are not covered (`coverage` table, `orm.json`).
- **Derived interval.** A coarser bar interval that is built locally from finer stored bars, aligned to the session. It
  costs no request.
- **Final bar.** A bar from history that the store holds as settled, as opposed to a provisional one. The
  `FinalBarsChannel` demand channel subscribes to them (`hub::DemandChannel`).
- **Hub.** `hub::DataHub`, the typed publish and subscribe layer that every module uses to exchange data
  (`src/hub/hub.hpp`).
- **Last value.** The most recent payload on a topic, kept by the hub so that a late subscriber gets it at once.
- **Migration.** A numbered schema change, applied in order and recorded in `PRAGMA user_version`
  (`kMarketMigrations`, `kUserMigrations` in `src/store/stores.cpp`).
- **Ordered delivery.** Hub delivery that never drops a payload and runs in order (for trades, bars and orders). The
  alternative, latest-value throttling, is for display only.
- **Placeholder.** A bar slot with no data inside the covered range (`kBarMissing`). It is counted in `BarSeries::missing_slots`.
- **Provisional bar.** A one-minute bar that `LiveBarBuilder` builds from live trades before the store has the final bar.
- **Series.** One price history: an instrument at one interval, feed, price basis, session scope and adjustment
  (`SeriesKey`, `orm.json`).
- **Session scope (`SessionMode`).** `Regular` for regular-hours bars, `Extended` for bars that include extended hours.
- **Setting.** A key-value row in `user2.db` (`setting` table). Limits and trading switches are stored there; the order
  service keeps a copy in memory and writes changes back.
- **Store writer (`StoreWriter`).** The thread that writes to one SQLite file, so the GUI thread never waits on a
  write. A caller that needs the write to be committed waits for it explicitly (`OrderJournal::record_op`).
- **Topic.** A typed key on the hub, such as `PositionsTopic{broker}` or `SnapshotTopic{instrument}`. Each topic has a payload type.
- **UserStore.** The store for user state (`user2.db`: settings, watchlists, workspaces, the broker contract cache and the
  order journal). Compare **market store**.
- **Market store.** One SQLite file per provider (`market-<provider>.db`) holding instruments, bars and coverage. It is a
  cache that can be rebuilt.
- **Worker pool.** `QtConcurrent` threads for history fetches and parsing. Their results return to the GUI thread through
  queued calls.

## Charts and indicators

- **Built-in indicator.** An indicator that ships with the app. It is an editable C++ script built by the same pipeline as
  a user script (`indicators/swa_*/`).
- **Chart window.** A window that shows one symbol's chart and its layers. There can be up to 20.
- **Fill item.** A shaded area between two lines or levels on an indicator.
- **Layer.** A container on a chart window: the chart layer, the volume layer, or an indicator, trigger or drawings layer.
  Each has visibility, z-order, opacity and a lock.
- **Layout preset.** A fixed arrangement of chart windows (for example `2x2`).
- **NTF (Native C++ Trading Framework).** The scripting environment for indicators, in `framework/` with the target
  `trading_core`. It has no Qt dependency.
- **Plugin (module).** A compiled indicator, loaded through the NTF C ABI (`share/swa/plugins` for the shipped built-ins).
- **Setup.** The chart settings and layers saved for one symbol. Loaded whenever a window switches to that symbol. A
  default setup covers symbols that have none of their own.
- **Study (`IStudy`).** The NTF class that defines an indicator: its inputs, its plots and its per-bar logic.
- **Watchlist chart.** The one optional chart below the watchlist's table (`ui::WatchlistChart`, decision 0022), switched
  on by the watchlist's Details button. It shows the current row's symbol (an option row: its underlying) 250 ms after the
  row stops changing, with the default setup's indicators, read-only. It has no triggers, never shows trades or bracket
  orders, and isn't a chart window: it doesn't count toward the 20, and neither a link colour nor a "No link" send
  reaches it. The workspace saves it with its height, interval, chart type, Volume and symbol.
- **Watchlist details.** The area below the watchlist's table (`ui::WatchlistDetails`, decision 0025), switched on by the
  Details button: the Chart tab (the watchlist chart) and the Analysis tab (`ui::WatchlistAnalysis`). Only the tab on screen
  loads the current row or asks for live data.
- **Reading.** One value on the Analysis tab, such as the distance from VWAP, or the reason why it can't be shown
  (`analysis::Reading`). Worked out on closed bars once a minute, never on a trade.
- **Key levels.** Prices the Analysis tab lists around the current one: the session's, the day before's, pre-market, opening
  range, VWAP, whip zone and 52 weeks.
- **Workspace.** A saved set of chart windows and layers (File → Save as…).

## Project and process

- **Decision (`docs/decisions/NNNN-…`).** A recorded design choice or deviation, numbered in order. Decision 0009 is the IB
  and Alpaca rebuild.
- **Exit criteria.** The checks a phase must pass before it is accepted. The plan lists them, and `STATUS.md` records
  which are still open.
- **Fake server.** A scripted stand-in for TWS or Gateway (`FakeIbServer` in `tests/app/test_ib_support.hpp`). It shows that
  the client keeps its own assumptions. It does not show that the client works with a real broker.
- **GUI benchmark.** The frame-time and CPU measurement on the owner's Mac mini, which must pass before a phase is accepted
  (the plan, "Performance").
- **Observation.** A recorded weakness in the data model, numbered in `orm.json`.
- **Owner check.** A test that needs the owner's paper account, real keys or machines. It is listed in `STATUS.md`.
- **Phase.** One step of the rebuild in `docs/ib-alpaca-trading-plan.md`. The phase's state is in `docs/STATUS.md`.
- **Requirements trace.** The table in `docs/requirements-traceability.md` that maps each requirement to code and tests.
- **Rule, Verified, Open.** The labels in `RUNTIME_MODEL.md`. *Verified* means it was read in the code. *Rule* is a rule the
  document adopts, which the code may not follow yet. *Open* means it is not yet established.
- **Step 0.** The go or no-go spike against a real paper gateway, run before the IB adapter design is committed (plan,
  Phase 4).
- **Duplicate audit priority (P1, P2, P3).** In `RUNTIME_MODEL.md` §5: P1 is a copy that can change a decision, P2 a copy
  that can show a stale value, P3 a copy that is allowed but should be documented.
