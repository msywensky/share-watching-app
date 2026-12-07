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
   comparison, against thresholds agreed before results are collected.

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
  `order_event` (executions idempotent by `exec_id`); `order_current` derives the state; previews
  go only to `order_preview`. An order that can't be proven filled, cancelled or rejected stays
  **Unknown** across restarts and is never resent automatically.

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

## Limitations

- IB has no history for expired option contracts; Alpaca option bars start in February 2024.
- IB symbol search by prefix is limited, so the full list comes from public Nasdaq Trader files,
  refreshed at most weekly.
- Until Phase 2 the app runs in demo mode only. Don't publish a release between Phase 1 and Phase 2.
