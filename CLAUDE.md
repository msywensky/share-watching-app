# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project state

Share Watching App (SWA) is a Qt 6 / C++20 desktop charting app being rebuilt around **Alpaca** and
**Interactive Brokers** (option chains, a broker-only portfolio, single-leg trading).

- **Phase state** (what is built, merged, and still waiting on the owner's checks): `docs/STATUS.md`. Update it in the
  same change whenever a phase changes state.
- **Phase scope** (what each phase must do; the source of truth for that work): `docs/ib-alpaca-trading-plan.md`.
  Alpaca trading has A0 to A5: `docs/alpaca-trading-plan.md` (decisions in `docs/decisions/0013-…`).
  The trade history page has its own phases, H0 to H8: `docs/trade-history-plan.md` (decisions in `docs/decisions/0015-…`).
  Trades on the charts have C0 to C4: `docs/chart-trade-overlays-plan.md` (decisions in `docs/decisions/0016-…`).
  Quick Trade on the option chain has Q0 to Q4: `docs/quick-trade-plan.md` (decisions in `docs/decisions/0017-…`).
  Bracket orders on the chart have B0 to B10: `docs/bracket-orders-plan.md` (decisions in `docs/decisions/0018-…`).
  Alpaca brackets (stocks finished, options added) have AB0 to AB7: `docs/alpaca-bracket-orders-plan.md` (decisions in
  `docs/decisions/0019-…`).
  TP / SL on Quick Trade has QB0 to QB6: `docs/quick-trade-tpsl-plan.md` (decisions in `docs/decisions/0020-…`).
  DRY and efficiency fixes have DE0 to DE9: `docs/dry-efficiency-plan.md` (decisions in `docs/decisions/0021-…`).
  A chart in the watchlist has W0 to W3: `docs/watchlist-chart-plan.md` (decisions in `docs/decisions/0022-…`).
  Add exits to a held position has X0 to X7 and X9: `docs/add-exits-plan.md` (decisions in `docs/decisions/0024-…`).
  Chart and Analysis tabs in the watchlist have WP1, WP2 and WA0 to WA8: `docs/watchlist-analysis-plan.md`
  (decisions in `docs/decisions/0025-…`).
  Recorded decisions: `docs/decisions/0009-…`.

EODHD, the gap filler and FX are gone. Alpaca provides stock history, live streams, symbols (with the Nasdaq Trader
files) and the calendar. Providers are chosen through `market::BrokerRegistry` (Demo, Alpaca, IB; IB is the default once
"Connect at start" is on). Without Alpaca keys the app runs in demo mode. Follow the plan's phase order and decisions.

Design decisions and deviations from the original design live in `docs/decisions/` (0002 lists the
implementation choices: GUI-thread networking, one SQLite connection per database, `QT_NO_KEYWORDS`, …).
`docs/requirements-traceability.md` maps requirements to code and tests; keep it updated.

## Build

Every build puts executables, Qt DLLs and a self-contained runtime tree in `<build>/bin`
(`share/swa/{tzdata,indicators,templates,plugins}`, `sdk/`). Nothing is read from the source tree at run time.

```powershell
# Windows, MinGW (the README's verified configuration)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/mingw_64 `
      -DCMAKE_C_COMPILER=C:/Qt/Tools/mingw1310_64/bin/gcc.exe -DCMAKE_CXX_COMPILER=C:/Qt/Tools/mingw1310_64/bin/g++.exe
cmake --build build

# Windows, MSVC (needs VCVARS and VSCMAKE env vars; optional SWA_QT_DIR) -> build-msvc\bin
scripts\build-msvc.bat            # configure on first run, then build
scripts\build-msvc.bat test       # build and run both test suites
scripts\build-msvc.bat clean      # rebuild from scratch
```

- macOS: `buildmac.sh` (Homebrew Qt). Linux: `buildlinux.sh [test]` (Qt 6.8 with Qt WebSockets,
  `libsecret-1-dev`). On a Wayland session the app runs through XWayland (`app/platform.hpp`; `QT_QPA_PLATFORM=wayland`
  overrides it, and then windows cannot float). QtKeychain (non-Windows secrets) comes from the system or is fetched at
  configure time (`-DSWA_QTKEYCHAIN=AUTO|FETCH|OFF`).
- Presets: `cmake --preset default` (Ninja Release into `build/`), `cmake --preset framework-only`
  (NTF framework and its tests only, no Qt; same as `-DSWA_BUILD_APP=OFF`).
- CI (`.github/workflows/ci.yml`) builds and runs `ctest` on Linux GCC, macOS AppleClang and Windows MSVC,
  Qt 6.8.3, with `QT_QPA_PLATFORM=offscreen`.

## Tests

Catch2 (amalgamated, in `third_party`). Two executables:

```powershell
build\bin\ntf_tests.exe                       # framework: TA golden vectors, runtime/rollback, time zones, built-in plugins
$env:QT_QPA_PLATFORM = "offscreen"; build\bin\swa_tests.exe   # app: everything in tests/app/test_app.cpp
ctest --test-dir build --output-on-failure -LE perf   # both (ctest sets offscreen for swa_tests)
ctest --test-dir build -L perf                # the [perf] load test: 5,000 msg/s for 60 s (hidden tag)
$env:SWA_IB_LIVE_PORT = "4002"; build\bin\swa_tests.exe "[.ib-live]"       # optional: one handshake against a real paper Gateway/TWS (no order)
$env:SWA_IB_LIVE_PORT = "4002"; build\bin\swa_tests.exe "[.ib-measure]"    # optional: the 0009 measurements on paper (app closed; prints a report)
$env:SWA_IB_LIVE_PORT = "7497"; build\bin\swa_tests.exe "a real paper TWS reports the portfolio messages"  # optional: account messages (read-only; SWA_IB_WAIT_FILL_S=120 to watch a TWS fill)

build\bin\swa_tests.exe "[history]"                                     # one tag
build\bin\swa_tests.exe "coverage subtraction and range splitting"      # one test case by name
build\bin\swa_tests.exe --list-tests
```

- App tests are split by area: `tests/app/test_<area>.cpp` (`base`, `format`, `settings`, `columns`, `market`, `history`, `live`,
  `portfolio`, `scripting`, `ui`, `alpaca`, `alpaca_trading`, `options`, `ibproto`, `ib`, `ib_data`, `ib_options`, `ib_account`,
  `ib_orders`, `ib_measure`, `trading`, `trading_fixes`, `stop_orders`, `brackets`, `trading_ui`, `trading_bench`,
  `broker_conformance`, `order_state`, `trades`, `trades_engine`, `trades_service`, `trades_rebuild`, `trades_ui`, `chart_trades`,
  `chart_orders`, `chart_bracket`, `chart_working`, `chart_feed`, `watchlist_chart`, `watchlist_analysis`, `option_bracket`, `quick_trade_tpsl`, `analysis`, `add_exits`, `perf`), with `test_main.cpp` (entry point,
  offscreen `QApplication`; it pins the locale to US English, and `SWA_TEST_LOCALE=de_DE` runs the suite in another: only
  comparisons with US number text may then fail). The broker
  conformance suite is `tests/app/broker_conformance.hpp`: a new order router passes it over its own fake,
  and `restart_equivalence.hpp` with it (what a restart reads from the journal equals what the app held).
  Sentence-style names and `[tag]`s. Shared fixtures are in `tests/app/test_support.hpp` (namespace
  `swa_test`, inline): `TempStores` (temp SQLite stores), `spin(ms)` (pump the Qt event loop), scripted
  history providers (`ScriptedHistory`, `NoMinuteHistory`, ...), `FakeLive` (an `ILiveProvider` that
  records diffs and snapshot calls), `FakeHttp` (a scripted `HttpTransport`) and `FakeAlpacaStream`
  (a local `QWebSocketServer` speaking Alpaca's MessagePack stream protocol). Area rigs: `test_ib_support.hpp` (`FakeIbServer`,
  a scripted TWS), `trading_rig.hpp` (`TradeRig`: an `OrderService` over the demo broker, and helpers that publish broker updates
  and executions), `watchlist_rig.hpp` (`WlRig`: a watchlist panel on its own) and `trades_rig.hpp` (the trade engine's `Env`, a small instrument master, fee rates and a builder of
  journal fill rows). New files go in `tests/app/CMakeLists.txt`. UI tests run widgets
  under the offscreen platform.
- `ntf_tests` loads plugins built from `indicators/swa_*/plugin.cpp` into `build/test-plugins`.
- **Fixtures must be synthetic.** The repo never contains market data, API keys or recorded vendor
  responses (THIRD_PARTY_NOTICES "Market data"). `.gitignore` blocks `*.db`, logs and key files.

## Running

```powershell
build\bin\ShareWatchingApp.exe --demo                      # synthetic offline data, separate cache
build\bin\ShareWatchingApp.exe --alpaca                    # Alpaca (keys: Settings → Brokers or APCA_API_KEY_ID/APCA_API_SECRET_KEY)
build\bin\ShareWatchingApp.exe --demo --symbol DEMO1 --interval 5m --indicators swa.vwap,swa.rsi --screenshot out.png --exit-after 10000
build\bin\ShareWatchingApp.exe --build-indicators --demo   # build and load every indicator script, then exit
```

Trade history: `--trade-history` (start on the Trade history view), `--demo --demo-trade-history` (about three years of
synthetic fills, never stored; refused without `--demo`). Other options: `--ib` / `--ib-port <port>` (use TWS or IB Gateway on this computer for stock history and live data, cache `market-ib.db`),
`--option-chain` (open the Option Chain window), `--watchlist-chart` (switch on the chart below the watchlist, as its Details button does; saved with the workspace, as `--option-chain`'s chain is), `--watchlist-analysis` (the same area on its Analysis tab), `--data-dir`, `--layout 2x2`, `--chart-type`, `--fresh-workspace`, `--prebuilt-indicators`
(no compiler), `--screenshot-delay`. `--screenshot` is the standard smoke test for UI changes. Log:
`bin/logs/swa.log` (keys redacted by `base::redact()`). Trading is off until switched on per account in Settings →
Trading; `--demo` trades against the synthetic demo broker. Live accounts stay unavailable unless `trading.ini` in the data
folder has `[trading] live_signed_off=true`: the owner's sign-off, which the app reads and never writes.

## Architecture

Two halves:

1. **NTF, the Native C++ Trading Framework** (`framework/`, target `trading_core`, no Qt). The indicator
   scripting environment: series, TA functions, inputs, plots, alerts, time zones (own TZif reader over
   bundled tzdata), runtime with bar rollback, and a **C ABI plugin interface**. `sdk/` + the installed
   `sdk` component make it a relocatable SDK.
2. **SWA, the Qt app** (`src/`). Modules are static libraries declared with `swa_module()` in
   `src/CMakeLists.txt`; **link dependencies enforce the layering**, so a module can only include what
   it links. Don't add an upward dependency:

   | Layer | Modules |
   |---|---|
   | L0 | `swa_base` (types, `Instrument`, `BarRec`, paths, logging/redaction, `SecretStore`) |
   | L1 | `swa_hub` (`hub::DataHub`: typed pub/sub topics and live-demand priorities) |
   | L2 | `swa_store` (SQLite: market cache db and user db, `PRAGMA user_version` migrations) |
   | L3 / L3.5 | `swa_market` (provider and broker interfaces and order types in `broker.hpp`, US calendars, instrument master, symbology, `RequestScheduler`, `ReconnectPolicy`, `ResourceAllocator`, `SnapshotRotator`, `FeedThread`, `MessageBucket`, `BrokerRegistry` and `BrokerContractCache`, Black-Scholes (`market::bs`), SIP trade rules, `msgpack`, Nasdaq symbol files), `swa_demo` (synthetic provider, load generator, `DemoBroker`), `swa_alpaca` (REST + MessagePack stream; trading: order lane, trade-updates stream, account, router); `swa_ibproto` (IB wire protocol, Qt only) and `swa_ib` (IB adapters: client, pacer, contracts, history, live, options, account, order router), decision 0010 |
   | L4 | `swa_history` (`HistoryService`, `LiveBarBuilder`, `QuoteService`, transforms), `swa_options` (`OptionChainService`) |
   | L5–L6 | `swa_analysis` (the Analysis tab's readings: pure functions over bars, decision 0025), `swa_indicators`, `swa_scripting`, `swa_portfolio`, `swa_trading` (`OrderJournal`, `OrderService`, brackets; namespace `swa::orders`), `swa_trades` (the trade history: round trips and statistics over the journal's fills, `TradeHistoryService`, and `trades::for_underlying` for the charts' Trades layer, read-only; above `swa_trading`, which never links it; decisions 0015, 0016), `swa_chart` (`ChartView`, chart types, the trade and order overlays) |
   | L7 | `swa_ui` (main window, ADS docks, panels, dialogs, chart windows, script editor; the order ticket and `OrderFormCore`, Quick Trade, the Orders window, the chart's bracket ticket and working orders, the trade history page) |
   | L8 | `swa_app_lib` (`app/live.*`) + `app/main.cpp`: the composition root |

**Data flow.** Provider code implements the `swa_market` interfaces (`IHistoryProvider`, `ISymbolProvider`,
`ILiveProvider`, `IOptionChainProvider`, `IBrokerAccount`, `IOrderRouter`). Each provider module
registers a `market::BrokerEntry` (settings fields, factory, Test connection); `main.cpp` builds the
`BrokerRegistry` and picks one entry per feature (`--demo`/`--alpaca`, the "Use for" setting, or the
default: IB, then Alpaca when configured, then Demo). Settings → Brokers is generated from the entries. `HistoryService` is a read-through cache: it checks stored, typed
**coverage** per series (instrument, interval, feed, price basis, session scope), fetches only missing
ranges, stores bars through `StoreWriter`, and derives coarser intervals locally (session-anchored), so
reopening a chart costs zero requests. Live data goes `DataHub` demand (priority + channel flags, only
from visible widgets; a chart counts as visible while shown in its dock workspace, so charts keep streaming behind the Trade history view) → `LiveCoordinator` (`app/live.cpp`: 150 ms batches, `ResourceAllocator` within the
provider's pools, `SnapshotRotator` for the overflow) → `ILiveProvider::apply(DemandDiff)` → the
provider's `FeedThread` publishes `TradeTopic`/`QuoteTopic`/`SessionTopic`/`LiveBarTopic` → `LiveBarBuilder`
(provisional 1-minute bars), `HistoryService` (chart merging, final bars) and `QuoteService`
(`SnapshotTopic` for panels). Payloads carry provider and generation; older generations are dropped.
UI code reaches services only through `AppContext` (`ui/app_context.hpp`), never by linking provider
modules.

**Indicators.** Every indicator, built-ins included, is a C++ script compiled into a plugin module and
loaded through the NTF C ABI (decision 0001). Built-ins live in `indicators/swa_*/` and go through the
same pipeline as user scripts (`%APPDATA%/ShareWatchingApp/scripts`): `swa_scripting`'s build service
runs the detected toolchain + CMake + Ninja, caching modules by source hash. The app build also
pre-builds the built-ins into `bin/share/swa/plugins` (`packaging/bundle_plugins.cmake`) for PCs without
a compiler. A script compiles once; each instance has its own inputs (decision 0005).

**Threading.** REST (`QNetworkAccessManager`) runs asynchronously on the GUI thread; streaming connections
run on a `market::FeedThread` each; parsing goes to the thread pool (`Qt6::Concurrent`) and database writes
to each store's `StoreWriter`. Bars, trades and orders use ordered queued hub delivery; latest-value
throttling is for display only. Never block the GUI thread.

## Data model and runtime model

**Mandatory architectural constraints.** `docs/data-model/orm.json` (the SQLite stores) and
`docs/RUNTIME_MODEL.md` (what the program holds in memory: owners, writer threads, synchronization, and how each
object maps to the stores) are binding for every edit. Read both before changing a store, a migration, the order
path, a broker adapter, or any state a panel shows. Companion file: `docs/RUNTIME_MODEL.md`

A change that adds, moves or re-owns runtime state must update `RUNTIME_MODEL.md` in the same change. Order state
changes only through the order service's one apply rule; no UI panel or broker adapter writes it.

`docs/data-model/orm.json` is the ORM model of the SQLite stores (entities, fact types, value types,
constraints and observations, each with its storage location). Read it before working on a store, a migration,
or any code that reads or writes a table. **Keep it up to date:** any change to a migration in
`src/store/stores.cpp`, to a table or column the code reads or writes, to a `user_version`, or to the order
journal (`src/trading/journal.cpp`) must update `orm.json` in the same change. Re-check its observations, and
drop any that the change resolves. Note the commit it was checked against in `source`.

## Conventions

- SWA targets compile with `QT_NO_KEYWORDS`: write `Q_SIGNALS`, `Q_SLOTS`, `Q_EMIT` (NTF uses
  `trading::signals`).
- Numbers shown to the user go through `swa::fmt` (`base/format.hpp`: money, prices, strikes, quantities, percentages, ages; the
  user's locale). Text a program reads (stored settings, JSON, wire messages, keys, logs) stays in the C locale. Dates stay English.
- `SecretStore` uses Windows Credential Manager; on other platforms it is session-memory only.
- Dependencies must be permissively licensed; Qt and ADS are linked dynamically (LGPL). Record new
  third-party components in `THIRD_PARTY_NOTICES.md`. Write code from public documentation only (see the
  clean-room statement there); for IB, that means no IB SDK code.
- Subagents in `.claude/agents/`: `infra-dev` (everything outside `swa_ui`/`swa_chart`, owns `AppContext`),
  `ui-dev` (`swa_ui`/`swa_chart`, spec in `docs/mockups/new-ui.html`), `code-reviewer` and
  `trading-safety-reviewer` (read-only), `qa` (edits only `tests/`). Dev agents hand off with the
  `implementer-handoff` skill; reviewers report and never fix.
- **Pull requests go to the fork**: this repo is a fork (`origin` = `msywensky/share-watching-app`,
  `upstream` = `ChillinItsRainy/share-watching-app`). Open PRs against `msywensky/share-watching-app`
  `main`, never upstream: `gh pr create --repo msywensky/share-watching-app --base main ...`
  (`gh repo set-default` is set to the fork locally, but pass `--repo` anyway).
- Commits use Conventional Commit prefixes (`feat:`, `fix:`, `docs:`, `test:`, …); release-please derives
  versions from them. Never edit `version.txt`, `CHANGELOG.md` or `.release-please-manifest.json` by hand.
