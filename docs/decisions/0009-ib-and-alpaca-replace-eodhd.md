# 0009 — Interactive Brokers and Alpaca replace EODHD; US stocks and options

**Status:** accepted (Phase 1 done, 7 Dec 2026). The phased plan in
`docs/ib-alpaca-trading-plan.md` is the detailed source of truth; this record keeps the decisions.
Supersedes 0007 entirely and the publication-lag, `no_trade` and non-US calendar parts of 0008.

## Context

- The owner trades US stocks and, mostly, US equity options through Interactive Brokers (IB) and
  Alpaca, with SIP and OPRA data at both. No forex, no crypto, no non-US markets. EODHD isn't needed.
- **The long-term goal is to run on IB alone** and cancel Alpaca if IB is good enough. IB is the
  primary provider; Alpaca is a second implementation of the same interfaces, built first because it
  is simpler and because the owner's Linux machine has no TWS or IB Gateway.
- Wanted: an option chain with expiry and strike-count dropdowns, single-leg trading from it, and a
  portfolio that comes from the brokers only.

## Decisions

### Removed (Phase 1)

- `src/eodhd/` (client, request planner, WebSocket manager, plan probe), `PlanMonitor`,
  `ExchangeDetailsLoader`, the EODHD key and its command-line options. What was generic moved to
  `swa_market` first: `RequestScheduler`, `HttpTransport` and `ReconnectPolicy`, with their tests.
- `src/sources/` (the free-source gap filler). It existed only because EODHD published intraday
  history hours late. Its Alpaca bars parser was kept in `src/alpaca/alpaca_bars.*` (not built) for
  Phase 2.
- FX: minor units, USD triangulation, the live FX feed and the base-currency chart mode.
- The transaction-based portfolio (cost-basis engine, CSV import, splits). The Portfolio panel says
  "Connect a broker" until Phase 7.
- Bar status bits for "not yet published", "no trade", "delayed", "closing auction" and alternative
  sources, and the delayed-quote feed with its `Delayed` and `GapFill` demand priorities.
- Dividend and split adjustment in the app: bars arrive split-adjusted from both brokers.

### Phase order

1. Remove EODHD, the gap filler, FX and non-US code; new schema; US-only demo (done; see "Phase 1
   as built").
2. Alpaca stock data: history, live, symbols, calendar; Linux and macOS from here on.
3. Options: instruments, chain service and the Option Chain window, on demo and Alpaca.
4. A clean-room IB client over `QTcpSocket`, written from IB's public protocol documentation (no IB
   SDK code in the repository).
5. IB stock data. 6. IB option chain. 7. Broker portfolio (IB). 8. Single-leg trading (limit and
   market, DAY), paper first; live enablement is a separate, signed-off step. 9. IB-vs-Alpaca
   comparison: dropped on 2026-12-15, never built (see "Phase 9 dropped").

Alpaca orders and positions are a future phase; the interfaces are ready for them.

### Provider model

`market::IHistoryProvider`, `ISymbolProvider` and `ILiveProvider` (reshaped for demand diffs, pools
and snapshots), plus `IOptionChainProvider`, `IBrokerAccount` and `IOrderRouter` (headers since
Phase 1). One market cache per history provider (`market-alpaca.db`, `market-ib.db`,
`market-demo2.db`); data from two providers never mixes in one file.

### Instruments

The key is the US ticker for stocks and ETFs (`BRK.B` stays one symbol: never split on the dot) and
the compact OCC symbol for options, with underlying, expiry, strike, right, multiplier and option
root. Calendar keys are `US` (09:30–16:00, extended 04:00–20:00) and `USOPT` (09:30–16:00), with
NYSE holiday and early-close rules built in and observed hours from a provider overriding them
(`calendar_day`).

**Broker contract ids** (IB `conId`, minimum tick, market rule, trading class, ...) are stored per
broker and symbol in `user2.db`'s `broker_contract`, not in the market cache, so they work whichever
history provider is active. The table is a cache: rows can be dropped at any time.

### Streams first

Every live value comes from a stream when the provider has one. Snapshots and polling only fill
gaps: the overflow beyond stream capacity (`SnapshotRotator`, oldest first, a target age per
priority, within a budget; option chain rows are never rotated), priming a new subscription's
still-missing fields once, and reconciliation after a stream gap or correction and once after the
session close. A snapshot value older than a stream value never overwrites it; every field carries
its origin (stream, snapshot, broker model, local model) and time.

Live demand comes from what is visible: hidden docks, tabs and chart windows release theirs, and a
chart restored in a background tab loads its history when first shown. Demands carry channel flags
(trades, quotes, session bar, final bars); providers get only diffs, batched over 150 ms, granted
within their declared resource pools by `ResourceAllocator`. Provider switches and reconnects bump
a generation; payloads from an older one are dropped.

### Accounts and currency

- **Accounts are never added by hand**: they are whatever the current broker login exposes (IB logs
  in as paper or live, never both). Paper or live is decided from the account id, never the port;
  a mismatch publishes `PaperFlag::Unknown`, which refuses trading. Account numbers are masked in
  logs (`base::mask_account`) and in the status bar.
- **No FX.** Amounts are shown as each broker reports them, each with its currency. The owner's
  accounts are all USD, so there is no conversion and no per-currency grouping; if an "All" view
  ever mixes currencies, totals show "mixed currencies" instead of a sum.

### Trading and the order journal

- Trading is off until switched on per account; the app starts on paper. The ticket defaults to a
  limit order at the mid, shows a preview (IB `whatIf` margin and commission) and needs an explicit
  confirmation naming the account (paper/live), side, quantity, contract and price.
- **Order journal** (`user2.db`): every place, amend or cancel is committed to `order_op` before it
  is dispatched (fail closed); broker statuses, executions and commissions are appended to
  `order_event` (executions idempotent by `exec_id`, and a corrected execution replaces the one it
  corrects: `IbAccount` recognises IB's correction, whose id differs only after the last period,
  and sets `Execution::corrects`; the journal follows the field); an order's state is the replay of its events. (Amended by 0021 D7 and D8: the
  `order_current` view and the stored previews, `order_preview`, are gone.) An order that can't be proven filled, cancelled
  or rejected stays **Unknown** across restarts and is never resent automatically.
- Order status comes from IB's order messages **and its errors** (201 rejected, 202 cancelled, 321
  Read-Only API, 1100 TWS cut off from IB). A delayed quote never satisfies the live market-order
  check, whether streamed or a snapshot, and a covered close needs positions loaded for the
  current connection. A remote IB connection never trades.

## Phase 1 as built

- Fresh v1 schemas in new files (`user2.db`, `market-demo2.db`); the EODHD-era files (`user.db`,
  `market.db`, `market-demo.db`) are never opened (a test asserts they stay byte for byte the same).
  Bars and coverage are keyed by a **series** (instrument, interval, feed, price basis, session
  scope, adjustment), so SIP and IEX or TRADES and MIDPOINT never overwrite each other. Coverage is
  typed: final, provisional, empty, unavailable; an error is never coverage.
- The demo provider streams DEMO1, DEMO2 and DEMOETF from a `FeedThread`, with bid/ask, session
  statistics and final minute bars, and answers snapshots.
- **Deviation from the plan:** session OHLCV and the previous close travel on a new `SessionTopic`
  (the SessionBar channel) rather than on `SnapshotTopic`. `QuoteService` merges them into the
  `SnapshotTopic` value it publishes for panels, and `HistoryService` uses them for today's daily
  bar; keeping the provider's raw session event separate from the merged display value avoids a
  feedback loop between publisher and merger.
- **Order of increments:** the plan's 1b (schema, demo) and 1c (removal) landed together, after 1a,
  because the new schema and the removal of EODHD touched the same code and could not be tested
  apart.

## Phase 2 as built

### Alpaca endpoint matrix

All REST calls go through one `market::RequestScheduler` per Alpaca account (the plan's published
limit, a registry setting defaulting to 200 per minute; 20% of the token bucket kept for
interactive requests; a 429 pauses until `Retry-After`, else `X-RateLimit-Reset`, capped at
120 s). A REST request that takes longer than 20 s (`alpaca::kRequestTimeoutMs`) fails as a network error, and a
network error or 5xx is retried twice, 100 ms apart (a fixed wait, `SchedulerRules::retry_exponential` off). Paging is
one `alpaca::Pager`, configured per endpoint:

| Use | Host | Path | Paging | Limit |
|---|---|---|---|---|
| Stock bars (multi-symbol, `adjustment=split`, `sort=asc`, extended hours) | `data.alpaca.markets` | `/v2/stocks/bars` | `page_token` / `next_page_token` | `limit` ≤ 10,000; 50 symbols per request |
| Stock snapshots (priming, overflow, previous close) | `data.alpaca.markets` | `/v2/stocks/snapshots` | none | 100 symbols per request |
| Corporate actions (split evidence) | `data.alpaca.markets` | `/v1/corporate-actions` | `page_token` / `next_page_token` | `limit` ≤ 1,000 |
| Assets (symbol fallback, tradability) | `api.alpaca.markets` / `paper-api.alpaca.markets` | `/v2/assets?status=active&asset_class=us_equity` | none (one list) | — |
| Calendar (observed hours, daily) | Trading API host | `/v2/calendar` | none | — |
| Stock stream (MessagePack) | `stream.data.alpaca.markets` | `/v2/sip` or `/v2/iex` | — | 1 connection; 30 symbols on Basic |
| Test connection | `stream.data.alpaca.markets` | `/v2/test` | — | separate endpoint, doesn't take the stock connection |

The Trading API host follows the key prefix (`PK…` paper) unless Settings → Brokers → Alpaca →
Account forces paper or live. Option endpoints come in Phase 3.

### Choices and deviations

- **Default provider.** The registry default is IB when configured, otherwise Alpaca **when its keys
  are set**, otherwise Demo. Without keys the app starts in demo mode with a note instead of failing
  (the plan says "default Alpaca"). `--alpaca` forces Alpaca and falls back to the demo, with a
  status-bar note, when there is no key. A live-provider change in Settings → Brokers applies at once
  (new generation); a history-provider change applies after a restart, because each history
  provider has its own market cache (`market-alpaca.db`).
- **Empty bars answer → `NoData`, not `UnknownSymbol`.** Weekends, holidays and dates before a
  listing return no bars; treating them as an unknown symbol would hide real charts. An
  unknown-symbol *message* (400/404 naming the symbol) still maps to `UnknownSymbol`; a multi-symbol
  request that fails that way is retried per symbol.
- **Stream authentication by message** (`{"action":"auth",…}`), not by headers, so the key never sits
  in a reusable request object on the feed thread. Client messages are MessagePack too.
- **Corrections and cancels** publish a `LiveBar` with `refetch`: `HistoryService` clears that
  minute's coverage and reconciles it, whether or not the bar was stored yet (simpler than patching
  the forming bar, same result once the minute closes).
- **Trade conditions (SIP rules).** Each streamed trade's conditions (`c`) and tape (`z`) are mapped
  by `market::sip_trade_flags` to what it may update, using Alpaca's published matrix (Market Data
  FAQ, "How are bars aggregated?", from the CTS, UTP and TDDS specifications; the strictest rule of
  all conditions wins). Live 1-minute bars follow Alpaca's update rules, so they match Alpaca's own
  bars: odd lots, average-price, cash, contingent and similar prints add volume but move no price;
  official opens and closes move nothing; a minute with only volume-only trades makes no bar. The
  watchlist's last price and session range move only on qualifying trades (each trade carries the
  last qualifying price), and a snapshot whose latest trade doesn't qualify shows the latest minute
  bar's close.
- **Previous close** is cached from one multi-symbol snapshot when symbols are first subscribed with
  the SessionBar channel, and added to each `dailyBars` session event.
- **Refusals.** 402 (key rejected) and 409 (feed not entitled) stop reconnecting until the settings
  change; 406 (connection limit) reports capacity 0 and retries every 60 s, so `SnapshotRotator`
  keeps the watchlist fresh; 405 lowers the capacity to the acknowledged count; 407 reconnects and
  the gap is reconciled. Pings every 20 s; three missed pongs (e.g. after sleep) abort and reconnect.
- **Split check** reads the two newest final daily bars and re-fetches them once per instrument per
  day, two seconds after a chart opens. A ratio beyond 1% is acted on only when both bars agree or
  Alpaca's corporate actions confirm it within 2%; then the instrument's bars are purged and
  reloaded.
- **Secrets.** Windows keeps Credential Manager; Linux and macOS use QtKeychain 0.15 (libsecret,
  Keychain), from the system when CMake finds it, else fetched and built
  (`-DSWA_QTKEYCHAIN=AUTO|FETCH|OFF`). If the keychain fails, secrets stay in session memory only,
  with a note in Settings → Brokers; `APCA_API_KEY_ID` / `APCA_API_SECRET_KEY` are read when nothing
  is stored. Nothing is written to a plain file. On macOS an unsigned rebuild has a new code
  identity, so Keychain may ask again after a rebuild: choose **Always Allow**.
- **Symbols** come from the Nasdaq Trader files (refreshed daily, not weekly), with `/v2/assets` as
  the fallback; asset ids and the tradable flag are cached in `broker_contract`.
- **macOS.** While a stream runs the app holds an `NSProcessInfo` activity assertion
  (`base::ActivityAssertion`), so App Nap doesn't throttle heartbeats. A Finder-launched app gets a
  minimal `PATH`, so the toolchain search and the indicator builds also look in `/opt/homebrew/bin`,
  `/usr/local/bin`, `/opt/local/bin` and the Command Line Tools.
- **Load test.** `demo::LoadGenerator` publishes 5,000 messages a second (trades, quotes and option
  ticks over 200 stocks and an 80-row chain) from a feed thread; the hidden `[perf]` test (ctest
  `swa_perf`, 60 s, a separate CI step) checks zero dropped ordered events, in order, a bounded
  backlog, coalesced display updates and the latency percentiles.

### Still to confirm on the owner's machines

These exit criteria need hardware or accounts CI doesn't have and are not yet verified:

- AAPL 1m/5m/1h/1d charts from Alpaca with real keys, on Windows, Linux and the M4 Mac mini.
- The connection limit for the owner's plan (two instances streaming at once → 406 on the second).
- Running on the Linux desktop (`--demo`, `--build-indicators`), and the key surviving a restart
  (libsecret).
- On macOS: the Qt version used (Homebrew moves ahead of 6.8.3; code stays within 6.8 APIs),
  `buildmac.sh` natively, Finder launches with `--build-indicators` / `--prebuilt-indicators`,
  Keychain surviving a rebuild, streams with the window hidden for 10 minutes, and reconnection
  after sleep.
- The Nasdaq Trader symbol files' terms of use (public files, downloaded once a day for the user's
  own symbol list, never redistributed).

## Phase 4 Step 0 (go/no-go spike): status

Result of the documentation check: **IB's public pages don't document the wire format**, so the plan's
stop-and-re-scope rule applied. The owner then decided how to proceed (next section). **The spike then
passed on 2026-12-09 on Windows against paper** ("Step 0 results" below). Nothing under `src/ib/` or
`src/ibproto/` has been written yet.

| Source | Checked | What it documents |
|---|---|---|
| `interactivebrokers.github.io/tws-api/connection.html` | 2026-12-09 | The handshake only conceptually (a negotiated common version; `startApi`; `nextValidId`, `managedAccounts`). No bytes, no framing, no field layouts |
| Same site, `EClientSocket` reference | 2026-12-09 | Method signatures such as `reqHistoricalData(...)`: SDK API, not wire order. Marked deprecated in favour of IBKR Campus |
| IBKR Campus, "TWS API Architecture" (pasted by the owner) | 2026-12-09 | The protocol is "end-line-delimited" and requests "typically follow a pattern of indicating a message identifier, request identifier, and then directly relevant content". That is all: no handshake bytes, no length prefix, no terminator byte, no field order. It does not say "NUL", which the plan assumed, so the terminator and the length prefix are unconfirmed |
| IBKR Campus, other pages | 2026-12-09 | Automated fetch refused (HTTP 403). Only pages the owner pastes can be used |

Not found in any page read: the handshake bytes, framing, per-message field order, the protobuf transition
versions, and when `Decimal` sizes arrived. Those details exist in IB's SDK source, which the clean-room
rule excludes. No layout has been taken from memory of the SDK either.

The local TWS (`ntws.exe`) was running during the check but its API socket was not listening, so no
connection was attempted.

Options for the owner: (a) read IBKR Campus by hand and supply only the public wire-protocol pages;
(b) allow a narrow, recorded exception for wire layouts; (c) re-scope IB to a different route. See the
Phase 4 plan.

### Owner decision, 2026-12-09: sources allowed for the wire layouts

Public documentation alone does not cover the layouts, so the owner approved two sources in place of
"public documentation only" for IB's wire protocol:

1. **Loopback capture of the owner's own Python app** (using `ib_async`) against the owner's own **paper**
   TWS. A small local TCP relay logs the bytes. Captures hold account data: they stay outside the
   repository (scratch folder), are never committed, and no test fixture is made from them. Tests keep
   using synthetic, hand-written frames (`FakeIbServer`).
2. **`ib_async` 2.1.0 as a reference for message layouts and field order.** Licence: BSD-2-Clause,
   Copyright (c) 2019-2023 Ewald de Wit, (c) 2024 Matt Stancliff. It is read, not linked or vendored. Our
   C++ is written fresh; where a layout is taken from it, the code carries a comment naming the message,
   and `THIRD_PARTY_NOTICES.md` carries the notice. **The owner instructed that the lineage of `ib_async`
   (it descends from IB's own client library) is not to be assessed.** That decision is recorded here and not
   reopened by the implementation.

Still excluded: IB's SDK source (GPL per the owner), and the SDK-derived third-party page
`qe.jiucheng-zang.ca/ibkr-tws-protocol` (it says it mirrors the SDK field for field). A summary of that
page's headline facts was read second-hand by the assistant before this decision, and is not used as a
source: every layout below must come from a capture or from `ib_async`, and be confirmed by a capture.

Safeguards: paper account only; read-only requests plus one `whatIf` order preview (no order is placed);
Step 0 results record the server version negotiated, and the TWS build.

### Step 0 results (Windows, paper, 2026-12-09)

Run with the owner's Python app stack (`ib_async` 2.1.0) through a logging loopback relay against paper
**IB Gateway 10.50** (the `ibgateway/1050` install; the port was 4002). Captures are kept in the scratch
folder, not the repository, and the account id is masked in anything recorded.

| Check | Result |
|---|---|
| Handshake | Client sends `API\0` then a 4-byte big-endian length and `v157..178`. The server replies with a length-prefixed frame holding `178` and its time string. The client then sends `startApi` (id 71: version, client id, optional capabilities) |
| Framing | After the handshake every frame is a 4-byte big-endian length followed by NUL-terminated ASCII fields. This is the **text protocol**: no protobuf appeared in a session negotiated at 157..178. What the server does above 178, and whether it requires protobuf later, is unknown |
| On connect | The server sends `nextValidId` (9) and `managedAccounts` (15) first, then a stream of info errors (2104, 2106, 2107, 2158 are informational) |
| Contract details | `reqContractDetails` (out id 9) answered by `contractDetails` (in id 10) and an end marker (in id 52). One AAPL/SMART/USD request, one result |
| Historical data | `reqHistoricalData` (out id 20) answered by `historicalData` (in id 17): 41 hourly TRADES bars for `2 D`, `useRTH=0`, `formatDate=2`, with an empty end time |
| `whatIf` preview | `placeOrder` (out id 3, 114 fields at v178) with the what-if flag set returned `openOrder` (in id 5, 135 fields) carrying the margin changes. **No order was placed**: open orders were 0 before and after |
| Traps seen | A first `whatIf` call returned nothing while error 10349 ("Order TIF was set to DAY based on order preset") arrived with the order id: that error is a warning, not a rejection. Setting TIF explicitly gave the preview |
| Security note | The Gateway listened on `0.0.0.0:4002`, not loopback only. Restrict it in the Gateway settings (the plan's loopback default) |

Provenance of each layout used: observed on the wire in the capture and cross-read against `ib_async` 2.1.0
(`client.py`, `decoder.py`). **Step 0 passes**, with the limits: Windows only, one Gateway build, server
version 178. Still to do: the macOS Gateway/TWS handshake, a TWS (not Gateway) build, and the version
matrix. The decision on the supported range (a single version, 178, is the candidate) is made when
`swa_ibproto` is written.

### Phase 4 message inventory in `swa_ibproto`: what was confirmed how (server version 178)

Every message in the plan's inventory has an encoder or decoder. Each decoder reads every field and the
connection closes on any leftover (fail closed), so a clean live run against paper confirms a layout.

| Group | Messages | Confirmed |
|---|---|---|
| Connection | startApi, nextValidId, managedAccounts, error | Wire capture and live run |
| Reference data | reqContractDetails/contractDetails(+End), reqCurrentTime, reqHeadTimestamp, reqMatchingSymbols, reqSecDefOptParams/(+End), reqMarketRule | Wire capture and live run |
| History | reqHistoricalData/historicalData, cancelHistoricalData | Wire capture and live run |
| History | historicalDataUpdate (keepUpToDate) | `ib_async` only. Confirm in Phase 5 |
| Market data | reqMktData, cancelMktData, reqMarketDataType, tickPrice, tickSize, tickString, tickGeneric, tickOptionComputation, marketDataType, tickReqParams | Wire capture (delayed data) and live run |
| Market data | tickSnapshotEnd, reqTickByTickData/cancel, tickByTick | `ib_async` only (the paper account has no tick-by-tick entitlement). Confirm in Phase 5 |
| Account | reqAccountUpdates, updateAccountValue, updateAccountTime, accountDownloadEnd, reqAccountSummary/accountSummary(+End), reqPositions, positionEnd | Wire capture and live run |
| Account | position, updatePortfolio, reqPnL, pnl, reqPnLSingle, pnlSingle | `ib_async` only (no positions; no P&L reply seen). Confirm in Phase 7 with the read-only `[.ib-live]` check "a real paper TWS reports the portfolio messages" on a paper account holding positions |
| Orders | placeOrder (plain single-leg), openOrder (a what-if preview) | Wire capture and live run. No order was placed |
| Orders | cancelOrder, reqIds, reqAllOpenOrders, reqCompletedOrders, reqExecutions and their end markers | Requests sent live and answered with the end markers; the encoded layouts match `ib_async`. Confirm in Phase 8 with real paper orders |
| Orders | execDetails, commissionReport | `ib_async` only (no fills on the paper account). Confirm in Phase 7, which first shows fills (from orders entered in TWS), together with whether they arrive live for orders from outside the app ("a real paper TWS reports the portfolio messages") |
| Orders | orderStatus, completedOrder | `ib_async` only (no orders on the paper account). Confirm in Phase 8 with the first paper orders |
| Orders | Price conditions in placeOrder, openOrder and completedOrder (bracket plan B9) | `ib_async` 2.1.0 (`client.py` placeOrder, `decoder.py` openOrder and completedOrder, `order.py` PriceCondition), confirmed on paper on 2026-12-19 (decision 0018, "B9 paper spike"): the spike's placeOrder frames were taken and its openOrder frames read back as sent, and a completed-orders request then read 18 of its cancelled orders through their conditions, the connection reading every frame. Other condition kinds are not decoded (the rest of the frame is skipped, as before) |

Findings worth keeping:

- The server sends the literal `None` as an `openOrder` delta-neutral order type, followed by the eight
  delta-neutral fields: any non-empty type means they are present.
- `openOrder` is 135 fields for a plain order; `placeOrder` is 114.
- Greeks use markers for "not computed" (-1 for implied volatility, option price and underlying price; -2 for
  delta, gamma, vega and theta). A real put delta can be -1.
- The paper account has delayed market data for the API only: live ticks need the market-data subscription
  and an API-enabled entitlement (errors 10089, 10091, 10189 appeared).
- Orders with conditions are decoded only up to the condition count (`OrderInfo::has_conditions`): the
  adapter must not modify such an order.
- IB error codes outside 2100-2169 and 10349 are classified from the plan, not yet checked against IB's list.

## Phase 4 as built

- **Two targets** (decision 0010): `swa_ibproto` (Qt only, enforced by a CMake check) and `swa_ib`.
- **Server version**: exactly 178. The handshake offers `v178..178`, and any other answer is refused with a clear
  message and retried every 60 s (Step 0 showed 178 is what a current Gateway 10.50 accepts).
- **Connection**: `IbClient` runs a `Connection` on a `FeedThread`. Reconnect is `ReconnectPolicy` with
  1, 2, 4, 8, 16 s and then every 30 s (the plan said 1, 2, 5, 10, 30; `ReconnectPolicy` has a fixed factor).
  The heartbeat is `reqCurrentTime` every 30 s; no answer in 10 s drops the connection and reconnects.
- **Loopback only by default**: a host that is not this computer is refused unless "Allow a remote host" is set,
  and a remote connection reports that trading is disabled (`IbClient::trading_allowed()`).
- **Account kind**: `DU…` is paper, `U` followed by digits is live, anything else is unknown (never trades). The
  live pattern comes from IB's account numbering as the owner knows it; it has not been checked against an IB
  document, so only the `DU` prefix is confirmed (on the wire).
- **Pacing**: `IbPacer` is an admission hook on the shared `RequestScheduler` (new in this phase: a request that
  must wait is skipped while others go ahead). Rules: 45 messages a second, 40 open, no identical historical
  request in 15 s, 5 per contract in 2 s, 60 in 10 minutes. A pacing refusal (error 162) is to be mapped by the
  IB transport to status 429, which the scheduler already pauses for 60 s and re-queues (Phase 5).
- **Contracts**: `IbContracts` asks `reqContractDetails` and caches the answer in `broker_contract` (broker `ib`)
  for a day; concurrent callers of one symbol share one request. A stock is STK/SMART/USD with the primary
  exchange when it is a known IB venue; an option is OPT with the padded OCC symbol as `localSymbol`. No answer,
  or answers that cannot be told apart, resolve to nothing and are not cached. `liquidHours` and `timeZoneId` are
  kept in the row; copying them to the instrument row is done by Phase 5 when history needs them.
- **Status bar**: `Interactive Brokers: connected · paper DU•••468`.
- **Registry**: the entry provided no feature in Phase 4 (`features = 0`); Phase 5 adds history and live data.

### Version matrix (tested on paper)

| Host | Build | OS | Server version | Result |
|---|---|---|---|---|
| IB Gateway | 10.50 | Windows 11 | 178 | Handshake, reference data, history, market data (delayed), account queries, a what-if order preview and contract resolution all pass (`[.ib-live]`) |
| TWS | not tested | Windows | | The owner runs IBKR Desktop, which does not host the API socket. Gateway is the tested host; it serves the same API |
| IB Gateway | 10.50 | macOS 26.6.2 (MacBook Pro, M1 Pro) | 178 | 2026-12-12, paper: handshake, account requests, what-if preview, contract resolution and the portfolio messages pass (`[.ib-live]`). Not passed: reference data, history and market data, which returned error 162 ("Trading TWS session is connected from a different IP address") while the owner was logged into the live account. Not run: orders |
| IB Gateway or TWS | | macOS (Mac mini) | | To do: the owner runs `[.ib-live]` and `--ib` on the Mac mini, then this row is filled in |

On the MacBook the positionEnd frame at server 178 carried only its version field (`62|1`), the same as the decoder expects. An earlier failure of the portfolio test came from its counting handlers, which did not read their frames; this was fixed in the test and not in the decoder.

Still to confirm on the owner's machines: the Mac mini run above. The Gateway listened on all interfaces
(`0.0.0.0`), not only loopback; the owner may restrict it in the Gateway settings.

## Phase 5 as built (IB stock data; in progress)

Code in `swa_ib`: `ib_history` (`IbTransport`, `IbHistoryProvider`), `ib_live` (`IbLiveProvider`), `ib_symbols`
(`IbSymbolProvider`, `parse_liquid_hours`); tests in `tests/app/test_ib_data.cpp` (`[ib]` with `[history]`,
`[live]`, `[symbols]`, `[calendar]`, `[brokers]`). No message was added to `swa_ibproto`: Phase 4 had them all.

- **History through the shared scheduler.** `IbTransport` is a `market::HttpTransport` whose "requests" are IB
  requests: a URL names a prepared job, the job sends with a fresh request id on the feed thread, and answers use
  HTTP-like statuses (200 data, 204 nothing, 403 not entitled, 404 unknown contract, 413 too large, 429 pacing,
  0 not connected or no answer within 60 s). So `RequestScheduler` and `IbPacer` apply unchanged: error 162 with
  a pacing message is a 429 (60 s pause, re-queued), identical requests share one answer.
- **Requests**: TRADES, `useRTH=0`, `formatDate=2`, `endDateTime` UTC `yyyyMMdd-HH:mm:ss` (capped at now), asked
  by contract id. Duration: seconds up to a day for intraday bars, then days, then years beyond 365 days (IB's
  rule), always covering `[from, to)`; the bars are trimmed to it. "Time length exceed max" (162) halves the range
  and lowers `max_range_days` for that interval for the session.
- **Head timestamp**: `reqHeadTimestamp` (TRADES, extended hours) once per instrument, stored in
  `instrument.earliest_t`; a range wholly before it is answered empty without a request (HistoryService records it
  as empty coverage), a range across it is asked from it.
- **At start**: a fetch made before the connection is ready waits up to 20 s for it, then fails `disconnected`.
  A chart that failed this way loads again by itself when IB connects (`HistoryService` watches the provider's
  `BrokerStatusTopic`); other failures, such as not entitled, are not retried.
- **Option history** is answered `unavailable` (deferred by the plan).
- **Live**: one `reqMktData` line per granted stock with generic tick 375 (233 until 2026-12-15, below), never a
  regulatory snapshot; ticks 1/2/0/3 quotes, 14/6/7/9/8/4 session; trades from RT Trade Volume (tick 77), or from
  tick 4/68 (price only, no volume) where none comes (delayed data). Charts and an open ticket with trades get
  `reqTickByTickData(Last)` (AllLast until 2026-12-15) while the tick-by-tick pool has room (3 until measured;
  error 10190 lowers it); their RT Trade Volume trades are then ignored.
  `apply()` cancels only changed lines and sends new requests 200 ms after a cancel. After a reconnect the market
  data type and every granted line are requested again.
- **FinalBars**: `reqHistoricalData(keepUpToDate)` with an empty end time, 1-minute TRADES; the first answer's
  last bar is the forming one, and its finished bars not yet published are published as final (since 2026-12-15:
  they fill the minutes between a chart's history and the stream); each update publishes the forming bar
  (provisional); an update for a later minute publishes the forming bar as final; an update for a
  finished minute is ignored; an error ending the stream (or a reconnect) publishes a `refetch` for the minutes
  since the last finished bar and restarts the stream after 5 s (paced by `IbPacer`).
- **Snapshots**: per contract, `reqMktData` with snapshot on and an **empty** generic tick list, at most 4 at a
  time (the lines kept for them), cancelled and failed at their deadline (at most 11 s).
- **Lines**: the "lines" pool is the configured "Market data lines" (Settings → Brokers, default 100) less 4 for
  snapshots. Until measured, a keepUpToDate stream counts as a line (an intraday chart costs 2). Error 101 lowers
  the capacity for the session to the lines held; the value is kept (user setting `ib_learned_lines`,
  "configured:learned") only when no line was cancelled in the second before and it is at least 10, and only for
  the same configured number. `BrokerStatusTopic{"ib"}` carries lines used and capacity.
- **Entitlement (provisional)**: by default the session asks `reqMarketDataType(3)` (setting "Delayed data where
  not subscribed", on), since IB documents that real-time data still comes wherever there is a subscription.
  Delayed instruments show the feed state "delayed". 354 / 10089 mark an instrument not entitled (line freed, not
  asked again this session). To confirm by measurement, below.
- **Symbols**: the Nasdaq Trader master as before; a search with few local results asks `reqMatchingSymbols` at
  most once a second (a newer search replaces one waiting for its turn); only US STK in USD on NASDAQ, NYSE, ARCA,
  AMEX, BATS or IEX is kept, `BRK B` becomes `BRK.B`.
- **Calendar**: SPY's `liquidHours` (contract at most 12 hours old, New York time zone only) become `CalendarDay`s
  for `apply_overrides("ib")`; a request made before the connection is ready runs when it is.
- **Defaults**: the IB entry provides History and Live. Because its defaults (127.0.0.1:7497) are always filled
  in, IB counts as configured only when "Connect at start" is on; then it is the default for both (rank 0), and
  an explicit "Use for" choice is kept. `--ib` uses IB for history and live data for one run, with its own cache
  `market-ib.db`.

### Phase 5 measurements (paper TWS or Gateway; owner)

`tests/app/test_ib_measure.cpp` answers these from one run and prints a markdown report:
`SWA_IB_LIVE_PORT=4002 swa_tests "[.ib-measure]"`, optionally with `SWA_IB_MEASURE_OUT=<file>`. Close the app first
(market data lines are shared by every client of the account) and run it during US regular hours if possible. It is
read-only and places no order. It also lists the tick types an AAPL option sends when streaming (generic ticks
100,101,106) and as a snapshot, for Phase 6.

| Question | Provisional choice in the code | Result (paper TWS, 10 Dec 2026, 11:39 New York) |
|---|---|---|
| Does IB omit empty intraday bars? | Treated like Alpaca (gaps are quiet) | **Open.** AAPL traded every minute over 2 days; the one gap (20:00 to 21:00) is the break before the overnight session, and Alpaca's SIP bars have the same gap. Extended-hours history includes overnight bars from 21:00; the session filter leaves them out (counted as outside hours). Kept. |
| Volume units (tick 8 and history vs a known day; size multiplier) | Raw values, no scaling | **Shares, confirmed.** Daily bar 15,636,739 for 9 Dec (regular hours) against 31,878,207 on Alpaca SIP for the whole day: lower, not 1/100. The daily bar equals the sum of its 390 one-minute bars. Tick 8 was 1.30 times the sum of the day's one-minute bars: IB's TRADES history appears to leave out some trades, so IB and Alpaca volumes are not comparable. Kept. |
| Maximum duration per bar size | M1 7 d, M5 30 d, H1 180 d, D1 3650 d; halved on "too large" | **Raised** to the longest accepted, none refused: M1 30 d (29,786 bars), M5 180 d, H1 730 d (2 Y), D1 10950 d (30 Y). |
| Tick-by-tick limit, and whether it uses a line | 3, no line | **Not measured**: refused for lack of permission (10189, no real-time data for ISLAND STK). Kept. |
| Does keepUpToDate hold a market data line? | Yes (counted) | **Probably no**: the first answer came while all 100 lines were in use, but no update came in 75 s (no real-time stock data). Kept until measured with real-time data. |
| Does a snapshot hold a line until tickSnapshotEnd? | Yes (4 lines kept for snapshots) | **Probably no**: answered while every line was in use, but as delayed data (10167, 10197). Kept until measured with real-time data. |
| Market data lines | Configured 100; error 101 lowers it | 100 held when 101 came (the default is right for this account). |
| Split adjustment of TRADES history | Assumed adjusted; the provider-neutral daily check applies | **Adjusted, confirmed**: NVDA closed at 120.89 on 7 Jun 2024 (10:1 split on 10 Jun). |
| Effect of `reqMarketDataType(3)` on real-time subscriptions | Real-time kept (IB's documentation) | **Not measured**: the account has no real-time stock data for the API (10089); 10197 "competing live session" also came, which IB sends while the live user is logged in elsewhere. Kept. |
| Daily bars with formatDate 2: `yyyyMMdd` or epoch seconds | Both read | `yyyyMMdd`. Both are still read. |
| `historicalDataUpdate` time format (layout from `ib_async` only) | Epoch seconds | **Not seen** in 75 s (no real-time stock data). Kept. |

Still to measure, with real-time stock data for the API: the effect of type 3, tick-by-tick, and the line use of
keepUpToDate and snapshots. Log the live user out everywhere first (10197), or run on an account with the
streaming API bundle.

### Owner decision, 2026-12-15: IB trades filtered like IB's own bars

IB charts showed highs and lows (tails) that the same minutes on Webull, Alpaca and IB's own history don't have.
Alpaca's trades go through the SIP rules (`market::sip_trade_flags`); IB's went through no filter. IB documents
that its historical TRADES bars (and so keepUpToDate) leave out trades away from the best bid and offer (combo legs,
block trades, derivatives), while RTVolume (generic tick 233, tick 48) includes its "unreportable" trades and
tick-by-tick AllLast adds combo, derivative and average-price trades. Minutes built from those had the off-price
prints IB's bars leave out. Changed (superseding the provisional choices in "Phase 5 as built" and the plan's
Phase 5 items 2 and 3):

- **RT Trade Volume** (generic tick 375, tick 77, the same `price;size;time;total;VWAP;single` form as
  RTVolume) instead of RTVolume: it leaves out IB's unreportable trades. Its running total isn't used for the
  session volume, which stays tick 8's (the two would differ).
- **Tick-by-tick "Last"** instead of "AllLast". A print with the "unreported" attribute (mask value 2; the
  layout from `ib_async` 2.1.0's decoder, a reference under the sources allowed on 2026-12-09) adds volume only
  (`TradeUpdatesVolume`): it moves neither a bar's prices nor the last price.
- **IB's bar first on the chart**: while IB's keepUpToDate bar for a minute is shown, a newer trade moves only its
  close (and the high or low the close passes), never its high or low by itself; the minute's final bar replaces
  it as it is (`HistoryService::LiveMinute`, `hub::LiveBar::from_trades`).

Not done: the SIP rules on tick-by-tick `specialConditions`, whose codes haven't been seen on a live feed. To
confirm on paper with real-time data: that tick 77 comes for generic tick 375, and how often the unreported
attribute is set.

## Phase 6 as built (IB option chain; exit criteria on TWS still to run)

Code in `swa_ib`: `ib_options` (`IbOptionChainProvider`), option quotes in `ib_live`, and
`IbContracts::details()` (every answer to one request); tests in `tests/app/test_ib_options.cpp`
(`[ib][options]`, with `[live]` and `[service]`). No message was added to `swa_ibproto`.

- **Expiries**: the underlying resolves through `IbContracts` (cached), then `reqSecDefOptParams(symbol, "", STK,
  conId)`. Only the SMART answers count; their expiries (from today), strikes and every trading class become the
  `ChainSpec`. A class is standard when its multiplier is 100 and its name has no digit (`2AAPL`, `AAPL1` are not);
  `default_root()` picks the class. Errors are typed (200 unknown, 502/504 not connected, others "other"); no answer
  in 60 s fails the request.
- **Contracts**: one `reqContractDetails` per expiry and class (OPT, SMART, the expiry, the trading class, strike 0
  and right blank). Each answer becomes an `Instrument` from its OCC local symbol (compact code, expiry, strike,
  right, multiplier, trading class as `option_root`); answers without an OCC local symbol are skipped. Every
  contract's IB details go to `BrokerContractCache`, so streaming a row needs no further contract request. IB
  lists no open interest here.
- **Streaming rows** (`IbLiveProvider`): options are no longer suspended. A row is one `reqMktData` line with
  generic ticks `100,101,106`, publishing `OptionTickTopic` only (no quote or session topics): bid (0 is a value),
  ask, last, previous close (tick 9), volume, open interest (tick 22, or 27 for a call / 28 for a put), and IV and
  greeks from the model computation (tick 13, delayed 83) with origin `BrokerModel`, so the chain shows
  "IV/greeks: broker". Each update publishes the row's **accumulated** fields: IB sends one field per message and
  the chain's subscription keeps only the newest payload per 100 ms, so publishing single fields would lose most of
  them.
- **Snapshots**: options go through the Phase 5 snapshot path (no generic ticks); the fields arrive together as one
  `OptionTick` marked snapshot, with the model computation (broker IV and greeks) but without open interest ("—").
- **Capacity**: option rows use the `lines` pool like stocks (one line each); the chain's strikes menu reads that
  pool when the live provider has no `option_quotes` pool.
- **Choosing the provider**: the chain now follows Settings → Brokers "Use for: option chain" (IB, Alpaca or the
  demo), and a change takes effect at once (`OptionChainService::set_provider`, generations drop late answers).
  `--demo`, `--alpaca` and `--ib` force their provider for the run; demo mode always uses the demo chain. Contracts
  are stored in the run's market cache keyed by provider, and rows stream through the live provider (OCC codes for
  every provider). An instance no feature uses any more is stopped.

Measured on paper TWS (10 Dec 2026, AAPL 18 Dec 2026 347.5 call, real-time option data): 25 expiries and 149
strikes on SMART. Streaming, generic 101 sends open interest on the option as tick 27 (674) with tick 28 at 0, and
no tick 22: the code takes 27 for a call and 28 for a put, so the 0 is never shown. Ticks 1, 2, 4, 6, 7, 9, sizes
0, 3, 5, 8 and the model computation (13) arrive both streaming and as a snapshot; tick 24 (generic) is ignored,
IV comes from tick 13.

## Phase 7 as built (IB broker portfolio; exit criteria on TWS still to run)

Code: `IbAccount` in `swa_ib` (`ib_account`), `BrokerPortfolioService` in `swa_portfolio`, the Portfolio panel in
`swa_ui` (`portfolio_panel`), wired in `main.cpp`; tests in `tests/app/test_ib_account.cpp` (`[ib][account]`) and
`tests/app/test_portfolio.cpp` (`[portfolio]`). No message was added to `swa_ibproto`.

- **Requests** (on every connection, while the account is started): `reqPositions`; **one** `reqAccountSummary`
  (group All, tags `NetLiquidation,TotalCashValue,BuyingPower,MaintMarginReq`); `reqPnL` for **each** account;
  `reqAccountUpdates` for the account the panel shows (the first account in the All view; switching unsubscribes the
  old one first); `reqExecutions` with an empty filter; `reqPnLSingle` per position up to 50. Stopping cancels all
  of them, so the summary subscription (IB allows 2 across clients) is freed.
- **Conversions**: option average cost ÷ multiplier; symbols to the app's (`BRK B` → `BRK.B`, the padded OCC local
  symbol → compact, or OCC built from the contract fields when there is none); positions other than STK and OPT keep
  IB's name, with "(CASH)"-style description, and get no instrument, live mark or chart. IB's "unset" (DBL_MAX) reads
  as missing ("—"). Account values in "BASE" are ignored (they repeat the totals).
- **Positions** are published only after `positionEnd`, as one list per broker, coalesced over 100 ms; a closed
  position (quantity 0) is removed and its `reqPnLSingle` cancelled. The connection lost clears everything.
- **Fills from outside the app**: a position whose quantity changes with no live `execDetails` (request id -1) for
  that contract within 3 s makes `IbAccount` ask for the executions again (logged). Executions merge by exec id; a
  commission report re-publishes its execution with the commission.
- **Paper or live** (`ib::paper_flag`, used for `BrokerStatusTopic`): the account id decides (`DU` paper, `U` and
  digits live, anything else Unknown, `DF` included until confirmed); a live id on 7497/4002 or a paper id on
  7496/4001 is Unknown, logged as an error. Other ports: the id alone.
- **Live marks** (`BrokerPortfolioService`, while the panel is shown): Portfolio demand now carries quotes
  (`default_channels`). A mark is the mid when both sides are fresh, else the fresh last; fresh means **from the
  stream** (a snapshot never marks, since a delayed snapshot can't be told from a real-time one) within the setting
  (Settings → Charts → Portfolio, default 15 s), and the instrument's feed is not "delayed". A mark is shown while it
  is newer than IB's values, with a blue dot and a tooltip (basis, age).
- **Views**: All sums the accounts' summaries only when every account reports a value and all share one currency
  ("mixed currencies" otherwise); % of net liquidation is of the account's own, or of the All total, and "—" across
  currencies. The panel remembers its account; the Account column shows only in the All view. Context menu: chart
  (the underlying for an option) and Add to watchlist.

Still to run on TWS paper (owner): `SWA_IB_LIVE_PORT=7497 swa_tests "a real paper TWS reports the portfolio
messages"`, read-only, with paper positions in place and `SWA_IB_WAIT_FILL_S=120` while filling an order in TWS. It
reports whether `position`, `updatePortfolio`, `pnl`, `pnlSingle`, `execDetails` and `commissionReport` decode with
these layouts, whether an option's average cost is per contract, the execution time format, and whether a fill from
TWS arrives live. Then the exit criteria (positions and summary match TWS's Portfolio window; fills appear).

## Phase 8 as built (single-leg trading; paper exit criteria on TWS still to run)

Code: the `swa_trading` module (L6, `src/trading/`: `OrderJournal`, `OrderService`), `DemoBroker` in `swa_demo`,
`IbOrderRouter` in `swa_ib` (`ib_orders`), `market::MessageBucket` in `swa_market`, the ticket and the Orders window in
`swa_ui` (`order_ticket`, `orders_panel`, Settings → Trading in `dialogs`), wired in `main.cpp`. Tests:
`test_trading.cpp` (`[trading]`: OrderService, the journal, the dispatch and crash gates), `test_trading_ui.cpp`
(`[trading][ui]`), `test_ib_orders.cpp` (`[ib][orders]`) and the conformance suite (`broker_conformance.hpp`, run by
`test_broker_conformance.cpp`, `[conformance]`). No message was added to `swa_ibproto`; `Connection` gained an
outgoing hook (so the rate limit stays out of the protocol layer) and `raise_next_id`.

- **Namespace**: the module's namespace is `swa::orders`, not `swa::trading` as the plan wrote: inside `swa`,
  `trading::` then named the module instead of NTF's global `trading` namespace, and broke every header that uses NTF
  types once both were visible.
- **Journal** (user database version 2): `order_event` gains `account`, `broker_order_id`, `perm_ref` and
  `corrects`; `order_current` leaves out executions a correction replaced. An op is committed (`StoreWriter::run`
  now reports whether the batch committed) before it is handed to the router; a failed commit sends nothing.
- **Journal** (user database version 3, after the journey findings): the plan's `order_op.perm_id` is dropped. IB assigns
  the permanent reference after the op is recorded, so it was never written; every event carries it in
  `order_event.perm_ref`. `order_op.client_id` records the API client the op is sent as (IB), and the order service refuses
  an amend or cancel of an order placed as another client, because an IB order id names an order only for its client.
  `order_event.op_id` is the last op recorded for the order when the event was written, not the op the event answers
  (`docs/RUNTIME_MODEL.md` §4.2). `order_event.remaining` keeps what the broker reports is left to fill (IB's figure; for
  Alpaca, whose order has no such field, `qty` less `filled_qty`) for diagnosis; the app never reads it.
- **OrderService**: the only validator, for places and amends, re-run at submit against the current state. A
  confirmation is bound to the payload hash, the connection generation, the account and its `PaperFlag`, and expires
  after 30 s. No acknowledgement within 10 s makes the order Unknown; a reconciliation runs once per connection
  generation when the broker reports "connected", and on Refresh. Unknown orders survive restarts and block a duplicate
  of themselves until resolved; Mark resolved is a `local` event. Orders from outside the app get the ref
  `ext:<broker>:<perm or id>` and are read-only. Settings keys: `trading_enabled` (per broker/account),
  `trading_accounts_seen`, `trading_max_contracts` / `_shares` / `_notional`.
- **IB**:
  - Order ids come from the request counter, raised above every id of this client in open orders, statuses and
    executions. Other clients' ids show as `c<client>:<id>`.
  - Capabilities: LMT and MKT, DAY, preview, whole shares, options, modify keeps the id, commission reported.
  - `resolve` sends to SMART with the SMART market rule as the tick ladder (`reqMarketRule`, cached per rule; the
    contract's minimum tick if TWS doesn't answer within 5 s). The contract cache rows now keep `validExchanges` to
    pair each exchange with its rule; older rows use a rule shared by every exchange, else the minimum tick. An option
    is standard when its multiplier is 100 and its symbol is the OCC root; anything else is declined.
  - Preview is `whatIf` (minimum and maximum commission, initial margin change, equity with loan after; DBL_MAX is
    unset).
  - Dispatch refuses an op from an earlier generation (a reconnect, or TWS's own link to IB restored after 1101/1102)
    and reports "sent" only after the socket write.
  - Every outgoing message goes through `market::MessageBucket` at 45 a second, orders first. Queued orders are
    dropped, never replayed, when the connection ends.
  - Statuses: PendingSubmit/ApiPending → Submitting; PreSubmitted/Submitted → Working, or PartiallyFilled once
    something has filled; **Inactive → Unknown** (TWS isn't working the order, but it can become active again, so it
    is never a final state; the Orders window shows it as Unknown with the status kept).
  - **Errors, by `ibproto::classify_error` and by whether IB has reported on the order**: 202 → Cancelled. Notices
    (399, 10349, 21xx) are warnings. 161 and 10147-10149 are refusals of a cancel (`OrderUpdate::refused` = Cancel).
    Every other order-scoped error, **201 included**, is a **refusal of the change** (`OrderUpdate::change_refused`,
    with `warning_only`) when IB has already reported on that order id (an `orderStatus` or `openOrder` was seen), and a
    Rejected only before that, and only for an explicit rejection (201, `ErrorClass::OrderRejected`): any other
    unclassified error before the acknowledgement makes the order **Unknown** (it may be held or working) and the
    order service reconciles, so the owner can't resubmit it by mistake (the duplicate guard blocks an Unknown order,
    not a Rejected one). 201 is also how IB refuses a modify, so after the acknowledgement the order's own status (or
    the completed orders) says whether it ended. The router never ends a
    working order on an error. `OrderService` backs this up: an error-only Rejected on an order that has a permanent
    reference makes it Unknown (journaled) and starts a reconciliation, never a final Rejected. `OrderService` undoes a pending amend or cancel on a refusal (the state goes back to what it was, and
    the restored state is journaled) and starts a reconciliation. 321 with "read-only" blocks trading until the next
    connection. 1100 blocks it until 1101/1102. The ids the router maps to orders (`refs_`, and the set of ids IB has
    reported on) are forgotten when the connection is lost; open orders refill them.
  - Reconcile is `reqAllOpenOrders`, `reqCompletedOrders(false)` and `reqExecutions`, with a 15 s limit; `IbAccount`
    publishes the executions and recognises corrections.
  - Test connection now says that orders need Read-Only API unticked.
- **Amend acknowledgement and final states** (`OrderService::on_update`, `orders::fold_state`):
  - An amend is acknowledged only by an update that **carries the order's details** and whose quantity and price are
    the amend's. A status without details, or an openOrder with the old details, leaves the order PendingReplace and
    the 10 s wait running; the wait is stopped only by an update that resolves the pending change (acknowledged,
    refused, or the order ended). The wait also starts when the order is handed to the router, not only on its send
    report.
  - **The dispatch deadline** (`OrderOp::deadline`, wall clock): `OrderService` sets it to the hand-off plus the
    acknowledgement wait less a margin (a fifth of the wait, at most 2 s). The router must answer `dispatch` with sent
    or refused by then, and must not write after it: `IbOrderRouter` has a timer at the deadline and a last check on the
    feed thread immediately before `send_order`, decided through one atomic gate, so an op is either refused (nothing
    written) or going to be written, never both: waiting, queued in the rate limit, writing, or refused.
    **The check is repeated where the write happens** (X1): the feed-thread step re-checks the connection generation,
    `trading_blocked()` (so TWS's own link to IB being down, 1100, which doesn't change the generation, and Read-Only
    API) and the deadline, and `MessageBucket::push` takes a `still_valid` callback that runs when the frame is taken
    from the queue, so time spent waiting for a rate-limit token counts; a refused frame costs no token. A slow contract lookup (an order from the journal after a restart has
    no cached contract; `IbContracts` has no timeout) therefore can't write a modify after the owner was told the order
    was not sent. A cancel needs no contract, so it skips the lookup. An op without a deadline gets the router's own
    30 s. The order is Unknown only if a router breaks this and never answers.
  - An error-sourced Rejected while an amend or cancel is pending is the broker refusing the change. A Rejected that
    only an error said (`final_from_error`) is not durable: the broker's own evidence (an order that is working, an
    execution) overrides it, in the running app and when the journal is replayed. `OrderJournal::load` uses the same
    rule (`fold_state`): a final state stays, a late status after Filled changes nothing on reload, and a restored
    state is journaled so a refused amend doesn't reload as Rejected.
  - **A pending amend and a pending cancel are tracked apart** (`TrackedOrder::amend_waiting`, `pending_cancel`,
    `pending_amend`): the order shows PendingCancel, else PendingReplace, else the state it had before the first
    change. A refusal undoes only the change it names (a cancel's 161 and 10147-10149 name it; with one change pending an
    unnamed refusal is that one; with both pending and none named, neither is undone and the wait goes on). What is
    still pending, or Submitting, gets its wait started again from the undo, so an order never sits in a pending state
    without a timer. A refused dispatch undoes only its own op, and puts the order back only if it still shows the
    pending state that op set (not a Filled or Cancelled order). The journal agrees: an app-made non-final state after an
    error's Rejected overrides the error on reload (`fold_state`).
  - **An amend that may still land** (the modify sat in a TWS precaution dialog, or its acknowledgement was lost):
    after the wait ended in Unknown, the broker reporting the order with other details is not proof the amend failed.
    `pending_amend` stays, and the covered-close netting counts the larger of the order's quantity and the amend's,
    until the details match the amend (then it is the order's request), the order ends, or an error refuses the change.
    What is displayed follows the broker; what is netted does not. While one is unconfirmed a new amend is refused
    (`order.amend.pending`; the Orders window shows "amending"), so two modifies can't be in flight; the way out is a
    cancel. After a restart the last recorded amend is treated the same way, with the largest quantity any recorded op
    asked for as the floor (`JournalOrder::max_quantity`). Amending a partly filled closing order compares what is left
    (`total - filled`) with what can still be closed. A cancel needs a known paper/live flag like any order (only the
    trading switch and the live sign-off are waived).
  - `TrackedOrder::filled()` is the executions' total (a correction can lower it); the status's count is used only
    until the first execution arrives.
- **Order service rules added in review**: cancels (and Cancel all) need only an unblocked router, a live
  connection and the account on the login: not the account's trading switch, the live sign-off or a known paper/live
  flag (cancelling only reduces risk); Cancel all includes orders whose amend is pending. A preview goes through the
  same account checks as an order before anything is sent. Executions are matched to orders by the permanent
  reference whenever both sides have one, then by the broker order id (with the client id for other clients' ids,
  `ib::order_id_text`). A closing fill stays in the covered-close netting until a complete position list **as of a
  later time** arrives, on **local clocks only** (`Execution::received` is the local time the live report arrived, 0
  for a replay or a journal row; `PositionList::time` is the list's local as-of time). IB reports an execution before
  the position it changes, so `IbAccount` keeps the list's as-of time just before the oldest live execution whose
  position message (same account and contract) has not arrived, and moves it to the publish time when it does; a fill
  whose position message never comes is released after `kExecHoldCapMs` = 15 s. IB's own execution clock (second
  resolution, its own skew) takes no part. `IbAccount::execution_time` no longer reads a zoneless execution time as
  this computer's local time: IB gives it in TWS's login time zone, which the API doesn't say, so only the UTC form,
  a zone suffix or epoch seconds are read, anything else is 0 and the display uses the time the report arrived. On 1101/1102 `IbAccount` cancels and asks for the positions again and the
  list is incomplete until positionEnd (the held positions can have changed during the outage). A position list is used only on the router's own connection
  generation (`IbClient::connection_generation()` is both the router's generation and the list's). The heartbeat goes
  in the orders lane and its timeout starts when it is written.
- **Round 3 (final safety review)**:
  - *Several fills of one order.* `IbAccount` keeps, per account and contract, the live executions whose position message hasn't
    come (receipt time and signed quantity, oldest first), not one time. Each position message takes the change in the position
    off them, oldest first; the list's as-of time stays before the oldest left, and the hold ends only when nothing is left
    (the 15 s cap still ends it). A sell of 100 that fills 40 then 60 is not released by the message for the 40.
  - *The position message first (2026-12-28).* The two messages race, and the position can come ahead of its execution. The fill
    was then held although the list had it, and counted twice for up to 15 s: a partly filled sell of all that was held read as
    more than can be closed (and, for a call, as uncovered) in its Modify ticket. A change no waiting fill explains is now
    remembered for `kEarlyPositionMs` = 250 ms, and a live execution of the same sign on the same position takes its quantity
    off it before anything is held. Seen once on paper and reproduced over the fake TWS; the lag on a real IB connection isn't
    measured, so the log says how many ms ahead the position came (also up to 3 s, when it is too long before to be used).
    - The limit: a trade made outside the app can't be told from the app's own fill. One that comes up to 250 ms before a fill is
      taken for it, and the list then says too much is held until the fill's own position message arrives. In a run of fills
      each less than 250 ms after the last position message this repeats for each. In those moments a close larger than what is
      free can pass the check. (Before this the same was so when the outside trade's message came after the fill.)
    - A hold that ended at the 15 s cap still takes a late position message for `kLateHoldMs` = 60 s: it is that fill's, and
      left over it would have been taken for the next one's. Not when a change like the fill's came more than 250 ms and up
      to 3 s before it: that was probably its message, so nothing will take this hold off, and kept past the cap it would
      take the next fills' messages and leave each of them held for 15 s.
    - The change is counted from the last *position* message: `updatePortfolio` can show a new position first, and the position
      message then looked like no change, which left its fill held for the full 15 s.
  - *A lookup pending when an instance is released.* `BrokerContractCache::resolve` hands the fetch a completion that holds a
    lifetime token weakly: after the cache is destroyed (an IB instance released while the event loop runs, with the failed
    lookups queued to the GUI thread) it does nothing, and the merged callers are never called.
  - *Status before execution.* A closing order out of the working netting (Filled, Cancelled) still holds back what its status
    says filled and its executions haven't yet shown, until they arrive.
  - *An error that isn't a known refusal* (`OrderUpdate::refusal_certain`: 161, 10147-10149, 110, 111, 201) on an acknowledged order with an
    amend pending stops the wait but keeps the amend in the netting (and blocks a second amend) until details match it, a certain refusal arrives (IB 104, 105, 135, 110, 111 for a modify; a 201 after the acknowledgement is not certain), or the order ends.
  - *Resync.* `IbAccount` takes the connection generation for a position list when it clears and re-requests, under the same lock,
    so an old complete list can't be published under the new generation.
  - *Inactive and Unknown.* Inactive maps to Unknown, and an order can stay Unknown until the reconciliation shows its state or the
    owner uses Mark resolved; a resolved order stays out of the netting (the owner has said what became of it), so Mark resolved is
    never a way to keep a close covered.
- **A live market order's own quote age** (`OrderService::Limits::market_quote_max_age_s`, setting
  `trading_market_quote_max_age_s`, default 5, clamped 1-15, a field in Settings → Trading): the strict check on the
  price of a live market order uses it, not the portfolio's display freshness (`portfolio_mark_freshness_s`, up to
  600 s), which paper estimates and the "through the market" notice keep.
- **Demo broker**: paper fills against the synthetic bid/ask (limit orders when crossed, market orders at the
  estimate), positions, summary and fills; a replace mode (new id on amend, no preview, no commission); faults for
  tests (dropped acknowledgements, duplicate and delayed events, refused dispatch, a dispatch that never answers, a
  dispatch that waits before it writes and refuses past the op's deadline).
- **UI**:
  - The ticket opens through the account's router (`resolve`) and shows the quote with each field's age, the provider,
    and "snapshot" or "DELAYED" when they apply.
  - It lists `validate()`'s results: refusals, warnings with acknowledge boxes, notices, and passes in green. A
    refusal caused by a setting links to Settings → Trading.
  - The limit box steps along the ladder; Mid rounds to the passive side.
  - The confirmation counts the 30 s down on the wall clock. Its default button is Cancel, so Enter never places an
    order.
  - Amend opens the ticket in amend mode (quantity and price only).
  - The Orders window is registered closed below the charts (View → Orders) and is built only when an order router
    exists, like every trading entry point.
- **Live sign-off**: `trading.ini` in the data folder, `[trading] live_signed_off=true`, read at start and never written.
- **Conformance suite**: the shared suite checks the router contract (resolve, place, amend under the broker's model,
  cancel, partial and full fills as executions, corrections, refusal of an earlier generation, reconcile) for the demo
  broker in both modes and for IB over the fake server. The dispatch and crash gates, duplicate and late events and the
  `PaperFlag::Unknown` refusal are OrderService behaviour, tested in `test_trading.cpp` over the demo broker; IB's
  status and error mapping, the message limit and the id floor are in `test_ib_orders.cpp`.

Still to run on TWS paper (owner), on Windows and the Mac mini: the exit criteria (buy one option contract with a
limit order, amend, cancel, buy at market in regular hours, close), the crash gate's kill-and-restart run, and the Mac
sleep test. The first paper orders confirm the `orderStatus` and `completedOrder` layouts (table above), and whether
`reqAllOpenOrders` lists TWS's own orders without the Master API client ID.

## Phase 9 dropped (owner decision, 2026-12-15)

Phase 9 (Tools → Compare data sources, a `CompareService` and pass/fail against pre-agreed thresholds) is dropped.
Nothing was built, and no thresholds were agreed. The plan's Phase 9 section has the reasoning. In short:

- **Cost:** the Alpaca real-time plan (SIP and OPRA) costs about $100 a month, against $4.50 a month for the owner's IB
  real-time data. The Alpaca plan is monthly, so cancelling it can be undone.
- **IB works for the owner:** IB real-time API data was bought and checked on 2026-12-15. The owner day trades on
  narrow chains, within IB's ~100 lines.
- **The metrics were one-sided:** IB bid and ask ticks carry no provider time, and tick-by-tick trades are timed in
  whole seconds, so lag couldn't be compared fairly.
- **The tool was costly:** running both providers at once would need a delivery path that keeps the compared
  provider's ticks out of the charts and the market cache, for a one-off decision.

What decides instead is the owner's Linux route: IB Gateway on Linux one machine at a time (IB allows one session per
username), or an SSH tunnel to the main machine's Gateway with its own client ID. Once Linux has IB data, the Alpaca
data plan is cancelled. Alpaca's "Market data plan" is then set to Basic, and the Alpaca account keeps trading with IEX
and indicative data and no live market orders (0013).

## Limitations

- IB has no history for expired option contracts; Alpaca option bars start in February 2024.
- IB symbol search by prefix is limited, so the full list comes from public Nasdaq Trader files,
  refreshed daily.
- Alpaca Basic streams at most 30 symbols (IEX); the rest of the watchlist is refreshed by
  snapshots.
