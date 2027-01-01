# Stock trade entry: user journeys

**Status:** read from `feat/alpaca-trading-a0-a3` at `64dd520`, 2026-12-13. Updated for the fixes of the findings
(PRs #51 to #54): every `file:line` outside §7 refers to `43f12e1`.

**Companions.** [`RUNTIME_MODEL.md`](RUNTIME_MODEL.md) (who owns what, on which thread), [`data-model/orm.json`](data-model/orm.json)
(the stores) and [`USER_JOURNEYS_FINDINGS.md`](USER_JOURNEYS_FINDINGS.md) (the defects, duplication and efficiency issues found
while drawing these diagrams; ids `DEF-`, `DOC-`, `DRY-`, `PERF-`).

**Scope.** Stock and ETF orders: place (limit and market), amend, cancel, rejection by the broker, and orders placed outside
the app; and, read-only, reviewing what was traded on the Trade history page ([§8](#8-journey-6-review-the-trade-history),
added with the trade history's H8 at `84ace07`). Three routers implement `market::IOrderRouter`: `demo::DemoBroker`, `ib::IbOrderRouter` and
`alpaca::trading::AlpacaOrderRouter`. Options use the same ticket and service; their ticket entry point (the Option Chain's
right-click Buy…/Sell…) is not drawn. Quick Trade, the order form docked beside the Option Chain (decision 0017), is
[§9](#9-journey-7-quick-trade-from-the-option-chain), added with its Q4. A bracket on the chart (decision 0018) is
[§10](#10-journey-8-a-bracket-on-the-chart), added with its B8; what an option bracket on the chart (B10) changes is
[§10.3](#103-an-option-bracket-on-the-chart-b10). Quick Trade with TP / SL (decision 0020, QB3) is
[§11](#11-journey-9-quick-trade-with-tp--sl), added on 2026-12-23 from `main` at `2b283e4`. The watchlist's chart
(decision 0022), read-only as §8 is, is [§12](#12-journey-10-the-watchlists-chart), added with its W3 on 2026-12-24 from
`main` at `cfc0f3c`. §10.3, §11 and §12 are step tables only, without a sequence diagram.

**Method.** The code was read; nothing was run against a broker. Each node names a class, a method or a table in this repo.
A step where the code and `RUNTIME_MODEL.md` disagreed at `64dd520` carries **RM-n**, listed with its resolution in
[§7](#7-divergences-from-runtime_modelmd).

**Notation.**
- Threads: **GUI** (the Qt main thread), **SW** (the user store's `StoreWriter` thread, `src/store/stores.cpp:160-180`),
  **FT** (a `market::FeedThread`: IB's connection thread, or Alpaca's `alpaca-trade-updates`).
- Rows in `user2.db`: `order_op[place]` is an INSERT into `order_op` with `kind = place`. `order_event[local/submitting]` is
  an INSERT into `order_event` with `source = local` and `state = submitting`. `order_event[error/–]` has no state (a
  warning). `OrderJournal::record_op` waits for its commit (`StoreWriter::run`, `stores.cpp:139-148`). Every other journal
  write is posted and doesn't wait (`StoreWriter::post`, `stores.cpp:150-156`). The writer commits each batch in one
  transaction (`stores.cpp:170-175`).

---

## 0. The cast and the entry points

| Class | File | Thread | Role in these journeys |
|---|---|---|---|
| `ui::OrderTicket` | `src/ui/order_ticket.cpp` | GUI | The non-modal ticket. It checks nothing itself; it lists `OrderService::validate()` results (`:583-680`). |
| `ui::OrderConfirmDialog` | `src/ui/order_ticket.cpp:100-155` | GUI | Modal confirmation with the LIVE/PAPER banner and a 30 s countdown. |
| `ui::OrdersPanel`, `ui::OrdersModel` | `src/ui/orders_panel.cpp` | GUI | Orders dock: Amend, Cancel, Cancel all working, Check again, Mark resolved. |
| `ui::PortfolioPanel` | `src/ui/portfolio_panel.cpp` | GUI | "Trade…" and "Close position…"; Positions and Transactions tabs. |
| `orders::OrderService` | `src/trading/order_service.cpp` | GUI | The only validator, the state machine, the confirmation, journal-before-dispatch. |
| `orders::OrderJournal` | `src/trading/journal.cpp` | GUI caller, SW writer | `order_op` and `order_event` in `user2.db`. |
| `store::StoreWriter` | `src/store/stores.cpp:139-180` | SW | Every SQL write to `user2.db`. |
| `hub::DataHub` | `src/hub/hub.cpp:153-190` | any → GUI | `OrdersTopic` and `ExecutionsTopic` are ordered subscriptions: FIFO per topic, drained on the GUI thread by a queued call. |
| `ib::IbOrderRouter` | `src/ib/ib_orders.cpp` | GUI and FT | Writes on the IB feed thread (`client_.post`, `:386`); answers return queued (`:372-375`). |
| `ib::IbAccount` | `src/ib/ib_account.cpp` | FT | Publishes `ExecutionsTopic` and `PositionsTopic` from the feed thread (`:577-602`). |
| `alpaca::trading::AlpacaOrderRouter`, `AlpacaOrderLane` | `src/alpaca/alpaca_trading.cpp` | GUI | REST writes through the lane's token bucket (`:195-223`). |
| `alpaca::trading::AlpacaTradeStream` | `src/alpaca/alpaca_trading.cpp:226-328` | FT | `trade_updates` frames, posted to the router queued (`:813-818`). |
| `demo::DemoBroker` | `src/demo/demo_broker.cpp` | GUI | Synthetic broker; answers synchronously unless a fault delays it. |

**Entry points to the ticket.** Each one calls `AppContext::open_ticket` → `MainWindow::open_ticket` (`main_window.cpp:149-154`)
→ `OrderTicket::open` (`order_ticket.cpp:327-362`) or `open_amend` (`:364-401`). `open_ticket` is set only when
`OrderService::has_router()` (`main_window.cpp:88-91`). `trading_available()` (`order_ticket.cpp:58`) hides every
entry point otherwise.

| Entry point | Code | Ticket pre-fill (`TicketRequest`, `app_context.hpp:52-60`) |
|---|---|---|
| Chart context menu "Trade SYMBOL…" | `chart_window.cpp:1959-1962` | instrument |
| Watchlist row "Trade…" | `panels.cpp:659`, `:671-674` | instrument |
| Portfolio row "Trade…" / "Close position…" | `portfolio_panel.cpp:442-464` | instrument, broker, account; Close also sets side and `|qty|` |
| Orders panel "Modify…" | `orders_panel.cpp:401-407` | `amend_ref` → `open_amend` |

---

## 1. Journey 1: happy-path stock order entry (limit and market)

### 1.1 Sequence

```mermaid
sequenceDiagram
    actor U as Owner
    box rgb(232,240,254) GUI thread
        participant TK as OrderTicket
        participant DLG as OrderConfirmDialog
        participant SVC as OrderService
        participant JRN as OrderJournal
        participant RT as IOrderRouter
        participant HUB as DataHub
    end
    box rgb(254,243,224) StoreWriter thread
        participant SW as StoreWriter user2.db
    end
    box rgb(232,245,233) Feed thread
        participant FT as FeedThread
    end
    participant BRK as Broker TWS or Alpaca

    U->>TK: S1 Trade… from a chart, watchlist or portfolio row
    Note over TK: MainWindow::open_ticket then OrderTicket::open
    TK->>RT: S2 resolve(instrument)
    RT-->>TK: BrokerContract with ref, tradable, TickLadder
    TK->>HUB: S3 QuoteService::hold and subscribe SnapshotTopic
    loop S4 each field change, quote (250 ms), 1 s age tick, orders_changed
        TK->>SVC: validate(Draft, acks)
        SVC-->>TK: Issue list, Submit enabled when nothing blocks
    end
    opt S5 Preview, IB and demo only
        TK->>SVC: preview(OrderRequest)
        SVC->>RT: preview (IB whatIf on the feed thread)
        RT-->>SVC: OrderPreview
    end
    U->>TK: S6 Submit…
    TK->>SVC: confirm(Draft, acks)
    SVC-->>TK: Confirmation with hash, generation, account, paper, expires_at
    TK->>DLG: S7 exec() modal, 30 s countdown
    U->>DLG: Place order
    DLG-->>TK: Accepted
    TK->>SVC: S8 submit(Confirmation)
    Note over SVC: expiry, validate again, generation, account and paper, payload hash
    SVC->>JRN: S9 record_op(OrderOp place)
    JRN->>SW: run INSERT order_op and wait
    SW-->>JRN: committed
    SVC->>SVC: S10 add_order, TrackedOrder submitting
    JRN-)SW: post INSERT order_event local/submitting
    SVC->>SVC: S11 arm_ack_timer 10 s, transmit_check captures the epoch
    SVC->>RT: S12 dispatch(OrderOp, done)
    alt IbOrderRouter
        RT->>FT: client_.post write closure
        FT->>FT: op_problem and still_valid at the write
        FT->>BRK: placeOrder through the rate-limit queue
        FT--)SVC: DispatchResult sent with the order id, queued to GUI
    else AlpacaOrderRouter
        RT->>RT: AlpacaOrderLane pump, check runs SIP rule, write_gate, op_problem
        RT-->>SVC: DispatchResult sent, synchronously
        RT->>BRK: POST /v2/orders with client_order_id swa-ref
    end
    JRN-)SW: S13 mark_dispatched UPDATE order_op dispatched_at, broker_order_id
    SVC->>SVC: re-arm the ack timer, 10 s from the write
    alt IB acknowledgement
        BRK-->>FT: S14 orderStatus Submitted, openOrder
        FT--)RT: queued publish
    else Alpaca acknowledgement
        BRK-->>RT: S14 HTTP 200 order record, new or accepted
        BRK-->>FT: trade_updates new
        FT--)RT: queued on_frame
    end
    RT->>HUB: publish OrdersTopic, OrderUpdate working
    HUB--)SVC: S15 on_update, ordered and queued
    SVC->>SVC: state working, stop_ack_timer
    JRN-)SW: post INSERT order_event order_status or open_order/working
    alt IB execution
        BRK-->>FT: S16 execDetails, commissionReport
        FT->>HUB: IbAccount::on_execution publishes ExecutionsTopic on the feed thread
    else Alpaca execution
        BRK-->>FT: S16 trade_updates fill or partial_fill
        FT--)RT: queued on_frame
        RT->>HUB: publish_execution, then publish_update
    end
    HUB--)SVC: S17 on_execution
    SVC->>SVC: fold_state with the execution, partially_filled or filled
    JRN-)SW: post INSERT OR IGNORE order_event execution, and a commission row
    SVC-->>TK: S18 order_changed and orders_changed signals
    Note over TK,SVC: Orders dock row, Portfolio Transactions through executions_of
```

### 1.2 Limit and market: where the two differ

```mermaid
flowchart TD
    V["OrderService::validate_order<br/>order_service.cpp:420"] --> T{"OrderRequest.type"}
    T -- "Limit" --> L1{"limit_price finite and above 0?"}
    L1 -- "no" --> RP["Refusal price"]
    L1 -- "yes" --> L2{"contract ladder has tiers?"}
    L2 -- "no" --> RL["Refusal price.ladder"]
    L2 -- "yes" --> L3{"TickLadder::on_ladder(limit)?"}
    L3 -- "no" --> RT["Refusal price.tick, nearest prices shown"]
    L3 -- "yes" --> LP["Pass price.tick, price = limit"]
    T -- "Market" --> M1{"Env::regular_session<br/>MarketCalendar::is_open, main.cpp:321"}
    M1 -- "closed or unknown" --> RS["Refusal market.session"]
    M1 -- "open" --> M2{"PaperFlag of the account"}
    RS --> M2
    M2 -- "Live" --> M3{"price_for Strict: real-time stream,<br/>executable side, at most market_quote_max_age_s old"}
    M3 -- "no price" --> RQ["Refusal market.quote"]
    M3 -- "price" --> MP["Pass market.quote, price = ask or bid"]
    M2 -- "Paper" --> ME["price_for Estimate at the display freshness"]
    LP --> N{"closes a complete position?"}
    MP --> N
    ME --> N
    N -- "yes, within available_to_close" --> CC["Pass close.covered, size limits skipped"]
    N -- "no" --> LIM["limit.quantity max_shares,<br/>limit.notional = qty x price x multiplier"]
    MP -.-> TC["transmit_check keeps a copy of the quote:<br/>stale at the write refuses the op"]
    TC -.-> SIP["Alpaca live market order needs the SIP feed<br/>alpaca_trading.cpp:954-956"]
```

Refusals are collected: validation goes on after a price or session refusal and the ticket lists them all. It returns early
only at the target checks, `account_refusal`, the contract checks and a non-positive quantity (see Journey 2).

| Aspect | Limit | Market |
|---|---|---|
| Ticket | Bid, Mid and Ask fill the limit; the mid is rounded to the passive tick (`order_ticket.cpp:535-552`) | The limit box and its buttons are disabled (`order_ticket.cpp:250-255`, `:429-431`) |
| Price for the notional | The limit (`order_service.cpp:529`) | Live: `price_for(Strict)` (`:534-542`). Paper: `price_for(Estimate)` (`:543-545`) |
| Session | Not checked by the app; IB orders go with `outside_rth = false` (`ib_orders.cpp:195`) | Regular session only: `market.session` (`order_service.cpp:532-533`) |
| Notices | `price.through` above 5 % through the market (`:589-598`) | none |
| At the write | Epoch only (`transmit_check`, `:723-724`) | Live: the copied quote must still pass `Strict` (`:714-728`). Alpaca live: SIP feed (`alpaca_trading.cpp:954-956`) |
| Wire | IB `LMT` with `lmt_price` (`ib_orders.cpp:189-190`). Alpaca `type=limit`, `limit_price` to 4 decimals (`alpaca_trading.cpp:614-623`). Demo fills when the quote crosses (`demo_broker.cpp:273`) | IB `MKT`. Alpaca `type=market`. Demo fills at once at the ask or bid (`demo_broker.cpp:164`, `:272`) |

### 1.3 Steps, threads and rows

| Step | UI action | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| S1 | "Trade…" (or "Close position…") | Entry points in §0 → `OrderTicket::open` (`order_ticket.cpp:327-362`), `rebuild_accounts` picks the requested or first enabled account (`:300-325`) | GUI | none |
| S2 | Ticket shows "Finding the contract at the broker…" | `OrderTicket::resolve_contract` (`order_ticket.cpp:435-458`) → `IbOrderRouter::resolve` (`ib_orders.cpp:235-260`, ladder from the market rule `:200-224`) / `AlpacaOrderRouter::resolve` (`alpaca_trading.cpp:710-774`) / `DemoBroker::resolve` (`demo_broker.cpp:90`) | GUI; IB lookups go through FT and answer queued | Alpaca only: `broker_contract` upsert through `BrokerContractCache::put` (`alpaca_trading.cpp:734`). No `order_*` row |
| S3 | Quote line with ages | `OrderTicket::watch_quote` (`order_ticket.cpp:460-476`): `QuoteService::hold` (`:465`), `SnapshotTopic` at 250 ms (`:471-472`) | GUI | none |
| S4 | Issues list; Submit enabled | `OrderTicket::revalidate` (`order_ticket.cpp:583-680`) → `OrderService::validate` (`order_service.cpp:391`) → `validate_order` (`:420-617`); `submit_->setEnabled` (`order_ticket.cpp:678`) | GUI | none |
| S5 | Preview (IB, demo; hidden for Alpaca: `capabilities().preview = false`, `alpaca_trading.cpp:696`) | `OrderTicket::on_preview` (`order_ticket.cpp:698-727`) → `OrderService::preview` (`order_service.cpp:879-900`, `account_refusal` at `:889`) → `IbOrderRouter::preview` (`ib_orders.cpp:280-340`) | GUI → FT (IB) → GUI | none (not stored since 0021 D7) |
| S6 | Submit… | `OrderTicket::on_submit` (`order_ticket.cpp:729-739`) → `OrderService::confirm` (`order_service.cpp:619-636`): hash `:629`, generation `:630`, paper `:632`, `expires_at = now + 30 s` `:634` | GUI | none |
| S7 | Confirmation: LIVE/PAPER banner, masked account, broker name, countdown | `OrderConfirmDialog` (`order_ticket.cpp:100-155`), `exec()` (`:745-747`). Enter defaults to Cancel (`:128-129`) | GUI (modal loop) | none |
| S8 | Place order | `OrderService::submit` (`order_service.cpp:638-673`): expiry `:641`, re-validate `:645`, generation `:658`, account and paper `:662`, hash `:666` | GUI | none |
| S9 | — | `OrderService::send` (`order_service.cpp:733-770`): new `op_id` and `order_ref` (`:741`, `:756`), deadline = ack timeout − margin (`:753`) → `OrderJournal::record_op` (`journal.cpp:166-193`) → `StoreWriter::run` (`stores.cpp:139-148`) | GUI waits on SW | `order_op[place]`: `op_id, kind, order_ref, profile, broker, account, paper, connection_generation, payload_json, payload_hash, acks_json, created_at`; `dispatched_at` NULL. RM-8 |
| S10 | Orders dock shows Submitting | `add_order` with `state = Submitting` (`order_service.cpp:774-784`) → `journal_local` (`:791`, `:998-1009`) → `OrderJournal::append_update` (`journal.cpp:205-237`) | GUI → SW | `order_event[local/submitting]` |
| S11 | — | `arm_ack_timer` (`order_service.cpp:824`, `:1011-1021`); `op.still_valid = transmit_check(...)` (`:825`, `:708-731`) captures the epoch, and the quote for a live market order | GUI | none |
| S12 | — | `IOrderRouter::dispatch` (`order_service.cpp:831`). IB: `IbOrderRouter::dispatch` (`ib_orders.cpp:342-459`), write closure on FT (`:386`), checks at the write (`:397-403`), `send_order` (`:425-436`). Alpaca: `place` (`alpaca_trading.cpp:942-987`), lane `pump` (`:195-223`) runs the check (`:952-958`) and reports "written" before the HTTP send (`:217-219`). Demo: `dispatch_now` (`demo_broker.cpp:135-166`) | IB: GUI → FT → GUI. Alpaca and demo: GUI | none |
| S13 | — | Dispatch callback (`order_service.cpp:834-842`) → `OrderJournal::mark_dispatched` (`journal.cpp:195-203`); the ack timer restarts from the write (`:772`) | GUI → SW | `UPDATE order_op SET dispatched_at, broker_order_id` (IB: the order id; Alpaca: none yet, `COALESCE` keeps NULL; demo: its id) |
| S14 | — | IB: `on_order_status` (`ib_orders.cpp:462-485`) and `on_open_order` (`:487-564`) on FT, published queued (`:484`, `:563`). Alpaca: the POST reply (`alpaca_trading.cpp:960-969`) and `on_frame` (`:863-870`, frames queued from FT at `:813-815`). Demo: `publish_order` (`demo_broker.cpp:370-395`) | FT → GUI | none yet |
| S15 | Orders dock shows Working | `DataHub::deliver`, ordered (`hub.cpp:153-190`) → `OrderService::on_update` (`order_service.cpp:1151-1293`): journal `:1177`, state `:1273`, `stop_ack_timer` `:1290-1291` | GUI → SW | `order_event[order_status` or `open_order/working]` with `broker_status, broker_order_id, perm_ref`, `raw_json` details |
| S16 | — | IB: `IbAccount::on_execution` (`ib_account.cpp:577-602`) publishes on FT; `on_commission` (`:604-620`) republishes with the commission. Alpaca: `map_trade_event` (`alpaca_trading.cpp:659-675`) → `new_fill` (`:847-861`) → `publish_execution` (`:891`). Demo: `execute` (`demo_broker.cpp:282-324`) | FT (IB) / GUI | none yet |
| S17 | Filled, Avg fill, Commission columns | `OrderService::on_execution` (`order_service.cpp:1295-1365`): duplicate guard by cumulative quantity `:1328-1332`, fold `:1347-1355` → `append_execution` (`:1338`; `journal.cpp:239-263`). RM-4 | GUI → SW | `order_event[execution]` (`exec_id, qty, price, corrects, raw_json` symbol, side, cum_qty) and `order_event[commission]` when known; the broker's Filled status adds `order_event[order_status/filled]` |
| S18 | Orders dock row; Portfolio Transactions | `changed()` (`order_service.cpp:964-978`) → `OrdersModel::on_order_changed` (`orders_panel.cpp:119-128`); for an execution, `OrderService::executions_changed` (once per event-loop turn, `:980-987`) → `BrokerPortfolioService::executions_changed` (`main.cpp:317-318`) → `PortfolioPanel::refresh_transactions` (`portfolio_panel.cpp:395-416`) | GUI | none |

---

## 2. Journey 2: guardrail rejection and the live sign-off block

### 2.1 Before the confirmation: the ticket's checks

Every check runs in `OrderService::validate_order`. The ticket only shows the result. ⏹ marks a check that returns at once.

```mermaid
flowchart TD
    E["Field change, quote, 1 s tick, orders_changed<br/>OrderTicket::revalidate, order_ticket.cpp:583"] --> G0{"account_lost_ and no account chosen?"}
    G0 -- "yes" --> R0["ticket.account.gone, the ticket's own refusal"]
    G0 -- "no" --> V["OrderService::validate then validate_order<br/>order_service.cpp:391, 420"]
    V --> K{"Draft.kind"}
    K -- "Amend or Cancel" --> TG["Target checks ⏹ :427-462<br/>order.missing, order.outside, order.instrument,<br/>order.unknown, order.done, order.notyet (cancel), order.amend.pending"]
    K -- "Place" --> AR
    TG --> AR["account_refusal ⏹ :393-418"]
    AR --> A1{"router for the broker?"}
    A1 -- "no" --> X1["broker.none"]
    A1 -- "yes" --> A2{"IOrderRouter::trading_blocked empty?"}
    A2 -- "no" --> X2["broker.blocked<br/>IB: not connected, remote, Read-Only API, 1100<br/>Alpaca: account not read, not ACTIVE, blocked"]
    A2 -- "yes" --> A3{"account on the login and connected?"}
    A3 -- "no" --> X3["account.missing"]
    A3 -- "yes" --> A4{"PaperFlag known?"}
    A4 -- "Unknown" --> X4["account.unknown, blocks a cancel too"]
    A4 -- "Paper or Live" --> A5{"cancel?"}
    A5 -- "yes" --> OKC["skip the switch and the sign-off"]
    A5 -- "no" --> A6{"Live and not signed off?"}
    A6 -- "yes" --> X6["account.live"]
    A6 -- "no" --> A7{"account_enabled?"}
    A7 -- "no" --> X7["account.off with a Settings → Trading link"]
    A7 -- "yes" --> C1["caps: type, tif, options :492-494"]
    C1 --> C2["Contract ⏹ :495-506<br/>contract.unresolved, contract.untradable, contract.adjusted"]
    C2 --> C3["quantity ⏹ :508-511, quantity.whole :512-513"]
    C3 --> C4["Price and session: limit or market, §1.2"]
    C4 --> C5{"closes a complete position?"}
    C5 -- "yes" --> C6["close.covered, or close.over :548-561"]
    C5 -- "no" --> C7["limit.quantity, limit.notional.unknown,<br/>limit.notional :565-579, link to Settings → Trading"]
    C6 --> C8["unknown.duplicate: an Unknown app order,<br/>same account, side and symbol :581-587"]
    C7 --> C8
    C8 --> C9["Warning duplicate: same order within 5 s :607-615<br/>needs its checkbox ticked"]
    C9 --> B{"orders::blocks(issues, acks)<br/>order_service.cpp:101-107"}
    B -- "a refusal or an unticked warning" --> OFF["Submit disabled, no rows written"]
    B -- "nothing blocks" --> ON["Submit enabled"]
```

### 2.2 After Submit: the gates that remain

```mermaid
flowchart TD
    S["Submit… OrderTicket::on_submit<br/>order_ticket.cpp:729"] --> C{"confirm: validate again, blocks?<br/>order_service.cpp:619-622"}
    C -- "blocks" --> C1["Not ready to send. No rows"]
    C -- "ok" --> D["OrderConfirmDialog, modal, 30 s"]
    D --> D1{"accepted before it expired?"}
    D1 -- "no" --> D2["The confirmation expired, or Not sent. No rows"]
    D1 -- "yes" --> SB["OrderService::submit :638-673"]
    SB --> SB1{"expired, a check fails, broker gone,<br/>generation, account or paper, or hash changed?"}
    SB1 -- "yes" --> SB2["Nothing was transmitted. No rows"]
    SB1 -- "no" --> J{"OrderJournal::record_op committed?<br/>order_service.cpp:766"}
    J -- "no" --> J1["The order couldn't be recorded. No rows, fail closed"]
    J -- "yes" --> ROWS["order_op place, dispatched_at NULL<br/>order_event local/submitting"]
    ROWS --> LL{"Router's last look"}
    LL -- "IB, front :349-352" --> L1["op_problem: generation, trading_blocked,<br/>deadline, still_valid epoch"]
    LL -- "IB, after the contract :447-458" --> L2["contract not identified, or deadline passed"]
    LL -- "IB, at the write on FT :397-436" --> L3["op_problem again, invalid id,<br/>encode failure, queue check, deadline timer"]
    LL -- "Alpaca lane :195-216, :952-958" --> L4["deadline in the queue, SIP for live market,<br/>write_gate: refused stream, not listening,<br/>reconciling, then op_problem"]
    LL -- "Demo :136-145" --> L5["not running, op_problem"]
    L1 --> RF["DispatchResult sent = false"]
    L2 --> RF
    L3 --> RF
    L4 --> RF
    L5 --> RF
    RF --> RJ["set_state Rejected, local, Not transmitted<br/>order_service.cpp:848-851<br/>Q_EMIT dispatch_failed :868"]
    RJ --> ROW2["order_event local/rejected<br/>dispatched_at stays NULL"]
    RJ --> SYNC["A refusal inside dispatch() is send's own result:<br/>sent = false, the ticket shows the refusal<br/>(DEF-01, fixed in #51)"]
```

### 2.3 The live sign-off

```mermaid
flowchart LR
    INI["trading.ini<br/>[trading] live_signed_off"] --> MAIN["main.cpp:324-325<br/>read once at start-up"]
    MAIN --> SLS["OrderService::set_live_signed_off<br/>order_service.hpp:152-155, bumps the epoch"]
    SLS --> TP["Settings → Trading, dialogs.cpp:1483-1497<br/>a live account's box is disabled:<br/>live trading has not been signed off"]
    TP --> SAVE["TradingPage::save skips disabled boxes<br/>dialogs.cpp:1545"]
    SLS --> AR6["account_refusal: Live and not signed off<br/>account.live, order_service.cpp:410-411"]
    AR6 --> TKT["Ticket: refusal shown, Submit disabled"]
    AR6 --> PRV["Preview refused, nothing on the wire<br/>order_service.cpp:889-894"]
    AR6 --> SUBM["submit validates again, :645"]
    CAN["Cancel or Cancel all working"] -- "for_cancel, :409" --> OKC["Allowed without the switch or the sign-off"]
    UNK["PaperFlag Unknown"] --> AU["account.unknown blocks place, preview and cancel<br/>:406-408"]
```

### 2.4 Gates, threads and rows

| Gate | Code | Shown where | Thread | `user2.db` rows |
|---|---|---|---|---|
| Account lost from the login | `rebuild_accounts` (`order_ticket.cpp:300-325`), `ticket.account.gone` (`:586-591`) | Ticket; the draft is never moved to another account | GUI | none |
| Account and broker (`broker.none`, `broker.blocked`, `account.missing`, `account.unknown`, `account.live`, `account.off`) | `OrderService::account_refusal` (`order_service.cpp:393-418`) | Ticket issue list; `account.off` links to Settings → Trading (`order_ticket.cpp:666`) | GUI | none |
| Live sign-off | `trading.ini` (`main.cpp:324-325`) → `account.live` (`order_service.cpp:410-411`); Settings → Trading greys the box (`dialogs.cpp:1493`) | Ticket; Settings → Trading | GUI | none. The sign-off is outside SQLite (`orm.json`, "Live sign-off is outside the model"). `setting.trading_enabled` cannot be switched on for that account (`dialogs.cpp:1545`) |
| Contract and size | `validate_order` (`order_service.cpp:492-513`) | Ticket | GUI | none |
| Price, session, quote | `validate_order` (`order_service.cpp:518-546`) | Ticket | GUI | none |
| Covered close and limits | `available_to_close` (`order_service.cpp:338-362`), `validate_order` (`:548-579`); limits from `setting.trading_max_*` (`:147-156`) | Ticket | GUI | none |
| Unknown duplicate, recent duplicate | `validate_order` (`order_service.cpp:581-587`, `:607-615`) | Ticket; the warning needs a ticked box (`order_ticket.cpp:626-647`) | GUI | none |
| Confirmation expiry | `OrderConfirmDialog::expired` (`order_ticket.cpp:144`), `OrderService::submit` (`order_service.cpp:641-644`) | Dialog countdown; ticket status | GUI | none. See DRY-03 |
| Re-check at submit (generation, account, paper, hash) | `OrderService::submit` (`order_service.cpp:645-669`) | Ticket status | GUI | none |
| Journal commit fails | `OrderJournal::record_op` returns false (`journal.cpp:166-193`) → `send` (`order_service.cpp:766-770`) | Ticket status | GUI waits on SW | none (the transaction rolled back) |
| Router's last look | `market::op_problem` (`broker.cpp:136-143`) from each router; Alpaca `write_gate` (`alpaca_trading.cpp:784-796`) and SIP rule (`:954-956`) | Orders dock message (`orders_panel.cpp:309`); the ticket shows the refusal whether it comes at once or later (DEF-01, fixed in #51) | IB: FT; Alpaca and demo: GUI (RM-10) | `order_op[place]` (`dispatched_at` NULL), `order_event[local/submitting]`, `order_event[local/rejected]` with `raw_json.message` "Not transmitted: …" |

---

## 3. Journey 3: amend (replace) and cancel an order in flight

An amend opens the ticket in amend mode from the Orders panel. Account, side, type and TIF are locked, and the quantity is
the new total (`open_amend`, `order_ticket.cpp:364-401`; `amend_draft`, `order_service.cpp:902-912`). The checks are
Journey 2's, plus the target checks and `amend.quantity` / `amend.nochange` (`order_service.cpp:481-491`).
`BrokerCapabilities::modify_keeps_id` decides the shape: IB and demo modify the same order (`ib_orders.cpp:128`), while
Alpaca replaces it with a new one (`alpaca_trading.cpp:702`).

### 3.1 Amend on a broker that keeps the id (IB, demo)

```mermaid
sequenceDiagram
    actor U as Owner
    box rgb(232,240,254) GUI thread
        participant OP as OrdersPanel
        participant TK as OrderTicket
        participant SVC as OrderService
        participant RT as IbOrderRouter
    end
    box rgb(254,243,224) StoreWriter thread
        participant SW as StoreWriter
    end
    box rgb(232,245,233) Feed thread
        participant FT as IbClient feed
    end
    participant TWS as TWS or IB Gateway

    U->>OP: A1 select a Working row, Modify…
    OP->>TK: open_ticket with amend_ref, then open_amend
    U->>TK: A2 new total quantity or limit price
    TK->>SVC: validate(amend_draft)
    U->>TK: A3 Modify…, confirm, Modify order
    TK->>SVC: submit(Confirmation)
    SVC->>SW: A4 record_op INSERT order_op amend, same order_ref, and wait
    SVC->>SVC: before_change, pending_amend, amend_waiting, state pending_replace
    SVC-)SW: order_event local/pending_replace
    SVC->>RT: A5 dispatch(OrderOp amend)
    RT->>FT: client_.post placeOrder with the same order id
    FT->>TWS: placeOrder(id, new quantity or price)
    FT--)SVC: DispatchResult sent, queued
    SVC-)SW: UPDATE order_op dispatched_at
    alt A6 accepted
        TWS-->>FT: openOrder with the amended details, orderStatus
        FT--)SVC: OrderUpdate working with details, via DataHub
        SVC->>SVC: amend_landed, request = pending_amend, state working
        SVC-)SW: order_event open_order/working with raw_json details
    else A7 refused by TWS
        TWS-->>FT: error on an acknowledged id
        FT--)SVC: OrderUpdate warning_only, change_refused
        SVC->>SVC: on_warning, undo_pending, restore_pending to before_change
        SVC-)SW: order_event error/– then local/working
        SVC->>RT: reconcile
    else A8 no acknowledgement within 10 s
        SVC->>SVC: ack_timeout, state unknown, pending_amend kept in the netting
        SVC-)SW: order_event local/unknown
    end
```

### 3.2 Amend as a replace (Alpaca)

```mermaid
sequenceDiagram
    actor U as Owner
    box rgb(232,240,254) GUI thread
        participant SVC as OrderService
        participant RT as AlpacaOrderRouter
    end
    box rgb(254,243,224) StoreWriter thread
        participant SW as StoreWriter
    end
    box rgb(232,245,233) Feed thread
        participant FT as AlpacaTradeStream
    end
    participant ALP as Alpaca

    U->>SVC: R1 submit amend Confirmation from the ticket
    SVC->>SW: record_op order_op amend, order_ref NEW, replaces_ref OLD, broker_order_id OLD id, and wait
    SVC->>SVC: R2 add_order NEW submitting, replaces OLD
    SVC->>SVC: OLD replaced_by NEW, amend_waiting, state pending_replace
    SVC-)SW: order_event NEW local/submitting, OLD local/pending_replace
    Note over SVC: the ack timer watches NEW only, see RM-6
    SVC->>RT: R3 dispatch, lane check: OLD id known, write_gate, op_problem
    RT-->>SVC: DispatchResult sent, synchronously
    RT->>ALP: PATCH /v2/orders/OLD-id with qty, limit_price, client_order_id swa-NEW
    alt R4 HTTP 200
        ALP-->>RT: the new order's record
        RT->>SVC: OLD pending_replace, NEW pending_new or new, via DataHub
        ALP-->>FT: trade_updates replaced for OLD, new for NEW
        FT--)RT: queued on_frame
        RT->>SVC: OLD replaced, final. NEW working
        SVC-)SW: order_event order_status/replaced and order_status/working
    else R5 refused, 4xx with an Alpaca code
        RT->>SVC: OLD error warning_only change_refused, NEW error/rejected
        SVC->>SVC: OLD undo_pending to before_change, NEW rejected
        SVC-)SW: OLD error/– and local/working, NEW error/rejected
    else R6 HTTP 404 for OLD
        RT->>SVC: OLD error/unknown, NEW error/rejected
        SVC->>RT: reconcile
    else R7 unclear: timeout, 5xx, 429
        RT->>ALP: GET /v2/orders:by_client_order_id swa-NEW
        ALP-->>RT: 200 record, or 404
        RT->>SVC: the record, or NEW rejected with source lookup
    end
    Note over FT,ALP: an order_replace_rejected frame acts like R5 for OLD
```

### 3.3 Cancel (all brokers)

```mermaid
sequenceDiagram
    actor U as Owner
    box rgb(232,240,254) GUI thread
        participant OP as OrdersPanel
        participant SVC as OrderService
        participant RT as IOrderRouter
    end
    box rgb(254,243,224) StoreWriter thread
        participant SW as StoreWriter
    end
    box rgb(232,245,233) Feed thread
        participant FT as FeedThread
    end
    participant BRK as Broker

    U->>OP: C1 Cancel, no dialog, or Cancel all working after Yes
    OP->>SVC: cancel(order_ref) or cancel_all_working(broker, account)
    SVC->>SVC: C2 validate Cancel, the switch and the sign-off are skipped
    SVC->>SW: record_op INSERT order_op cancel, and wait
    SVC->>SVC: before_change, pending_cancel, state pending_cancel
    SVC-)SW: order_event local/pending_cancel
    SVC->>RT: C3 dispatch cancel, no still_valid
    alt IB
        RT->>FT: client_.post cancelOrder(id), no contract lookup
        FT->>BRK: cancelOrder
    else Alpaca
        RT->>BRK: DELETE /v2/orders/id, write_gate skipped
        BRK-->>RT: 200 or 204, OrderUpdate pending_cancel
    end
    alt C4 cancelled
        BRK-->>FT: IB orderStatus Cancelled or error 202, Alpaca canceled
        FT--)SVC: OrderUpdate cancelled via DataHub
        SVC-)SW: order_event order_status/cancelled or error/cancelled
    else C5 refused
        BRK-->>FT: IB 161 or 10147 to 10149, Alpaca order_cancel_rejected or a 422
        FT--)SVC: warning_only, change_refused, refused Cancel
        SVC->>SVC: undo_pending Cancel, restore before_change
        SVC-)SW: order_event error/– then local/working
    else C6 the fill wins
        FT--)SVC: execution, then a Filled status
        SVC->>SVC: state filled, pending_cancel cleared
    else C7 no answer within 10 s
        SVC->>SVC: ack_timeout, state unknown, reconcile at once
        SVC-)SW: order_event local/unknown
    end
```

### 3.4 Steps, threads and rows

| Step | UI action / broker answer | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| A1 | Orders panel → Modify… (enabled for an own, working, non-Unknown order with no pending amend) | `OrdersPanel::update_actions` (`orders_panel.cpp:385-389`), `amend_selected` (`:401-407`) → `OrderTicket::open_amend` (`order_ticket.cpp:364-401`) | GUI | none |
| A2–A3 | New total / limit; Modify…; "Modify order" | `OrderTicket::draft` → `amend_draft` (`order_ticket.cpp:561-567`; `order_service.cpp:902-912`); target checks (`:427-462`); `amend.quantity`, `amend.nochange` (`:481-491`); `confirm`/`submit` as in Journey 1 | GUI | none |
| A4 | — | `send` (`order_service.cpp:757-763`, same `order_ref`), `record_op`; `pending_amend` and `PendingReplace` (`:793-797`) | GUI waits on SW, then posts | `order_op[amend]` (`broker_order_id` = the order's id, `replaces_ref` NULL); `order_event[local/pending_replace]` |
| A5 | — | IB: id = `broker_order_id` (`ib_orders.cpp:406`), `encode_place_order` with the same id (`:413`), contract from `with_contract` (`:447-458`; re-resolved for an order from the journal, `:262-277`) | GUI → FT → GUI | `UPDATE order_op.dispatched_at` |
| A6 | Row shows the new quantity or price, Working | `on_update`: only details that equal the amend acknowledge it (`amend_landed`, `order_service.cpp:1083-1089`; applied `:1218-1229`) | FT → GUI → SW | `order_event[open_order/working]` with `raw_json` details |
| A7 | Row back to its earlier state; warning in the tooltip | `IbOrderRouter::on_error`: acknowledged id or 161/10147-10149 → `warning_only`, `change_refused` (`ib_orders.cpp:621-624`) → `on_warning` (`order_service.cpp:1126-1149`) → `undo_pending` (`:1104-1124`) → `restore_pending` (`:1065-1079`) | FT → GUI → SW | `order_event[error/–]` (`raw_json.warning = true`), `order_event[local/working]` |
| A8 | Unknown tab and banner | `ack_timeout` (`order_service.cpp:1027-1052`); `pending_amend` keeps counting in `available_to_close` (`:356-359`) | GUI → SW | `order_event[local/unknown]` |
| R1–R2 | Modify… on an Alpaca order | `send`: `replace = Amend && !modify_keeps_id` (`order_service.cpp:754`), new ref and `replaces_ref` (`:759-761`), new `TrackedOrder` (`:774-784`), OLD `PendingReplace` (`:785-790`); ack timer on NEW only (`:821-824`); if it ends with OLD still `PendingReplace`, `ack_timeout` reconciles (`:1036-1050`, DEF-04, fixed in #53) | GUI → SW | `order_op[amend]` (`order_ref` NEW, `replaces_ref` OLD, `broker_order_id` OLD id); `order_event[local/submitting]` for NEW; `order_event[local/pending_replace]` for OLD |
| R3 | — | `AlpacaOrderRouter::amend` (`alpaca_trading.cpp:989-1056`): check (`:1001-1005`), PATCH body (`amend_body`, `:625-629`) | GUI | `UPDATE order_op.dispatched_at` |
| R4 | OLD → Replaced (Closed tab), NEW → Working | 200 publishes OLD `PendingReplace` and NEW's record (`alpaca_trading.cpp:1009-1019`); the `replaced` frame (`map_trade_event`, `:650-657`) → `on_update` keeps the link set at send (`order_service.cpp:1262-1265`) | GUI; frames FT → GUI | `order_event[order_status/pending_replace]`, `[order_status/replaced]` for OLD; `[order_status/working]` for NEW |
| R5 | OLD back to Working, NEW Rejected | `alpaca_trading.cpp:1031-1044` (or the `order_replace_rejected` frame, `:639-648`) → `on_warning` → `undo_pending` (OLD); NEW `Rejected` (`order_service.cpp:1269-1271` undoes OLD if it is still pending) | GUI → SW | OLD `order_event[error/–]`, `[local/working]`; NEW `order_event[error/rejected]` |
| R6 | OLD Unknown, NEW Rejected | `alpaca_trading.cpp:1021-1029`; `on_update` reconciles after an error that leaves Unknown (`order_service.cpp:1281-1287`) | GUI → SW | OLD `order_event[error/unknown]`; NEW `order_event[error/rejected]` |
| R7 | — | `lookup` (`alpaca_trading.cpp:897-924`), 404 → NEW `Rejected` with source `lookup` (`:1048-1053`) (DOC-01) | GUI → SW | NEW `order_event[lookup/rejected]` or the record's state |
| C1 | Cancel (enabled once the broker has identified an own order: `TrackedOrder::cancellable`, `order_service.cpp:137-141`) or Cancel all working (asks Yes/No) | `orders_panel.cpp:389`, `cancel_selected` (`:409-416`), `cancel_all` (`:418-431`) → `OrderService::cancel` (`order_service.cpp:675-696`) / `cancel_all_working` (`:698-706`). DEF-06, fixed in #51 | GUI | none |
| C2 | — | `validate_order` with `for_cancel` (`order_service.cpp:409`, `:465-477`); `send` cancel branch (`:798-802`); `transmit_check` returns no check for a cancel (`:710`) | GUI waits on SW, then posts | `order_op[cancel]`; `order_event[local/pending_cancel]` |
| C3 | — | IB: `encode_cancel_order(id)` (`ib_orders.cpp:412`), no contract (`:441-446`). Alpaca: DELETE (`alpaca_trading.cpp:1058-1100`), check skips `write_gate` (`:1068-1071`, decision 0011); 200/204 → `PendingCancel` (`:1075-1081`) | IB GUI → FT; Alpaca GUI | `UPDATE order_op.dispatched_at`; Alpaca adds `order_event[order_status/pending_cancel]` |
| C4 | Row → Cancelled (Closed tab) | IB `map_status` Cancelled/ApiCancelled (`ib_orders.cpp:162`), 202 (`:617-618`); Alpaca `canceled`/`expired` (`alpaca_trading.cpp:592`) | FT → GUI → SW | `order_event[order_status/cancelled]` or `[error/cancelled]` |
| C5 | Row back to Working; warning | IB 161/10147-10149 → `Refused::Cancel` (`ib_orders.cpp:621-624`); Alpaca `order_cancel_rejected` (`alpaca_trading.cpp:639-648`) or 422 (`:1089-1097`) → `undo_pending(Cancel)` (`order_service.cpp:1111-1112`) | FT/GUI → GUI → SW | `order_event[error/–]`, `order_event[local/working]` |
| C6 | Row → Filled | `on_execution` doesn't move a pending order (`order_service.cpp:1347`); the broker's Filled status does (`:1273-1276`) | FT → GUI → SW | `order_event[execution]`, `[order_status/filled]` |
| C7 | Unknown; the app asks the broker at once | `ack_timeout` with `cancel_unconfirmed` (`order_service.cpp:1034-1050`); Alpaca 404 → Unknown and lookup (`alpaca_trading.cpp:1082-1088`) | GUI → SW | `order_event[local/unknown]` (Alpaca 404: `[error/unknown]`) |

---

## 4. Journey 4: rejection by the broker, and orders from outside the app

### 4.1 (a) Passes the local checks, `order_op` committed, then the broker refuses

```mermaid
sequenceDiagram
    box rgb(232,240,254) GUI thread
        participant SVC as OrderService
        participant RT as Router
    end
    box rgb(254,243,224) StoreWriter thread
        participant SW as StoreWriter
    end
    box rgb(232,245,233) Feed thread
        participant FT as FeedThread
    end
    participant BRK as Broker

    Note over SVC,SW: Journey 1 S8 to S13 ran: order_op place committed and dispatched, state submitting
    alt X1 IB error 201 before any status for the id
        BRK-->>FT: error(id, 201)
        FT--)SVC: OrderUpdate rejected, source error, via DataHub
        SVC->>SVC: rejected, final_from_error, stop_ack_timer
        SVC-)SW: order_event error/rejected
        Note over SVC: later broker evidence outranks it: fold_state
    else X2 IB error on an acknowledged id
        BRK-->>FT: error(id, code)
        FT--)SVC: warning_only, change_refused
        SVC->>SVC: on_warning, the order stays as it was, reconcile
        SVC-)SW: order_event error/–
    else X3 IB other error before the acknowledgement
        FT--)SVC: OrderUpdate unknown, source error
        SVC->>SVC: unknown, reconcile
        SVC-)SW: order_event error/unknown
    else X4 Alpaca 4xx with an Alpaca code on the POST
        BRK-->>RT: 403 or 422
        RT->>SVC: OrderUpdate rejected, source error
        SVC-)SW: order_event error/rejected
    else X5 Alpaca rejected event on the stream
        BRK-->>FT: trade_updates rejected
        FT--)RT: queued on_frame
        RT->>SVC: OrderUpdate rejected, source order_status
        SVC-)SW: order_event order_status/rejected
    else X6 Alpaca unclear answer: timeout, 5xx, 429
        RT->>SVC: OrderUpdate unknown, source local
        RT->>BRK: GET /v2/orders:by_client_order_id swa-ref
        alt found
            BRK-->>RT: the record, its state applies
        else 404
            RT->>SVC: unknown, local, not resent
        end
    end
```

| Step | Broker answer | Code path | Thread | `user2.db` rows (after `order_op[place]`, `order_event[local/submitting]`, `dispatched_at`) |
|---|---|---|---|---|
| X1 | IB 201 before IB reported on the order | `on_error`: id not in `acked_` and class `OrderRejected` → `Rejected` (`ib_orders.cpp:625-626`); `on_update` sets `final_from_error` (`order_service.cpp:1277`) and stops the timer (`:1290-1291`). Later working or filled evidence outranks it (`fold_state`, `journal.cpp:43-52`; `order_service.cpp:1186-1195`) | FT → GUI → SW | `order_event[error/rejected]` |
| X2 | IB error after the acknowledgement | `acked_` (`ib_orders.cpp:468-471`, `:537-541`) → `warning_only`, `change_refused` (`:621-624`) → `on_warning` (`order_service.cpp:1126-1149`), reconcile (`:1144-1148`). A Rejected from an error on an order with a `perm_ref` becomes Unknown instead (`:1204-1216`) | FT → GUI → SW | `order_event[error/–]` (`raw_json.warning`) |
| X2a | IB rejected the order after the acknowledgement: the completed orders say "Rejected by System" | `IbOrderRouter::map_completed` → `Rejected` with IB's reason; the form that sent it says so (`ui::sent_problem`) | FT → GUI → SW | `order_event[completed_order/rejected]` |
| X3 | IB: any other error before the acknowledgement | `Unknown` with "may still be working" (`ib_orders.cpp:627-631`); `on_update` reconciles (`order_service.cpp:1281-1287`) | FT → GUI → SW | `order_event[error/unknown]` |
| X4 | Alpaca refuses the POST | `parse_error(...).definite()` → `Rejected`, source `error` (`alpaca_trading.cpp:970-977`) | GUI → SW | `order_event[error/rejected]` |
| X5 | Alpaca rejects later | `state_for_status("rejected")` (`alpaca_trading.cpp:593`), source `order_status` (`:654`); not from an error, so it is final | FT → GUI → SW | `order_event[order_status/rejected]` |
| X6 | No clear answer | `Unknown`, source `local` (`alpaca_trading.cpp:979-985`) → `lookup` (`:897-924`); 404 leaves it Unknown, "not resent" (`:909-921`). It blocks a like order through `unknown.duplicate` (`order_service.cpp:581-587`) until Mark resolved (`:1393-1401`) | GUI → SW | `order_event[local/unknown]`, then the record's state or a second `[local/unknown]` |
| X7 | The app stops between commit and transmit | Restart: `OrderJournal::load` (`journal.cpp:284-409`) → `load_journal` (`order_service.cpp:1419-1432`) → `from_journal` (`:1449-1483`): not final → Unknown (`:1469-1482`); `maybe_sent` when `dispatched_at` is NULL; then reconcile on connect (`:306-312`) | GUI waits on SW (`flush`) RM-2 | none new until the broker answers |

### 4.2 (b) An order placed by hand in TWS

```mermaid
sequenceDiagram
    actor U as Owner
    participant TWS as TWS manual order
    box rgb(232,245,233) Feed thread
        participant FT as IbClient feed and IbAccount callbacks
    end
    box rgb(232,240,254) GUI thread
        participant RT as IbOrderRouter
        participant HUB as DataHub
        participant SVC as OrderService
        participant OP as OrdersPanel
        participant PF as PortfolioPanel
    end
    box rgb(254,243,224) StoreWriter thread
        participant SW as StoreWriter
    end

    U->>TWS: M1 places a stock order in TWS
    TWS-->>FT: position and account updates, live
    FT->>HUB: IbAccount publishes PositionsTopic
    HUB--)PF: Positions tab follows
    HUB--)SVC: holdings fingerprint changed, epoch bumped
    Note over SVC: the order itself is not seen yet, the app does not call reqAutoOpenOrders
    U->>OP: M2 opens the Orders panel, Refresh, Check again, or a reconnect
    OP->>SVC: reconcile
    SVC->>RT: reconcile(done)
    RT->>FT: reqAllOpenOrders, reqCompletedOrders, reqExecutions
    TWS-->>FT: openOrder: client 0, order id 0, permId, no orderRef
    FT--)RT: on_open_order, app_owned false, details
    RT->>HUB: publish OrdersTopic
    HUB--)SVC: M3 on_update, match finds nothing
    SVC->>SVC: new TrackedOrder ext:ib:permId, app_owned false
    SVC-)SW: order_event open_order/working, raw_json.outside true
    TWS-->>FT: execDetails as a reply, received = 0
    FT->>HUB: IbAccount::on_execution publishes ExecutionsTopic
    HUB--)SVC: M4 on_execution, match by perm_ref
    SVC->>SVC: fold with the execution, filled
    SVC-)SW: order_event execution, no outside marker
    SVC-->>OP: M5 row, Source outside the app, Amend and Cancel disabled
    SVC-->>PF: Transactions through executions_of
    Note over SVC: a working outside order on the closing side counts in available_to_close
    Note over SW: after a restart load skips ext events, the order comes back from reconcile
```

| Step | What happens | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| M1 | TWS changes the position; the Portfolio follows at once | `IbAccount` publishes `PositionsTopic` (`ib_account.cpp:300`); `OrderService` fingerprints holdings and bumps the epoch (`order_service.cpp:220-226`) | FT → GUI | none |
| M2 | The order appears only after a reconcile: connect (`order_service.cpp:306-312`), Orders panel shown (`orders_panel.cpp:462-466`), Refresh (`:280-284`), Check again (`:285-290`), or after an error or warning. Intended for v1 (the owner's decision on Q-2 in the findings) | `IbOrderRouter::reconcile` (`ib_orders.cpp:639-671`) | GUI → FT | none |
| M3 | A read-only row: Source "outside the app" | `on_open_order`: `mine = own(client_id) && !order_ref.isEmpty()` (`ib_orders.cpp:543`); `OrderService::on_update`: `match` (`order_service.cpp:943-960`) finds nothing (an app-owned report would first be read back from the journal, `restore`, `:1152`, `:1434-1447`: DEF-08, fixed in #53) → `ext:ib:<permId>`, `app_owned = false` (`:1153-1168`), `apply_outside_details` (`:1093-1100`, `:1176`) | FT → GUI → SW | `order_event[open_order/<state>]`, `raw_json.outside = true` (`journal.cpp:209`) |
| M4 | Filled and Avg fill | `IbAccount::on_execution`: a reply has `req_id != -1`, so `received` stays 0 (`ib_account.cpp:583-588`); `on_execution` matches by `perm_ref` (`order_service.cpp:949`), folds (`:1347-1355`) | FT → GUI → SW | `order_event[execution]` and `[commission]`, without `raw_json.outside` RM-9 |
| M5 | Amend and Cancel disabled; Cancel all working skips it; Portfolio Transactions lists the fill | `update_actions` requires `app_owned` (`orders_panel.cpp:387`); `validate_order` refuses `order.outside` (`order_service.cpp:433-436`); `cancel_all_working` (`:701`); `executions_of` (`:1489-1495`) through `set_executions_source` (`main.cpp:316`). An outside order TWS reports as Unknown (`Inactive`) is listed read-only: not in the Unknown count (`track_unknown`, `:929-936`) and not resolvable (`mark_resolved`, `:1393-1401`; DEF-09, fixed in #53) | GUI | none |
| M6 | Netting | `available_to_close` has no `app_owned` filter (`order_service.cpp:349-360`), so a working outside order on the closing side is held back. Test: "covered closes count working, pending and Unknown closes and skip the size limits", section "a working close entered outside the app counts too" (`tests/app/test_trading.cpp:118`; RM-7, DOC-10) | GUI | none |
| M7 | Restart | `OrderJournal::load` reads events only for refs with an `order_op` row (`journal.cpp:328-332`, `:349`); the order returns from the next reconcile | GUI waits on SW | none |

**Alpaca.** An order entered in Alpaca's own app arrives on `trade_updates` with a client id that is not `swa-<uuid>`.
`is_app_order_ref` (`alpaca_trading.cpp:604-606`) is false, so `update_from` sets `app_owned = false` (`:546`) and
`OrderService::on_update` makes `ext:alpaca:<order id>`. Alpaca's stream reports every order on the account, so these appear
live, unlike TWS orders. Test: "a stream order the app didn't place is an outside order, read-only"
(`tests/app/test_alpaca_trading.cpp:1099`).

---

## 5. Journey 5: the master state machine

States are `market::OrderState` (`broker.hpp:119-122`), stored as `order_state_key` (`broker.cpp:96`). Final states are
`order_state_terminal` (`broker.cpp:104-107`). The edge labels are the ids in the table below.

```mermaid
stateDiagram-v2
    direction TB
    [*] --> draft : T01 ticket opened
    draft --> previewed : T02 Preview
    draft --> submitting : T03 Place order, OrderOp place
    previewed --> submitting : T03 Place order
    submitting --> rejected : T04 router refused, T07 broker rejected
    submitting --> working : T05 broker acknowledged
    submitting --> partially_filled : T06 execution or status
    submitting --> filled : T06 execution or status
    submitting --> unknown : T08 no ack, pre-ack error, unclear, restart
    working --> partially_filled : T09 execution or status
    working --> filled : T10 execution or status
    partially_filled --> filled : T10 execution or status
    working --> pending_replace : T11 OrderOp amend
    partially_filled --> pending_replace : T11 OrderOp amend
    pending_replace --> working : T12 amend landed or refused
    pending_replace --> partially_filled : T12 refused, back to before_change
    pending_replace --> replaced : T13 broker replaced
    pending_replace --> pending_cancel : T14 OrderOp cancel
    working --> pending_cancel : T15 OrderOp cancel
    partially_filled --> pending_cancel : T15 OrderOp cancel
    pending_cancel --> cancelled : T16 broker cancelled
    pending_cancel --> working : T17 cancel refused
    pending_cancel --> partially_filled : T17 cancel refused
    pending_cancel --> filled : T18 the fill wins
    pending_replace --> filled : T18 final status while pending
    pending_replace --> unknown : T19 no ack, Alpaca 404
    pending_cancel --> unknown : T19 no ack, Alpaca 404
    working --> unknown : T20 error on an acked order, Inactive
    unknown --> working : T21 reconcile evidence
    unknown --> partially_filled : T21
    unknown --> filled : T21
    unknown --> cancelled : T21
    unknown --> rejected : T21
    rejected --> unknown : T22 error-only reject outranked
    working --> cancelled : T23 broker cancelled or expired
    working --> rejected : T24 broker rejected after the ack
    filled --> [*]
    cancelled --> [*]
    rejected --> [*]
    replaced --> [*]
    note right of previewed
        draft and previewed are UI-only.
        No TrackedOrder or order_event takes them.
    end note
    note left of unknown
        T25 Mark resolved keeps unknown.
        T26 a restart turns every non-final state into unknown.
    end note
```

| Edge | Trigger (UI action, `OrderOp`, or broker `OrderEvent`) | Code | Row written |
|---|---|---|---|
| T01 | Ticket opened; a `Draft` is built from its fields | `OrderTicket::draft` (`order_ticket.cpp:559-581`); `orders::Draft` (`order_service.hpp:48-52`); `TrackedOrder::state` defaults to Draft (`order_service.hpp:82`) but every constructor path overrides it | none |
| T02 | Preview button (IB, demo) | `OrderTicket::on_preview` (`order_ticket.cpp:698-727`) → `OrderService::preview` (`order_service.cpp:879-900`). Nothing sets `OrderState::Previewed` (DOC-05) | none |
| T03 | Place order → `OrderOp::Place` committed | `OrderService::send` (`order_service.cpp:774-792`) | `order_op[place]`, `order_event[local/submitting]` |
| T04 | Router refused before the transmit | Dispatch callback (`order_service.cpp:848-851`) | `order_event[local/rejected]` |
| T05 | IB `PreSubmitted`/`Submitted` (`ib_orders.cpp:160`); Alpaca `new`/`accepted` (`alpaca_trading.cpp:588`); demo `publish_order` | `on_update` (`order_service.cpp:1273`). A Submitting report for a dispatched order keeps the state (`:1266`) | `order_event[order_status` or `open_order/working]` |
| T06 | An execution before the acknowledgement, or a filled status (market orders) | `on_execution` fold (`order_service.cpp:1347-1355`); `on_update` (`:1273`) | `order_event[execution]` (RM-4: no state row for an execution) |
| T07 | IB 201 before the ack (`ib_orders.cpp:625-626`); Alpaca 4xx (`alpaca_trading.cpp:970-977`) or `rejected` (`:593`) | `on_update` (`order_service.cpp:1273-1277`) | `order_event[error/rejected]` or `[order_status/rejected]` |
| T08 | No ack in 10 s (`order_service.cpp:1027-1052`); IB pre-ack error (`ib_orders.cpp:627-631`); Alpaca unclear reply (`alpaca_trading.cpp:979-985`); restart (`order_service.cpp:1469-1482`) | `ack_timeout`, `on_update`, `from_journal` | `order_event[local/unknown]` or `[error/unknown]`; restart writes nothing |
| T09 | Partial execution, or IB `Submitted` with filled > 0 (`ib_orders.cpp:160`), Alpaca `partial_fill` (`alpaca_trading.cpp:590`) | `on_execution` (`order_service.cpp:1350-1354`); `on_update` | `order_event[execution]`, `[order_status/partially_filled]` |
| T10 | Executions reach the quantity, or a Filled status | `on_execution` (`order_service.cpp:1350`); IB `Filled` (`ib_orders.cpp:163`); Alpaca `fill` (`alpaca_trading.cpp:591`) | `order_event[execution]`, `[order_status/filled]` |
| T11 | Modify… → `OrderOp::Amend` | `send` (`order_service.cpp:793-797`; replace `:785-790`); Alpaca's `pending_replace` echo (`alpaca_trading.cpp:595`, `:1015`) | `order_op[amend]`, `order_event[local/pending_replace]` |
| T12 | Details equal the amend (`amend_landed`, `order_service.cpp:1083-1089`, `:1218-1229`); or the change is refused: IB (`ib_orders.cpp:621-624`), Alpaca (`alpaca_trading.cpp:639-648`, `:1031-1044`), a rejected replacement (`order_service.cpp:1269-1271`), a refused dispatch (`:852-865`) | `undo_pending` (`order_service.cpp:1104-1124`) → `restore_pending` (`:1065-1079`) → `settled_state` (`:1054-1058`) | `order_event[open_order/working]`, or `[error/–]` then `[local/<before_change>]` |
| T13 | Alpaca `replaced` (`alpaca_trading.cpp:594`, `:657`); demo replace mode (`demo_broker.cpp:189`) | `on_update` (`order_service.cpp:1262-1265`, `:1273`) | `order_event[order_status/replaced]` |
| T14 | Cancel while an amend waits | `send` cancel branch (`order_service.cpp:798-801`); the amend stays in `pending_amend` | `order_op[cancel]`, `order_event[local/pending_cancel]` |
| T15 | Cancel → `OrderOp::Cancel`; Alpaca 200/204 echo (`alpaca_trading.cpp:1075-1081`); IB `PendingCancel` (`ib_orders.cpp:161`) | `send` (`order_service.cpp:798-802`) | `order_op[cancel]`, `order_event[local/pending_cancel]` |
| T16 | IB `Cancelled`/`ApiCancelled` (`ib_orders.cpp:162`) or 202 (`:617-618`); Alpaca `canceled`/`expired` (`alpaca_trading.cpp:592`) | `on_update` (`order_service.cpp:1273-1276`) | `order_event[order_status/cancelled]` or `[error/cancelled]` |
| T17 | IB 161/10147-10149; Alpaca `order_cancel_rejected` or 422 | `on_warning` → `undo_pending(Cancel)` (`order_service.cpp:1111-1112`) | `order_event[error/–]`, `[local/<before_change>]` |
| T18 | A final status while a change is pending | `on_update`: a final state clears `pending_amend` (`order_service.cpp:1230-1232`, `:1249-1250`); the flags reset (`:1276`). `on_execution` alone doesn't move a pending order (`:1347`) | `order_event[order_status/filled]` |
| T19 | No ack in 10 s (`order_service.cpp:1031-1049`; a cancel reconciles at once, `:1050`); Alpaca 404 on the cancel or the amend (`alpaca_trading.cpp:1082-1087`, `:1021-1024`) | `ack_timeout`, `on_update` | `order_event[local/unknown]` or `[error/unknown]` |
| T20 | An error on an acknowledged order that names Rejected (`order_service.cpp:1204-1216`); IB `Inactive` (`ib_orders.cpp:164-166`); Alpaca `done_for_day`, `held`, `suspended`, … (`alpaca_trading.cpp:597`) | `on_update` | `order_event[local/unknown]`, `[order_status/unknown]` |
| T21 | Reconcile publishes what the broker says; Unknown is not final, so any state applies | `OrderService::reconcile` (`order_service.cpp:1367-1386`); router reconciles (`ib_orders.cpp:639-671`, `alpaca_trading.cpp:1108-1219`, `demo_broker.cpp:240-249`). A report that repeats a settled order exactly, or an execution the order already holds, is not journaled or applied (`is_echo`; PERF-02 and DEF-05, fixed in #52); Alpaca publishes its fills after the order records (DEF-07, fixed in #53) | `order_event[open_order/…]`, `[completed_order/…]`, `[execution]` for what changed |
| T22 | Working or filled evidence, or a cancel, after a Rejected that only an error said | `fold_state` and `apply_fills` (`src/trading/order_state.cpp`), called by `on_update` and `on_execution`. An error's Rejected on an order that has fills never stays (0021 O6) | the evidence's row |
| T23 | The broker ends the order without a cancel from the app (Alpaca `expired`, a TWS cancel) | `on_update` (`order_service.cpp:1273`) | `order_event[order_status/cancelled]` |
| T24 | Alpaca `rejected` after `new` | `on_update` (`order_service.cpp:1273-1277`) | `order_event[order_status/rejected]` |
| T25 | Mark resolved… (Unknown tab, asks Yes/No) | `OrdersPanel::mark_resolved_selected` (`orders_panel.cpp:433-444`) → `OrderService::mark_resolved` (`order_service.cpp:1393-1401`): the app's own orders only (DEF-09, fixed in #53); state stays Unknown, `resolved = true` | `order_event[local/unknown]` with `broker_status = resolved` |
| T26 | Restart: the journal is replayed | `OrderJournal::load` (`journal.cpp:284-409`) folds the status events; `load_journal` (`order_service.cpp:1419-1432`) reads every order of the current year and every unfinished one (DEF-03, fixed in #54); `from_journal` (`:1449-1483`) maps every non-final state to Unknown (`:1469-1482`) | none |

A late status after a final one is written to the journal and changes nothing (`fold_state`, `src/trading/order_state.cpp`;
`order_service.cpp:1186-1192`). The `order_current` view, which kept the last reported status
instead, is gone (`RUNTIME_MODEL.md` §4.4(b)).

---

## 6. Tests that pin these journeys

| Journey | Tests |
|---|---|
| 1 | "an order is recorded in the journal before it is sent, then works and fills" (`tests/app/test_trading.cpp:15`); "a demo order goes from the ticket through preview and confirmation to a fill, then closes" (`test_trading_ui.cpp:287`); "a place is posted with its fields and client order id, and acknowledged under the app's ref" (`test_alpaca_trading.cpp:950`); "IB orders resolve, place, amend and cancel against TWS" (`test_ib_orders.cpp:279`) |
| 2 | "validate refuses what the account, the broker or the contract does not allow" (`test_trading.cpp:34`); "a live market order needs a fresh real-time quote; a paper one may use an estimate" (`:80`); "nothing is sent when anything changed between the confirmation and the dispatch" (`:214`); "a router that refuses before the transmit leaves nothing working" (`:388`); "the ticket acknowledges warnings and links refusals to Settings → Trading" (`test_trading_ui.cpp:394`); "a place waits for the trade-updates stream; the refusal starts the stream" (`test_alpaca_trading.cpp:1352`) |
| 3 | "an amend keeps the order id; the new total must exceed what has filled" (`test_trading.cpp:263`); "on a broker that replaces, an amend makes a new order and the old one is Replaced" (`:294`); "an amend the broker refuses leaves the order working, in the journal and after a restart" (`:618`); "a refused cancel puts the order back, and a warning on a working order reconciles" (`:653`); "an amend refused by Alpaca also rejects its replacement order" (`test_alpaca_trading.cpp:1365`); "a cancel the broker doesn't confirm is checked with the broker at once" (`test_trading_fixes.cpp:790`) |
| 4 | "an error alone doesn't end an order the broker acknowledged; before the acknowledgement it does" (`test_trading_fixes.cpp:161`); "a refusal from Alpaca rejects the order at once, with its reason, and nothing is resent" (`test_alpaca_trading.cpp:986`); "an unclear answer to a place is looked up by client order id, never resent" (`:973`); "cancel all working cancels only the app's orders in the chosen account" (`test_trading.cpp:314`); "an outside order's row follows every update's details" (`:883`) |
| 5 | "every order state has a journal key that reads back, and a label" (`test_trading_fixes.cpp:511`); "an error's Rejected gives way to the broker's own evidence, also after a restart" (`test_trading.cpp:677`); "a late status after a final one doesn't reload as Unknown" (`:738`); "the journal reports an order's state as the app holds it, also after a late status" (`:1245`) |
| 7 | "Quick Trade buys exactly what it showed when BUY was pressed"; "Quick Trade sends the quantity and the price as typed, before the boxes have taken them"; "a new underlying or a lost account while Quick Trade's confirmation is open closes it and sends nothing"; "Quick Trade sells only what is held"; "Quick Trade's sell nets pending, Unknown and late-filled sells through the order service"; "after a reconnect Quick Trade's sell waits for a position list of the new connection"; "a close confirmed by Quick Trade is refused at the router's last look when the position or the orders change"; "Enter, the wheel and a double-click never send from Quick Trade" (`tests/app/test_trading_ui.cpp`, `[quicktrade]`) |
| 6 | "the Charts and Trade history switch shows one view at a time, from the toolbar, the View menu and the shortcuts" and "a chart keeps its live demand while the Trade history view is shown" (`tests/app/test_trades_ui.cpp`); "the page holds a service lease only while its view is shown"; "the account box lists each account with its PAPER or LIVE badge, and has no All entry"; "clicking a day selects it and lists its trades"; "the day table lists a day's trades under its title, with the open date of a trade opened on an earlier day"; "the trade history page keeps the GUI thread free under the load while the service rebuilds 20,000 fills" (`[perf]`) |
| 10 | "the watchlist's chart is off until switched on, and then shows the current row's symbol"; "ten row changes within 100 ms open one series and attach the indicators once, for the last row"; "a 200-row watchlist arrowed through at key-repeat speed opens one series and attaches the indicators once, at the end"; "the watchlist's chart never shows trades or bracket orders"; "the default setup is read when the chart is switched on and on each save, never on a row change; a save or a script reload re-attaches"; "the watchlist's chart asks for Chart priority only while on screen and Live is on"; "hidden for a while, then shown again, the watchlist's chart fetches the bars it missed"; "the watchlist's chart is kept across a workspace save and restore, and finds its row by symbol"; "every layout preset and the narrowest side column keep the chart within its clamp"; "the watchlist's chart, with five indicators, keeps the GUI thread free under the load while the list is arrowed through" (`[perf]`) (`tests/app/test_watchlist_chart.cpp`, `[watchlist][chart]`) |

---

## 7. Divergences from `RUNTIME_MODEL.md`

This table records `RUNTIME_MODEL.md` against the code at `64dd520`, with that commit's line numbers. Each item is now fixed
or the model corrected (last column); the journeys above cite `43f12e1`.

| Flag | `RUNTIME_MODEL.md` says | The code at `64dd520` | Journeys | Status |
|---|---|---|---|---|
| RM-1 | "Line numbers refer to `7c90276`." | `64dd520` moved `order_service.cpp` and `broker.hpp`. Current lines for the citations the journeys use: `set_state` 904→**895**; `on_update` 1055→**1046**; `on_execution` 1190→**1187**; `transmit_check` 648-670→**637-660**; `order()` 851→**840**; replace link 727→**716** and 1163→**1155**; `arm_ack_timer` 922→**913**; `ack_timeout` 938→**929**; `undo_pending` 1008→**999**; fold in `on_execution` 1229→**1234**; fold in `on_update` 1090→**1081**; `quote` 306/312→**307/313**; `current_request` 1288→**1293**; `load_journal` 1299→**1304**; `executions_of` 1348→**1353**. `broker.hpp`: `OrderOp` 185→**188** (`request` **192**, `replaces_ref` **198**, `deadline` **201**, `still_valid` **205**); `OrderUpdate` 135→**138** (`app_owned` **147**, `refused` **158**); `OrderRequest::order_ref` 169→**172**; `Execution` 94→**97**; `PositionList` 82→**85**; `MarketQuote` 229→**232**; `AccountSummary` 250→**253**; `AccountSummaryTopic::key` 265→**268**; `IOrderRouter::reconcile` 312→**324** (DOC-06) | all | Resolved in #54: `RUNTIME_MODEL.md` cites `43f12e1` (DOC-06) |
| RM-2 | §3: `record_op` is "the one blocking call" on the GUI thread. | `OrderJournal::load` calls `flush()` (`journal.cpp:285`), and so do `current` (through `load`, `:402`) and `op_count` (`:414`); `flush()` is `StoreWriter::run` (`journal.cpp:422`, `stores.cpp:158`). `load` runs in the `OrderService` constructor (`order_service.cpp:101`) and on "Show earlier orders" (`:1288-1291`) (DOC-07) | 4 (X7), 5 (T26) | Resolved in #54 (DOC-07) |
| RM-3 | §2: only `set_state`, `on_update` and `on_execution` mutate `TrackedOrder`. | Also `send` (`order_service.cpp:703-737`), the dispatch callback (`:765-797`), `ack_timeout` (`:939-940`), `undo_pending`/`restore_pending`/`clear_pending_amend`, `on_warning`, `mark_resolved` (`:1274-1275`), the reconcile callback (`:1257-1258`), `set_env` (`:112-115`) and `load_journal`. All are `OrderService` members on the GUI thread, so the ownership rule holds; the list is incomplete (DOC-08) | 1 (S10-S13), 3 | Resolved in #54 (DOC-08) |
| RM-4 | §2.1, D7: the state after a restart equals the running app's; `on_execution`'s fill transition goes through `fold_state`. | `on_execution` folds executions into PartiallyFilled or Filled (`order_service.cpp:1229-1237`) but writes no state event. `OrderJournal::load` folds executions only to lift an error's Rejected (`journal.cpp:388-392`). An order filled by executions alone replays as its last status, so `OrderJournal::current` disagrees with the app and a restart shows Unknown (DEF-02) | 1 (S17), 5 (T06, T09, T10) | Fixed in #51: `on_execution` journals the state its executions reach (DEF-02) |
| RM-5 | D2: "the Transactions tab now also shows this year's executions loaded from the journal at start". | `load_journal(true)` reads the whole year (`order_service.cpp:1307`) and then drops finished orders not updated for 3 days (`kKeepFinishedMs`, `:29`, `:1329-1331`), with their executions (DEF-03) | 4 (M5), 5 (T26) | Fixed in #54: a restart keeps the year (DEF-03) |
| RM-6 | §4.2: a pending change is carried in memory "with an ack timer". | On a replacing broker the ack timer watches the new order only (`order_service.cpp:756-759`). The old order's `PendingReplace` has no timer of its own and waits for the replacement's events or a reconcile (DEF-04) | 3 (R2) | Fixed in #53: the replacement's timeout reconciles (DEF-04) |
| RM-7 | §4.1, Open: outside orders "probably count" in `available_to_close`. | They count: the loop has no `app_owned` filter (`order_service.cpp:286-297`). Settled by reading; no test yet (DOC-10) | 4 (M6) | Resolved in #54: tested, §4.1 closed (DOC-10) |
| RM-8 | D6: `payload_json` is "bound by `payload_hash`". | The hash is computed at confirm over the draft (for a place, before its `order_ref` exists: `order_service.cpp:561`, `:598`), while `payload_json` carries the new `order_ref` and `replaces_ref` (`journal.cpp:171-175`). The hash can't be recomputed from the row (DOC-03) | 1 (S9) | Resolved in #54 (DOC-03) |
| RM-9 | §1: "`app_owned = false` is written to `raw_json.outside`". | True for status events (`journal.cpp:209`). Executions of outside orders are written without it (`journal.cpp:244-247`); only the `ext:` prefix of `order_ref` marks them (DOC-04) | 4 (M4) | Resolved in #54 (DOC-04) |
| RM-10 | §3: the feed thread runs "the router write closures … the `still_valid` check"; §2: "the router's feed thread receives a copy" of the in-flight `OrderOp`. | True for IB. Alpaca's lane runs the check and holds the op on the GUI thread (`alpaca_trading.cpp:195-216`, `:950-959`); the demo checks synchronously (`demo_broker.cpp:140-145`). §2.1's list of publish sites omits Alpaca's `publish_update`/`publish_execution` (`alpaca_trading.cpp:889`, `:891`; the A3 row covers them) | 1 (S12), 2 (§2.2) | Resolved in #54: §2 and §3 name each router's thread |

---

## 8. Journey 6: review the trade history

Read-only: nothing here writes a store or reaches the order path (decision 0015). The page reads the journal's fills
through `trades::TradeHistoryService`, which `main.cpp` builds over `OrderJournal::read_fills`.

### 8.1 Sequence

```mermaid
sequenceDiagram
    actor U as Owner
    box rgb(232,240,254) GUI thread
        participant MW as MainWindow
        participant PG as TradeHistoryPanel
        participant SVC as TradeHistoryService
        participant JRN as OrderJournal
        participant CH as ChartWindow
    end
    box rgb(243,232,253) Thread pool
        participant WK as rebuild worker
    end

    U->>MW: T1 View → Trade history (Ctrl+2)
    MW->>PG: show_view: the stack shows the page, the dock workspace is hidden
    Note over CH: charts keep their live demand (shown in their workspace); other panels release theirs
    PG->>SVC: T2 showEvent: lease()
    loop T3 chunks of 5,000 rows, one per event-loop turn
        SVC->>JRN: read_fills(after id, limit)
        JRN-->>SVC: FillRow list
    end
    alt 5,000 rows or more
        SVC-)WK: compute(): normalise, build_trades, the account list
        WK--)SVC: Trades (by generation)
    else fewer
        SVC->>SVC: build_trades on the GUI thread
    end
    SVC-->>PG: changed(): the boxes refill, cards, calendar, charts and day table
    U->>PG: T4 a year button, the Account box
    PG->>SVC: results(selection), month_grid, closing_between
    U->>PG: T5 a day on the calendar
    PG->>SVC: closing_between(day, day): the day table
    U->>PG: T6 hover a trade's cells (Contract, Fees, Net)
    U->>MW: T7 View → Charts (Ctrl+1)
    MW->>PG: hideEvent: the lease is released; a read under way finishes, later executions only mark the service dirty
```

### 8.2 Steps, threads and rows

| Step | UI action | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| T1 | View → Trade history, the toolbar's Trade history button or Ctrl+2 (`--trade-history` at start) | `MainWindow::show_view` (`main_window.cpp`): a `QStackedWidget` page swap; `ChartWindow::shown_in_workspace` keeps a chart's demand behind the page | GUI | none |
| T2 | "Reading fills…" | `TradeHistoryPanel::showEvent` → `TradeHistoryService::lease` (`trade_history.{hpp,cpp}`): the first lease activates the service | GUI | none |
| T3 | The page fills in | `read_step` → `OrderJournal::read_fills` (`journal.cpp`, under the user store's mutex after `flush()`), then `rebuild` (a worker from 5,000 rows, one at a time, the latest generation wins) | GUI; the worker for large journals | read only: `order_event` (execution, commission), `order_op` |
| T4 | Year (YTD, 2025, 2024), month, account (PAPER / LIVE badge, live first: D2), ticker, Options / Stocks / All | `TradeHistoryPanel::emit_changed` → `refresh_sections`: `results(selection)` (cached per selection until the next rebuild) | GUI | none |
| T5 | A day, or a weekly total, on the calendar | `PnlCalendar::activate` → `show_day` / `show_week` → `refresh_day` → `closing_between` | GUI | none |
| T6 | A trade's tooltips: the OCC symbol, Expired or Check, Gross and Fees | `DayTradesModel::tool_tip` | GUI | none |
| T7 | View → Charts or Ctrl+1 | `show_view`; `TradeHistoryPanel::hideEvent` releases the lease (a chart's Trades layer may still hold one: 0016). A read already under way runs to its end and rebuilds; executions after that only mark the service dirty until a lease is held again | GUI | none |

A new execution while the page is shown (`OrderService::executions_changed`) reads only the rows after the watermark; while
hidden, it marks the service dirty for the next show.

---

## 9. Journey 7: Quick Trade from the option chain

A click on a chain cell loads that contract into the Quick Trade panel; BUY and SELL go through the same
`OrderService` sequence as the ticket, by `ui::OrderFormCore::send` (`src/ui/order_form.cpp`), which both forms share
(decision 0017; plan `docs/quick-trade-plan.md`). Nothing here writes a store but the journal rows of Journey 1.

### 9.1 Sequence

```mermaid
sequenceDiagram
    actor U as Owner
    box rgb(232,240,254) GUI thread
        participant CH as OptionChainPanel
        participant QT as QuickTradePanel
        participant FC as OrderFormCore
        participant SVC as OrderService
        participant DLG as OrderConfirmDialog
    end
    participant R as IOrderRouter

    U->>CH: Q1 click Ask (or Bid, or another cell: Mid)
    CH->>QT: load(contract, follow Ask)
    QT->>FC: set_instrument, resolve_contract, watch_quote (TicketDemand)
    loop Q2 every quote and every second
        FC-->>QT: quote_changed: follow_price (Nearest for Mid), revalidate, buttons, status
    end
    U->>QT: Q3 BUY (or SELL)
    QT->>QT: commit typed text, follow_price at the press, sell rule (SELL)
    QT->>FC: send(draft, acks, ready, last_check)
    FC->>SVC: confirm(draft): Confirmation (hash, generation, account, paper, Close for a sell)
    FC->>DLG: exec(): the panel keeps following; a change of account or contract closes it (abandon)
    U->>DLG: Q4 Place
    FC->>QT: last_check: same account and contract; the sell rule again for a sell
    FC->>SVC: submit(Confirmation): re-validated, never repriced
    SVC->>R: dispatch(OrderOp) with still_valid (the router's last look)
    SVC-->>QT: Order sent; dispatch_failed later if the router refuses
```

### 9.2 Steps, threads and rows

| Step | UI action | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| Q1 | Click a Bid, Ask or other cell (Strike loads nothing; a double-click opens no ticket, D1) | `OptionChainPanel::cell_clicked` → `QuickTradePanel::load`: a new contract resets quantity, type, mode and acknowledgements; the chain tints it while the panel is on show | GUI | none |
| Q2 | The price follows Ask, Mid or Bid | `OrderFormCore::watch_quote` (its own `TicketDemand` hold, so it follows the contract after a re-centre or another expiry); `follow_problem` turns BUY and SELL off for a missing, one-sided, crossed, delayed, snapshot or stale quote; a typed price is the owner's own | GUI | none |
| Q3 | BUY or SELL | `QuickTradePanel::send`: `commit_typed`, `follow_price`, `can_send` (for SELL `sell_problem`: complete positions for this connection, long, whole contracts within `available_to_close`), one draft → `OrderFormCore::send` → `OrderService::confirm` | GUI | none |
| Q4 | Place in the confirmation | `last_check` (account and contract unchanged, the sell rule for the confirmed quantity), `OrderService::submit` → `send` | GUI; the router's thread for the write | as Journey 1 S9 to S13 (`order_op[place]`, `order_event[local/submitting]`, …) |
| Q5 | A new underlying (D2), the account leaving the login, another contract loaded while the dialog is open | `QuickTradePanel::clear` / `account_changed` / `load` → `OrderFormCore::abandon`: the dialog closes, nothing is sent, the status line says so | GUI | none |

## 10. Journey 8: a bracket on the chart

A bracket is placed from the chart's right-click menu or its Bracket tool, worked by dragging its lines, and closed by
an exit's fill or by Flatten (decision 0018; plan `docs/bracket-orders-plan.md`, B5 to B8). The three orders go through
`OrderService` as one unit: one confirmation, one journal transaction, one write to the router. After that each is an
ordinary order, with the amend and cancel paths of Journey 3. Nothing here writes a store but the journal rows. Added
with B8 at `feat/bracket-b8`.

### 10.1 Sequence

```mermaid
sequenceDiagram
    actor U as Owner
    box rgb(232,240,254) GUI thread
        participant CW as ChartWindow
        participant BT as BracketTicket
        participant DLG as BracketConfirmDialog
        participant SVC as OrderService
        participant J as OrderJournal
    end
    participant R as IOrderRouter

    U->>CW: K1 right-click Buy bracket here (or the Bracket tool)
    CW->>BT: start_bracket(side, price): entry type from the market, exits at 1 and 2 ATR
    loop K2 every change and quote
        BT->>SVC: validate_bracket(draft): the price rule, the netting, the fill-at-once stop check
    end
    U->>BT: K3 Review
    BT->>SVC: confirm_bracket: one hash over the three legs, generation, account, paper
    BT->>DLG: exec(): the three legs, the issues, the account's badge
    U->>DLG: K4 Place
    BT->>SVC: submit_bracket(confirmation): checked again
    SVC->>J: record_ops(three ops): one savepoint, all or none
    SVC->>R: dispatch_bracket(entry, take profit, stop loss)
    R-->>SVC: three results (later: dispatch_failed)
    SVC-->>CW: order_changed: ui::chart_orders draws HELD exits and the entry
    U->>CW: K5 drag the stop by its tag (the prompt, Send modify)
    CW->>SVC: amend_draft, confirm, submit (Journey 3)
    R-->>SVC: the entry fills: the open-position line, the exits' HELD goes
    alt an exit fills
        R-->>SVC: the other exit ends (OCO); the lines go
    else K6 Flatten from the card
        CW->>CW: flatten_blocker: no Unknown leg, positions complete and as of the last fill
        CW->>SVC: available_without_exits covers what the bracket holds
        CW->>SVC: cancel each open order; wait until final and positions_as_of reaches the last fill
        CW->>U: AppContext::open_ticket for what the bracket holds (never sent by Flatten)
    end
```

### 10.2 Steps, threads and rows

| Step | UI action | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| K1 | Right-click "Buy bracket here", or the Bracket tool and a click | `ChartWindow::fill_bracket_menu` / `ChartView::set_bracket_tool` → `start_bracket`: `bracket_allowed` (a stock, a time-based chart type, trading on for the chip's account on a login, a router that takes brackets), `ui::bracket_entry_type` (limit or stop from the market), `place_exits` (`ui::chart_atr` on the chart's real bars, the Settings multiples) | GUI | none |
| K2 | Drag the draft's lines, or type in the ticket | `BracketTicket` → `ui::bracket_draft` → `OrderService::validate_bracket`: the entry, target and stop order, `bracket_price_issues`, `entry_fill_stop_issues` (an entry that trades at once), the exits' netting (`bracket_exit_hold`) | GUI | none |
| K3 | Review | `OrderService::confirm_bracket` (`bracket_hash`, the connection generation, the account and its paper flag; 30 s) → `BracketConfirmDialog` | GUI | none |
| K4 | Place | `submit_bracket` (checked again; the entry must still open) → `send_bracket`: `OrderJournal::record_ops` in one savepoint, then three `TrackedOrder`s Submitting, then `IOrderRouter::dispatch_bracket`. Not sent: "Bracket not sent"; a leg not refused: "Bracket partly sent"; a later refusal: the chart's status line (`placed_refs_`) | GUI; the router's thread for the write | 3 × `order_op[place]` (one transaction, the same `payload_hash`, `bracket_id`, `bracket_role`, `parent_ref` in `payload_json`); 3 × `order_event[local/submitting]` |
| K5 | Drag a working line, Send modify | `ChartView` working-line drag → `ChartWindow::order_drag_done` → `OrderMovePrompt` → `amend_draft`, `confirm`, `submit` (Journey 3; for the entry, the fill-at-once stop check again) | GUI | as Journey 3's amend |
| K6 | × on a line | `ChartWindow::cancel_from_chart`: the entry's × cancels it (its exits go by the orphan rule, `cancel_orphans`); an exit's is refused while the entry may fill (`exit_cancel_refusal`, `ui::may_fill`: open, or Unknown even resolved), asked after it (`bracket.exit_alone`); where one cancel takes the group, asked with `bracket.cancel_all`. The Orders dock asks `bracket.exit_alone` in both cases, again if it changed meanwhile | GUI | as Journey 3's cancel |
| K7 | Flatten (the card or the menu) | `ChartWindow::flatten_bracket`: `flatten_blocker` before and after the question (no order it can't cancel, such as an Unknown one; positions complete and as of the bracket's last fill; `available_without_exits` covers what the bracket holds), then `flatten_step` cancels each open order and waits for every order to be final (an Unknown one, resolved or not, counts as open) and for `positions_as_of`; then `AppContext::open_ticket`. It stops after 30 s with nothing sold | GUI | as Journey 3's cancel, per order; the close is Journey 1's |
| K8 | A sale from the ticket under working exits | `OrderService::validate`: `close.over` beyond what is free ("Held for SPY's bracket exits: N."), the `bracket.exits` warning within it; after a change outside the app, `bracket_flag` ("Position N, exits for M"; or an exit gone while the entry may fill) under the stop loss's tag, else the take profit's, else the entry's | GUI | as Journey 1 |

### 10.3 An option bracket on the chart (B10)

The same steps as K1 to K8, on the underlying's chart, with these differences (decision 0018 "B10 as built"; plan B10).
Only a broker that holds price conditions offers it (`BrokerCapabilities::conditional_exits`: IB).

| Step | What changes | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| K1 | The menu's "Buy option bracket · call" / "· put", or the ticket's Shares/Options toggle | `BracketTicket::options_offered` (conditions at the account's broker, an option chain), `set_option_mode`: the ticket's own `options::OptionChainService` over the app chain's provider (`load_expiries`: the first expiry after today; `load_strikes`: the strike nearest the underlying; `choose_contract`: a call for a buy, a put for a sell); `place_option_exits` sets the levels from ATR(14) around the underlying, on the stock tick grid (`market::snap_trigger`) | GUI | none |
| K2 | The lines are the underlying's levels, each with its "≈" option price and P&L | `refresh_estimates` (`ui::option_estimate_inputs`, only from live quotes, then Black-Scholes at the option's IV now; without them no "≈", the reason in the note, and limit exits are typed: decision 0021 D2, O2); `OrderService::validate_bracket` → `option_bracket_issues` (`bracket.option.*`: a buy to open at a limit or the market, exits on the option's own underlying, levels on the grid, in order and not yet reached) and `watched_price` (the underlying live from the broker that watches it) | GUI | none |
| K4 | Place | `ui::option_bracket_draft` (`UnderlyingExits`) → `confirm_bracket` / `submit_bracket` as before; each exit's request carries its `trigger` and `exit_basis` "underlying"; `IbOrderRouter::dispatch_bracket` sends OPT legs with a price condition on each exit, none on the entry | GUI; feed thread for the write | as K4, with `trigger` and `exit_basis` in each exit's `payload_json` |
| K5 | A dragged exit line moves only its level | `LineMove::trigger`, `OrderService::amend_draft`'s `trigger_level`; IB modifies the condition with the group it reports | GUI | as Journey 3's amend |

## 11. Journey 9: Quick Trade with TP / SL

Quick Trade's TP / SL switch turns BUY into an option bracket: the contract loaded from the chain bought to open, with a
take profit and a stop loss on the option's own price (**Option price**, exit basis "premium") or waiting for the
underlying's price (**Stock price**, exit basis "underlying", as §10.3). The three orders go through the bracket path of
Journey 8 (K3, K4); SELL is off while TP / SL is on (decision 0020; plan `docs/quick-trade-tpsl-plan.md` QB3). Offered on
IB (Option price on paper accounts only until the QB1 paper check) and on the demo broker (Option price); not on Alpaca.

| Step | UI action | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| T1 | Load a contract (Journey 7, Q1), turn TP / SL on, pick Option price or Stock price | `QuickTradePanel::set_tpsl`, `choose_basis`; `basis_offered` (the account's broker's `option_bracket_modes`; the underlying's contract looked up at the broker for Stock price); the switch and basis are saved with the chain window (`tpsl` in the workspace JSON) | GUI | none (the workspace on save) |
| T2 | The TP and SL rows follow the entry | `follow_value` (Settings → Trading's `quick_trade_tp_pct` and `quick_trade_sl_pct` from the entry, read at the contract's load), `row_value`; a typed or stepped row stops following (`row_edited`); for Stock price the levels come from the option's price through `ui::option_level_for` (`market::bs::underlying_for_price`); the status line shows risk and reward (`risk_reward_text`) | GUI | none |
| T3 | Switch the basis with levels set | `choose_basis` converts each row through one snapshot of the option's and the underlying's quotes, and back exactly while nothing changed (`kept_`); a basis that can't convert stays and says why | GUI | none |
| T4 | BUY + TP/SL | `send_bracket`: `can_send`, `commit_typed`, `follow_price` (the price at the press), Settings → Trading read again (`QuickTradeTpslDefaults::load`: the stop type and trigger settings), `bracket_draft` → `ui::option_bracket_draft` (`PremiumExits` or `UnderlyingExits`) → `OrderService::confirm_bracket` → `BracketConfirmDialog` (cost, loss if filled at the stop, gain at the target, the session's close, the cautions); a change of account or contract closes it (`abandon_sending`) | GUI | none |
| T5 | Place | the account and contract checked again, then `submit_bracket` (everything re-validated; for a live Premium bracket the stop is checked on the broker's own strict option quote, and the entry carries `premium_write_check` to the write) → Journey 8's K4; `last_bracket_refs_` keeps the three refs for a later `dispatch_failed` | GUI; the router's thread for the write | 3 × `order_op[place]` (`exit_basis` "premium" or "underlying" on each leg, `trigger` on Underlying exits); 3 × `order_event[local/submitting]` |
| T6 | The bracket works | the held line on the panel shows the exits' hold; the chart draws the legs (Journey 8, K5 to K7); the Orders window offers "cancel only" for a group that doesn't fit together (`market::bracket_shape_problem`); on IB, cancelling one exit cancels the other, and the app says so before the cancel | GUI | as Journey 3 |

---

## 12. Journey 10: the watchlist's chart

The one optional chart below the watchlist's table (decision 0022; plan `docs/watchlist-chart-plan.md`, added with its
W3 from `main` at `cfc0f3c`). It shows the current row's symbol with the default setup's indicators, read-only. Like
Journey 6 it trades nothing: it has no Trades layer, order lines, Bracket tool or trading item in its menu, takes no
`TradeHistoryService` lease, and never reaches the order service or the portfolio. A step table only, without a
sequence diagram. **SW** here is the user store's writer; the market store's writer stores the fetched bars.

| Step | UI action | Code path | Thread | `user2.db` rows |
|---|---|---|---|---|
| L1 | Press the watchlist's **Details** button | `WatchlistPanel::apply_chart_on`: `select_row_for_chart` (on a restore, the saved symbol's row first; then the current row, else the saved symbol's row, else the first), `show_current_row`, then `WatchlistDetails::set_on`, which switches on the tab on screen, here the chart (`WatchlistChart::set_on`): `read_default_setup` (`UserStore::layout_template("")`, a query under the store's lock; kept in `setup_`), `apply_setup` (its layers less Trades, Trigger and Drawings; its chart settings but the chart type), `reopen`. `apply_chart_height`: 40% of the splitter the first time, once the panel is shown and laid out | GUI | none; `workspace` on the next save (L7) |
| L2 | Click a row, or arrow through the list | `currentRowChanged` restarts `row_timer_` (`kChartRowDelayMs`, 250 ms), so a run of keys shows only the last row; then `show_current_row`: `chart_target` (an option row: its underlying), `WatchlistDetails::show_row`, and `WatchlistChart::show_row` while the Chart tab is on screen (behind the Analysis tab another symbol closes the chart's series instead, 0025 E9). `reopen`: `ChartFeed::open` closes the last series and opens the new one (`HistoryService::open`: the cache, and only the missing ranges fetched; on IB, paced by `RequestScheduler`), and `attach_studies` (`ChartStudies::attach_all` under `watchlist-chart:`; the indicator host replays over the series when it loads). The default setup is not read again | GUI; the provider's network on GUI, parsing on the thread pool | none |
| L3 | The chart streams | `WatchlistChart::update_demand` → `ChartFeed::update_demand`: a `TradeTopic` demand at Chart priority (1) with a chart window's channels, named "Watchlist chart", only while on screen with the watchlist's Live on and the symbol not switched off in Live symbols (else the badge). Journey 1's live path: `LiveCoordinator` → the provider's feed thread → `LiveBarBuilder` → `HistoryService::on_live_bar` → `series_live` → the feed's 33 ms repaint | GUI; FT | none |
| L4 | Hide, close or tab another panel over the watchlist, or show the Trade history view | the chart is no longer visible: `update_demand` releases the demand; the series, studies and quote hold stay, so showing it again is instant and, once the symbol's stream has stopped, the stream-gap reconcile fetches what it missed. **Details** off instead closes the series, detaches the studies and releases the quote hold (`set_on(false)`) | GUI | none |
| L4a | Choose the Analysis tab, or Chart again | `WatchlistDetails::set_tab`: a row still waiting for its 250 ms delay is shown now (`row_needed`), then `load` gives the row to the tab chosen, and the demand moves to it as it is shown. For the same symbol the chart keeps its series and the demand keeps its channels, so no stream restarts and nothing is fetched. For another symbol the chart behind the tab closes its series, and opens the new one when its tab is chosen. Leaving Analysis empties it | GUI | none; `workspace` on the next save (`tab`) |
| L4b | The Analysis tab shows a symbol | `AnalysisFeed::start` opens the 5-minute and daily series behind the charts' requests (`HistoryService::open` at `PanelRefresh`), then the 1-minute one once the 5-minute one has loaded; the daily series is closed when loaded and its bars kept. `calculate` takes the bars, the session times and the price, and `analysis::calculate` runs on the thread pool; `on_finished` shows the result, unless the row has changed since. Again when a series has loaded or was fetched again, and 2 s after each minute while live minutes arrive (without them the readings keep the time their bars end). A failed request is made again after 5 minutes. A trade runs none of it: `SymbolFeed`'s quote, at most four a second, moves the price, VWAP's distances and the levels. After 5 s on the row the demand also asks for finished minute bars. Show all / Show nearest changes the levels listed | GUI; the calculation on the thread pool | the market store's bars, as for any chart; `workspace` on the next save (`levels_all`) |
| L5 | Interval drop-down, or the right-click menu's Interval ▸, Chart type ▸, Volume, Reset axis | `set_interval`, `set_chart_type`, `set_volume` (`take_interval`, `take_chart_type`); an interval change reopens the series (`reopen`, which re-attaches the studies); a chart type change only re-attaches the studies (Renko and Kagi studies compute on the chart's own bricks). Open in active window / new window go through the watchlist's link colour, as the row menu's do | GUI | none; `workspace` on the next save |
| L6 | Save ▸ Save as default in a chart window | `ChartWindow::save_default_setup` writes the default setup and emits `default_setup_saved`; `MainWindow` passes it on; `WatchlistChart::default_setup_saved` reads it again, detaches and re-attaches. A rebuilt script: `PluginManager::loaded_module` → `scripts_reloaded` → `ChartStudies::reattach` | GUI; SW for the chart window's write | `layout_template[symbol '']` (written by the chart window; the watchlist's chart only reads it) |
| L7 | Drag the splitter; any change above | `splitterMoved` sets `chart_height_` (the height kept, D8; the table takes a resize of the panel); `state_changed` → `MainWindow::schedule_save` → `save_workspace`: `WatchlistPanel::state()`'s `chart` object (on, height, interval, type, volume, symbol, tab) | GUI; SW (`UserStore::save_workspace` waits for its commit) | `workspace` (Workspace data, `orm.json` F24) |
| L8 | Restart | `MainWindow::restore_workspace` → `WatchlistPanel::restore`: `WatchlistChart::restore` (interval, type and Volume together), `WatchlistDetails::restore_tab` (nothing is loaded yet), the key levels shown (`levels_all`), the row found by its symbol, never by its position; the kept height clamped to the panel once it is shown and laid out | GUI | none (read) |
