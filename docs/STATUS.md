# Status

Where each phase of the IB and Alpaca rebuild stands, what is still open, and which checks belong to the owner.

- **Scope** of each phase: [`ib-alpaca-trading-plan.md`](ib-alpaca-trading-plan.md). The plan says what a phase must do.
- **Trade history** phases H0 to H8: [`trade-history-plan.md`](trade-history-plan.md) (decisions in 0015).
- **Chart trade overlays** phases C0 to C4: [`chart-trade-overlays-plan.md`](chart-trade-overlays-plan.md) (decisions in
  0016). H1 to H8 merged on 2026-12-15 (#70), so C1 to C4 go ahead in order; C1 merged the same day (#71).
- **Quick Trade** on the option chain, phases Q0 to Q4: [`quick-trade-plan.md`](quick-trade-plan.md) (decisions in
  0017).
- **Decisions** and deviations: [`decisions/`](decisions/) (0009 records the phase outcomes "as built").
- **State** of each phase: this file. Update the row in the same change that changes the state.

"Built" means the code is merged and tested against the demo broker or the scripted fake server. It does not mean
checked against a live broker, unless the row says so.

## Phases

| Phase | Scope | State | Merged | Still to do |
|---|---|---|---|---|
| 1 | Remove EODHD, the gap filler, FX and non-US code; new schema; US-only demo | Done | #3, 2026-12-07 | none recorded |
| 2 | Alpaca stock data (history, live, symbols, calendar) | Done | #5, 2026-12-08 | none recorded |
| 3 | Options: instruments, chain service, Option Chain window (demo and Alpaca) | Built | #11, 2026-12-08 | Alpaca exit criteria with real keys on Windows and Linux (owner). On macOS, 2026-12-12: the chain loads for SPY (20 strikes, streaming); the expiry and strike changes are not yet checked |
| 4 | Clean-room IB client (`src/ib/`) | Built; Step 0 passed on Windows. On a MacBook Pro (M1 Pro), 2026-12-12, against paper Gateway: handshake, account requests, what-if preview and contract resolution pass | #15, 2026-12-09 | Reference data, history and market data on a clean paper session (not passed on 2026-12-12; see Last checked). The `--ib` app check: connects and streams delayed quotes; chart history not confirmed (see Last checked). The Mac mini row of the version matrix in 0009 (owner). TWS itself was not tested: the owner uses IBKR Desktop |
| 5 | IB stock data (history, live, symbols, calendar) | Built against the fake server | #19, 2026-12-10 | Measurements (plan item 7): a provisional run on 2026-12-12 (see Last checked); the real-time questions need a subscribed account or a trading day. Exit criteria on paper TWS or Gateway, Windows and the Mac mini (owner) |
| 6 | IB option chain | Built against the fake server | #26, 2026-12-10 | Exit criteria on TWS paper, Windows and the Mac mini (owner) |
| 7 | Broker portfolio (IB) | Built against the fake server | #29, 2026-12-10 | The message check and the exit criteria on TWS paper, Windows and the Mac mini (owner). The read-only check is `SWA_IB_LIVE_PORT=7497 … "a real paper TWS reports the portfolio messages"`; it passed on the MacBook against paper Gateway on 2026-12-12 |
| 8 | Single-leg trading (limit and market) | Built against the demo broker and the fake server | #31, 2026-12-11 | Paper exit criteria on TWS, Windows and the Mac mini (owner). Live enablement (plan item 9) is a separate step that needs the owner's sign-off |
| 9 | IB-versus-Alpaca comparison | Dropped (owner decision, 2026-12-15; 0009 "Phase 9 dropped"). Nothing built | — | None in the app. Owner: check Linux on IB in market hours (its own Gateway, one machine at a time, or an SSH tunnel to the main machine's Gateway with its own client ID), then cancel the Alpaca data plan and set Alpaca's "Market data plan" to Basic |
| Alpaca A0 | Alpaca trading foundations: order lane, trade-updates connection, paper flag from the host. The router refuses every order (`docs/alpaca-trading-plan.md`, 0013) | Built against the fake server | — | Exit: as planned, "no behaviour change" is not exact: the Alpaca entry provides Orders from A0, so the ticket lists Alpaca accounts (0013, review M7). Owner check on Windows, Linux and macOS. The trading rate limit is still unmeasured (plan, Still open 2) |
| Alpaca A1 | Alpaca account and positions, read-only; Settings → Trading switches the 30 s refresh | Built against the fake server | — | Exit: on the owner's paper account, positions match Alpaca's dashboard on Windows, Linux and macOS (owner) |
| Alpaca A2 | Alpaca contracts for the ticket: stock and standard option lookups by symbol, refusals with reasons, tick rules. No order is sent | Built against the fake server | — | Exit: on paper, the ticket opens for an AAPL stock and an AAPL option, and refusals show their reasons (owner). Tick values are unmeasured (plan, Still open 7) |
| Alpaca A3 | Alpaca stock orders on paper: place, amend (replace), cancel, the trade-updates stream, reconcile, lookup after an unclear answer, outside orders. Live market orders need the SIP feed | Built against the fake order book | — | Exit: on the owner's paper account, the sequence in 0013 "Phase A3 as built" (buy, amend, cancel, market in regular hours, sell to close, restart with an order open, kill during a POST) on Windows, Linux and macOS (owner). Fills are counted by cumulative quantity, in the router and in the order service (the FILL activity's `cum_qty` field is unmeasured: plan, Still open 3). The code review and the safety review are applied; what stays open is in 0013 ("Review fixes") |
| Alpaca A4 | Alpaca single-leg option orders on paper: position intent from the order service, the uncovered-short warning (every broker), the live OPRA rule, and two A3 carry-overs (closed-orders reconcile by id, paged fills). Plan reviewed against the code 2026-12-14 | Built against the fakes | #63 | Exit: on the owner's paper account, after A3's paper exit: buy 1 call with a limit order, amend it, cancel it; a market buy to open in regular hours; sell to close; a covered call on held shares sends with no warning; an uncovered short call shows the warning and is sent only once acknowledged (0013 "Phase A4 as built"). Still open 10 to 13 are measured then |
| Trade history H0 | Decisions and documents: the plan, decision 0015, the owner's mockup | Done | — | none |
| Trade history H1 | Journal fill read (`OrderJournal::read_fills`), read-only | Built; reviewed, findings fixed (code review and trading-safety review) | #70, 2026-12-15 | Windows CI: only "an option's name keeps its strike and C/P in the header" fails, as it does on `main` |
| Trade history H2 | Trade engine (`swa_trades`): round trips, statistics, calendar grid, fee estimates | Built; reviewed, findings fixed | #70, 2026-12-15 | Windows CI (as H1). NDX, NDXP, VIX, VIXW and DJX settlement styles not confirmed on Cboe's pages (0015) |
| Trade history H3 | `TradeHistoryService`, wiring, CLI options, measurements | Built; reviewed, findings fixed | #70, 2026-12-15 | Windows CI (as H1) |
| Trade history H4 | Charts / Trade history view switch (charts keep streaming) and the page frame | Built; reviewed, findings fixed | #70, 2026-12-15 | Windows CI (as H1). Owner check: switch back and forth while charts stream (IB or Alpaca); charts current on return, alerts kept firing |
| Trade history H5 | Filters, KPI cards, day table, fee-rate settings | Built; reviewed, findings fixed | #70, 2026-12-15 | Windows CI (as H1). The owner reviews the dark and light screenshots |
| Trade history H6 | P&L calendar | Built; reviewed, findings fixed | #70, 2026-12-15 | Windows CI (as H1). The owner reviews the dark and light screenshots |
| Trade history H7 | Charts (QPainter) | Built; reviewed, findings fixed | #70, 2026-12-15 | Windows CI (as H1). The owner reviews the dark and light screenshots |
| Trade history H8 | Hardening, documents and the owner's paper check | Built; reviewed, findings fixed (code-reviewer's final pass): the `[perf]` case under load, the journey, the documents | #70, 2026-12-15 | Windows CI (as H1). Owner check on IB and Alpaca paper (plan H8 item 3): each day's Net against TWS's or the account's realised P&L, the fees against the commission reports, an in-the-money SPXW expiry against its cash settlement. Then the owner's sign-off (the plan's exit) |
| Chart trades C0 | Decisions and documents: the plan, decision 0016, the mockup, the amendments to H1 to H3 | Done | #69, 2026-12-14 | none |
| Chart trades C1 | Record the underlying's price with each live option fill (`raw_json.underlying`); trading-safety review | Built; code review and trading-safety review applied | #71, 2026-12-15 | CI: Linux passes; on Windows only "an option's name keeps its strike and C/P in the header" fails, as on `main`. macOS is still to run: since 2026-12-14 its job is cancelled after 15 minutes without a runner on almost every run (on `main` and every branch, #70's too), so the phase's three-OS exit waits on that |
| Chart trades C2 | `trades::for_underlying`; the recorded underlying on H2's `Fill`; one option-underlying rule for the instrument master, the engine, the chains and the order service, and the repair of options stored under the old rule's stock | Merged (#73, 2026-12-15) | — | CI on the three OSes (macOS as C1) |
| Chart trades C3 | The Trades layer: markers, lines, badges, the hover card, the Trades menu | Built (`feat/chart-trades-c3`, PR #74, to review): the layer, the view's marks, lines, badges, hit tests and card, the builder, the Trades menu, the shared account and the window's lease; the UI's root rule is C2's; code review applied; the 33 tests in `test_chart_trades.cpp` and the rest of `[chart][trades]` pass on macOS. Dark and light demo screenshots taken | — | The owner reviews the dark and light screenshots (the phase's exit). CI on the three OSes (macOS as C1) |
| Chart trades C4 | Hardening, documents and the owner's paper check | Not started | — | — |
| Quick Trade Q0 | Split the order form logic out of `OrderTicket` into `ui::OrderFormCore`; no visible change | Built (`feat/quick-trade-q0`): the existing `trading_ui` tests pass unedited, the ticket's ten review screenshots are byte-identical to `main`'s, three new tests | — | CI on the three OSes |
| Quick Trade Q1 | The panel beside the chain, without trading; D1 (no double-click), D2 (a new underlying clears it) | Built (`feat/quick-trade-q1`, on Q0): the panel, click-to-load, follow with the live-price rule shown, the account header, the Trade button (saved with the window), the chain's tint of the loaded contract, the re-centre and scroll held under the pointer; 10 tests; dark and light screenshots | — | CI on the three OSes |
| Quick Trade Q2 | Buy, the order frozen at the press, the live-price rule, keyboard and accidental sends | Built (`feat/quick-trade-q2`, on Q1): BUY through the shared sequence; the dialog closes and nothing is sent when the account or contract changes under it; the live-price rule blocks BUY; warnings with their acknowledge box; Enter, the wheel and a double-click never send. Code review and trading-safety review done (2026-12-16), their findings fixed: typed text committed at the press, a delayed or snapshot quote not live, the followed price taken at the press, the form's deletion during the dialog, the tests run inside the dialog's event loop. 14 Quick Trade tests in Q2 | — | CI on the three OSes. For the paper check: IB stamps an option's bid and ask times only when the price changes, so a quiet but live option reads "Quote N s old" and BUY is off while following (decide whether a streaming line with no change counts as live) |
| Quick Trade Q3 | Sell: only what is held, failing closed across a reconnect | Built (`feat/quick-trade-q3`, on Q2): SELL with the sell rule (complete positions for this connection, long only, whole contracts within what isn't in sell orders, pinned as a Close), checked to enable, at the press and after the dialog; the plan's 15 rows as tests, those from "pending" down through `OrderService` over the demo router; dark and light screenshots. Code and trading-safety reviews done (no path to a sell beyond what is held); their changes: acknowledgements per side, the side named on the status line, "N in other sells", SELL following the positions at once, a Market value at the bid, and Alpaca's position list carrying the connection its read was sent on | — | CI on the three OSes |
| Quick Trade Q4 | Polish, documents and the owner's paper check | Built (`feat/quick-trade-q4`, on Q3): the chain scrolls sideways around Strike in a narrow window instead of squeezing its columns; the panel scrolls in a short dock; the panel is as wide as its widest row (boxes for a price of 999.99) and follows the font; the tab order; decision 0017 as built, RUNTIME_MODEL, traceability, USER_JOURNEYS §9 | — | **The owner's check on a paper account** (the plan's Q4 list: buy 1 from the ask, sell it at the mid, a working sell reduces what Quick Trade sells, placed from the app and in TWS, a symbol and an expiry change with a contract loaded, a TWS or Gateway restart while holding). Decide whether a quiet but streaming IB option quote counts as live (0017 "As built"). CI on the three OSes |
| Bracket orders B0 | Decisions and documents: the plan, decision 0018, the mockup | Accepted: merged in #82 (2026-12-17); D1 to D8 stand as recommended | — | — |
| Bracket orders B1 | Stop and stop-limit orders through the order path (no UI) | Merged in #83 (2026-12-17): `OrderType::Stop` and `StopLimit` with `stop_price`; validation (stop ticks, side of the market, a stop-limit's limit, the value at the stop, no session rule); the journal's `stop` key; IB `STP`/`STP LMT` with auxPrice, read back; Alpaca `stop`/`stop_limit`, read back, the live SIP rule for stops; the demo broker triggers them; the conformance suite places, amends and cancels both on every router. The ticket still offers Limit and Market only | #83 (2026-12-17) | Code review and trading-safety review. Owner (later, with B3/B4): a stop on paper on IB and Alpaca |
| Bracket orders B2 | The bracket in the order service and journal; demo broker; conformance | Built: `BracketDraft`, `confirm_bracket` / `submit_bracket` (one hash over three legs), `OrderJournal::record_ops` (one transaction), `IOrderRouter::dispatch_bracket` and the `brackets` / `bracket_leg_modify` capabilities; the price rule, exits' checks by role, exits counted once in the netting, the `bracket.exits` warning, the reduced-position flag, the app's cancel of exits whose entry ended unfilled; the demo broker's held exits, OCO and shrink on a partial entry; the conformance bracket section. No UI yet; IB and Alpaca refuse brackets until B3/B4 | #85 (2026-12-18) | Code review and trading-safety review |
| Bracket orders B3 | IB stock brackets | Built: `IbOrderRouter::dispatch_bracket` (a parent and two children with parentId and the OCA group, type 2; only the stop's write transmits), one block of the outgoing limit (`MessageBucket::push_block`, `IbClient::send_order_block`), every leg's checks at the write; a write that stops part way leaves untransmitted orders the router cancels on the next connection; a child modified with its parent and OCA group as TWS reports them; the order service cancels an entry whose stop loss a complete reconcile didn't find; the scripted TWS of the conformance suite does brackets | #87 (2026-12-18) | Code review and trading-safety review. Owner: the `[.ib-live]` bracket case and the B3 paper checklist (plan B3), results into 0018 |
| Bracket orders B4 | Alpaca stock brackets | Built: `AlpacaOrderRouter::dispatch_bracket` (one POST, `order_class` bracket, every leg's checks at the write, stocks with a market or limit entry only); legs mapped to the app's exits by Alpaca's `group_id`/`group_role` (from the reply, the stream, the reads; legs seen before their entry wait for it); `held` is Working; exits looked up by their Alpaca id; the watched orders carry the exits' ids after a restart; the order service matches an exit by its entry and role (`match_exit`); `bracket_leg_modify` off until D8's paper check; a cancel of a bracket order on Alpaca is asked first (`bracket.cancel_all`, it cancels the group); the fake order book does brackets, so the conformance bracket section runs on Alpaca. Code review and trading-safety review findings fixed | #88 (2026-12-18) | Owner: the B4 paper check (plan B4), results into 0018 |
| Bracket orders B5 | Order lines on the chart (display only) | Built (`feat/bracket-b5`, PR #90): `chart::OrderOverlay` drawn by `ChartView` in the cached pass on the main pane above every layer (line, tag with grip, text, P&L and R, state, ×, the bracket's flag, axis tag; outside orders dimmed with no grip and no ×; never changes the price scale); `ui::chart_orders` builds it from the order service (D1, D2); the chart's account chip (default: the Trades layer's account when trading is on for it, the two independent); × cancels through the normal cancel and asks first where the broker cancels the whole bracket | — | Code review and trading-safety review |
| Bracket orders B6 | Placing a bracket on the chart | Built (`feat/bracket-b6`, on B5): the right-click items ("Buy/Sell bracket at P · limit|stop entry", "… at market"), the Bracket tool (a ghost entry line; a click drops it; Esc leaves), dashed draft lines dragged by line, tag or grip, the draft ticket over the chart (account, Buy/Sell, quantity, entry type and price, target, stop or stop-limit, Day, risk, reward and ratio; typing and dragging agree; the entry's type follows its price and the exits move with it), starting exits at 1 × and 2 × ATR(14) of the chart's bars through the framework's `ta::atr` (Settings → Trading: the multiples and a stop-limit's ticks), one confirmation for the three legs, and `submit_bracket` with the confirmation taken before the dialog (frozen). Hidden when the account's trading is off, the router lacks `brackets`, on options, Renko and Kagi. The entry type is judged against the ask or bid. A broker's `bracket_entry_types` (Alpaca: limit or market) is refused before the confirmation (`bracket.entry.type`). Code review and trading-safety review findings fixed | — | Owner: a bracket from the chart on paper, with the B3/B4 paper checks |
| Bracket orders B7 | Working brackets: drag to modify, cancel, flatten, the close warning | Not started | — | — |
| Bracket orders B8 | Hardening and the owner's paper check (stocks) | Not started | — | — |
| Bracket orders B9 | IB order conditions (option groundwork, paper spike first) | Not started | — | — |
| Bracket orders B10 | Option brackets on the chart (IB) | Not started | — | — |

PR numbers are for `msywensky/share-watching-app`. Dates are the merge dates on `main`.

## Open decisions

- **Linux data and the Alpaca data plan.** IB Gateway is installed on Linux but not yet checked in market hours. IB
  allows one session per username, so Linux either runs its own Gateway when the other machines don't, or reaches the
  main machine's Gateway over an SSH tunnel with its own client ID. Once Linux has IB data, the Alpaca data plan is
  cancelled (Phase 9 dropped, 2026-12-15). Plan, Phase 9, and "Open decision for the owner".
- **Live trading.** Off until the owner signs off. The app reads `live_signed_off` from `trading.ini` in the data folder
  and never writes it. Plan, Phase 8 item 9.

## Last checked

Checked against `main` at `33ba89e` (2026-12-12). The phase rows come from the merged history and the plan. The
"still to do" items are as the plan recorded them on 2026-12-11, except where a row says otherwise.

- **2026-12-12 (Saturday, closed session), IB measurements (plan item 7, 0009), MacBook Pro, paper Gateway 4002, server
  178, app closed:** `[.ib-measure]` passed (3 assertions). Provisional until a trading day, because the account has no
  API real-time market-data subscription and the market was closed. The results:
  - Real-time stock data through the API is refused (10089; delayed data is available). Tick-by-tick is refused too
    (10189). So the real-time questions are unmeasured: `reqMarketDataType(3)`, the tick-by-tick layout, tick 8 volume.
  - Lines: IB refused the 101st line after 100 were held. A snapshot and keepUpToDate were answered while all lines were
    in use.
  - History accepted (TRADES, extended hours), up to the last step tried: 1 min 30 D, 5 min 180 D, 1 hour 2 Y, 1 day
    30 Y. Daily bar time with formatDate 2 is `yyyyMMdd`. IB omits 1-minute bars with no trades (AAPL: 60 minutes missing
    in one 2-day window).
  - Daily volume equals the sum of its 1-minute bars (ratio 1.000 over 390 bars). Shares or round lots is not settled
    yet: compare with a public source for 2026-12-11.
  - NVDA close on 2024-06-07 in the TRADES history is split-adjusted (120.89; split 10:1 on 2024-06-10).
  - Options: AAPL on SMART has 25 expiries and 149 strikes. Streaming options with generic ticks 100, 101, 106 returned
    price and size ticks only, no greeks or open interest (delayed, 10091). The option snapshot returned price ticks only.
  - An earlier run of the same test (22:20 New York) was made with the app open; its figures are superseded by this run.
- **2026-12-12, `--ib` app smoke check (MacBook Pro, paper Gateway 4002, app closed beforehand):** the app connects
  (client id 17, account DU•••468), the data farms report OK, the trading calendar comes from IB, the watchlist streams
  SPY, TSLA and QQQ (delayed, 3 lines), and the portfolio shows net liquidation and no positions. The charts still show
  "Loading..." 45 seconds after start, so history in the app is not confirmed. The option chain was not exercised (no
  underlying chosen). The run was not repeated.
- **2026-12-12, Phase 4, macOS (MacBook Pro, M1 Pro, macOS 26.6.2, IB Gateway 10.50, paper, server 178):**
  - Pass (read-only tests, `[.ib-live]`): the handshake, account requests, the what-if preview and order queries, and
    contract resolution (stock and option). The portfolio message check (Phase 7) also passes after a test fix that
    made its counting handlers read their frames (PR #45).
  - Not passed: reference data and history, and market data. Both returned error 162, "Trading TWS session is connected
    from a different IP address", and the app showed "not subscribed to market data packages for API". The owner had
    logged into the live account on IBKR during the session; that login is the probable cause. Not confirmed.
  - Not run: the `--ib` app check with data (it connects, but no data arrives for the same reason), and any order test
    (Phase 8 needs regular trading hours and the owner's go-ahead).
  - After the owner logged into the live account, the Gateway restarted on the live port (4001) and the paper port
    (4002) stopped answering, so the paper tests could not run. The owner reports the paper servers are down.
  - The Mac mini is still to run.
- **2026-12-12, Phase 3, macOS:** the Alpaca option chain loads for SPY (paper keys, plan algo_trader_plus, feed sip) and
  streams 40 contracts. Expiry and strike changes were not checked.
