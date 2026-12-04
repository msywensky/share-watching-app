# 0009 — Interactive Brokers and Alpaca replace EODHD; US stocks and options

**Status:** proposed (owner direction, 4 Dec 2026). Supersedes the EODHD-specific parts of 0007 and
0008, and the FX and minor-unit parts of the design.

## Context

- The owner trades US stocks and, mostly, US equity options through Interactive Brokers (IB) and
  Alpaca. No forex, no non-US markets. EODHD is not needed at all.
- Both IB and Alpaca supply consolidated SIP stock data, and IB supplies OPRA options data. The
  owner's fees for both are waived because of trading volume.
- **The goal is to cancel Alpaca if IB is enough.** So IB is the primary provider for everything, and
  Alpaca is a second implementation of the same interfaces. The app must also run with IB alone.
- Wanted: an option chain for a stock, with a dropdown for the expiry and one for how many strikes,
  and choosing a contract from it to trade.

## Decision

### Remove

- `src/eodhd/` (client, request planner, WebSocket manager, plan probe), `PlanMonitor`,
  `ExchangeDetailsLoader`, the EODHD key, `--eodhd` and `--check-plan`.
- `src/sources/` (the free-source gap filler). It exists only because EODHD publishes intraday
  history hours late. IB and Alpaca serve history up to the current bar.
- From 0008: the "not yet published" state, the `no_trade` empty-row table, closing-auction and
  out-of-hours handling for non-US exchanges. Kept: placeholders for real holes, incomplete-bar
  flags, and indicators that see missing bars.
- FX: minor units, USD triangulation and the live FX feed. The base currency is USD. If an IB account
  reports in another currency, one daily rate is enough for the Portfolio total.
- Demo mode stays (the offline test harness), reduced to US stocks and options.

### Provider model

`market::IHistoryProvider`, `ISymbolProvider` and `ILiveProvider` stay. New interfaces:
`IOptionChainProvider`, `IBrokerAccount` (positions, fills, cash) and `IOrderRouter` (preview,
place, modify, cancel, status). Each provider implements what it can. A per-feature setting picks
the provider, IB by default, so Alpaca can be switched off feature by feature and then removed.

| Need | IB (primary) | Alpaca (optional) |
|---|---|---|
| Stock history 1m–1d | `reqHistoricalData`, TRADES, `useRTH=0` for extended hours. Strict pacing for small bars; the local store's read-through keeps requests low | `/v2/stocks/bars`, SIP, back to 2016 |
| Live stock data | `reqMktData` through the slot allocator; capacity = account's market-data lines (100 by default) | SIP WebSocket |
| Symbol list and search | `reqMatchingSymbols` while typing; full list from Nasdaq Trader's public symbol directory files, refreshed daily | `/v2/assets` |
| Trading calendar | Built-in NYSE rules (holidays, early closes) checked against `ContractDetails.tradingHours`/`liquidHours` | `/v2/calendar` |
| Splits | IB TRADES bars come already split-adjusted. A stored bar that disagrees with a refetch invalidates that symbol's cache | Corporate actions API |
| Option chain | `reqSecDefOptParams` (expiries, strikes), then `reqMktData` per contract for quotes, greeks and IV (`tickOptionComputation`) | Option chain snapshots: the whole filtered chain in one request |
| Option history | `reqHistoricalData` on the contract; nothing for expired contracts | Option bars, from Feb 2024 only |
| Positions, fills | `reqPositions`, `reqExecutions`, `reqAccountUpdates` | Positions and account activities |
| Orders | `placeOrder` (with `whatIf` preview), `cancelOrder`, `openOrder`/`orderStatus` | Orders API |

### Instruments

`Instrument` drops EODHD exchange codes. The key is the US ticker for stocks and the OCC symbol for
options, with fields for underlying, expiry, strike, right (call/put), multiplier and the IB `conId`
(resolved on first use and stored).

### Option chain window

- Pick a stock (or follow the active chart's link group). Dropdowns: **expiry** (every listed
  expiry, with days to expiry) and **strikes** (e.g. 5, 10, 20, 40 or all, centred on the money).
- Calls on the left, puts on the right, strikes in the middle. Columns: bid, ask, last, volume, open
  interest, IV, delta (more greeks as optional columns). In-the-money rows shaded.
- From IB, every visible contract takes two market-data lines (call and put) from the same
  allocator as watchlists and charts. The chain gets priority while it is in view; if lines run
  short, the rows furthest from the money switch to snapshots, with a note. A wide chain of 40
  strikes takes 80 lines, which is most of the default 100. **This is the main test of whether IB is
  enough without Alpaca.**
- Clicking a contract opens it in a chart or adds it to the watchlist. *Trade* opens the order
  ticket.

### Trading

Placing orders is new and moves real money, so:

- Trading is **off** until switched on in Settings, per account, and the app starts on the **paper**
  accounts (IB paper port 7497/4002, Alpaca paper endpoint) until the owner chooses live.
- The order ticket defaults to a **limit** order at the mid price. It shows bid, ask, mid, quantity ×
  multiplier, estimated cost, and IB's `whatIf` margin and commission before submitting.
- Every order needs an explicit confirmation showing account (paper/live), side, quantity, contract
  and price. No one-click or hot-key trading in the first version.
- Order status, fills and rejections are shown in an Orders window and written to the log. Account
  numbers are partly masked in the log, and nothing order-related is sent anywhere except the broker.
- A submitted order that has not been acknowledged is shown as *unknown* and never re-sent
  automatically.

### Connections

- IB: host, port and client ID for a running TWS or IB Gateway (no secret). Shown in the status
  bar. Reconnects after the daily restart. "Market data in use elsewhere" (10197) and "not
  subscribed" (354) are reported, not retried in a loop.
- Alpaca: API key ID and secret in the OS keychain, as the EODHD key was.

## Order of work

1. Remove EODHD, the gap filler, FX and the non-US code. Keep demo mode and the tests passing.
2. IB stock history, live data, symbols and calendar. The app is usable with IB only.
3. Option instruments and the option chain window (IB).
4. Positions and fills from IB into the Portfolio.
5. Order ticket and Orders window on IB paper trading.
6. Alpaca providers for the same features, then compare the two side by side to decide whether
   Alpaca can be cancelled.

## Open questions

- Single-leg orders only at first, or spreads (IB combo / BAG orders, Alpaca multi-leg) from the
  start?
- Order types beyond limit and market: stop, stop-limit, brackets, time in force?
- The account's market-data line limit (IB shows it as the "max number of market data lines").
  Quote Booster packs raise it.
- TWS API licence terms for including its C++ client in an Apache-2.0 repository, against writing a
  small client over `QTcpSocket`.

## Limitations

- IB has no history for expired option contracts.
- IB symbol search by prefix is limited, so the full list comes from public files that need a daily
  refresh.
