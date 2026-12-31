# Share Watching App

An open-source (Apache-2.0) native desktop application for watching and analysing US shares, ETFs
and options, with **Interactive Brokers** (IB) and **Alpaca** as its data sources and brokers.

## Status

The app is being rebuilt around Interactive Brokers and Alpaca, with option chains, a broker-only
portfolio, single-leg trading, bracket orders on the chart, Quick Trade beside the option chain and a trade history
page. The phase-by-phase state, and the checks still waiting on the owner, are in
[`docs/STATUS.md`](docs/STATUS.md). The scope of each phase is in `docs/ib-alpaca-trading-plan.md` and the feature
plans listed under [Documentation](#documentation). Most trading features are built and tested against the demo broker
and scripted fakes of IB and Alpaca; their checks on the owner's paper accounts are listed in `docs/STATUS.md`.

Without an Alpaca or IB connection the app runs in **demo mode** (synthetic data). The IB client is
written from IB's public protocol documentation; it contains no IB SDK code.

- Requirements trace: `docs/requirements-traceability.md`. Decisions: `docs/decisions/`.
- Data model and runtime model: `docs/data-model/orm.json` and `docs/RUNTIME_MODEL.md`.
- Contributing and licensing: `CONTRIBUTING.md`, `LICENSE`, `NOTICE`, `THIRD_PARTY_NOTICES.md`.

## Features

- **Provider-neutral data layer**: history, symbol, live, option-chain, account and order
  interfaces, with Alpaca and IB as providers and a synthetic demo provider. Providers are chosen in
  **Tools → Settings → Brokers**, and "Use for" picks one per feature. A shared request scheduler
  (priorities, de-duplication, rate limits, retries) and a reconnect policy sit underneath.
  **Streams first**: live values come from streams, granted within each provider's stream capacity by
  priority (charts, then the watchlist); the rest is refreshed by snapshots. Only what is visible asks
  for live data, and streaming connections decode on their own threads.
- **Local historical store** (SQLite, WAL, FTS5) with typed coverage-based read-through. Re-opening a
  chart costs zero requests. Intervals 1m–1M are derived locally (session-anchored) on the NYSE
  calendar (holidays, early closes), and **Tools → Data Browser** queries the store like the API.
- **Option chains**: **View → Option chain** (or `--option-chain`) shows a stock's chain with dropdowns
  for the expiry (M = monthly, W = weekly, with days to expiry) and for how many strikes, and can centre
  the strikes on the last price. Contracts stream within the provider's quote capacity; the rest show as
  not streaming. The chain's **Trade** button shows Quick Trade beside it (see trading, below).
- **Broker portfolio** (IB and Alpaca): positions and account values come from the broker only. Manual
  transactions, CSV import and the cost-basis engine were removed. Positions are marked from the live
  stream where the market data allows it; delayed data never gives a live mark. Alpaca's account and positions
  refresh every 30 s while trading is on for the account. The columns of the positions and transactions tables can
  be chosen, moved and resized (**Columns…** or the header's menu).
- **Trading** on IB, Alpaca and the demo broker: single-leg orders and brackets, no spreads (off until you switch it
  on):
  - Turn it on per account in **Settings → Trading**. The page only appears when a broker that can trade
    is registered; every order still needs a confirmation.
  - Open the ticket from a chart's right-click menu (**Trade SYMBOL…**) or from the option chain's
    (**Buy …** / **Sell …**). **Buy SYMBOL call…** and **Buy SYMBOL put…** on a chart open it on the first expiry after
    today and the nearest strike above (call) or below (put) the price. A new option order has **Expiry**, **Call / Put**
    and **Strike** lists: five strikes below the price and five at or above it. Ticket orders are single-leg,
    DAY only: limit, market, stop or stop-limit (its limit starts past its stop: Settings → Trading), with quantity buttons and
    Bid/Mid/Ask toggles the limit follows until you type a price. On IB the ticket previews the order (`whatIf`:
    commission, margin change and equity after the order) before it is confirmed. An option sale that could leave
    the account short asks for an acknowledgement first. A stock sale that would open a short position is refused
    unless "Allow short stock orders" is on in Settings → Trading (off by default).
  - **Quick Trade** is a compact order form beside the option chain (its **Trade** button shows or hides it).
    Click a call or a put to load it: a click on Bid follows the bid, on Ask the ask, and on any other cell of that
    side the mid. Strike loads nothing. The price drop-down switches between Ask, Mid and Bid (↑ marks the one being
    followed); changing the price yourself stops following. While following, a price that isn't live (stale,
    one-sided, crossed, delayed or a snapshot) turns BUY and SELL off with the reason; a typed price lifts that.
    **SELL only sells what you hold**: a long position, less the working, pending and Unknown sells against it, so
    there are no naked shorts from the panel (the full ticket still allows them, with its warning). The header shows
    PAPER or LIVE beside the account. Every order goes through the same confirmation as the ticket, and the price sent
    is the price shown when you pressed. A new underlying clears the form; another expiry or re-centring keeps it.
  - **TP / SL on Quick Trade** (IB; the demo broker offers the Option price only): a switch turns BUY into a
    bracket, the option bought with a take profit and a stop loss. The levels are in the **Option price** (exits on the option's own price; on IB, paper accounts
    only until the owner's paper check accepts them) or the **Stock price** (exits that wait for the underlying's
    price, held by IB as order conditions). They start at +50 % and −25 % of the entry (Settings → Trading) and
    follow it until you type or step them; switching the basis converts them through the option's implied
    volatility. The status line shows risk and reward, and the bracket's three orders go through one confirmation.
    Not offered on Alpaca yet.
  - **Bracket orders on the chart** (stocks and ETFs on IB, Alpaca and the demo broker): right-click
    **Buy/Sell bracket at P**, or use the Bracket tool, to draft an entry with a take profit and a stop loss
    (stop or stop-limit). The entry is a limit or a stop order by where P is against the market, or a market order.
    The exits start at 1 × and 2 × ATR(14) of the chart's bars (Settings → Trading), and the
    draft's lines and the ticket over the chart move together. One confirmation sends the three orders; the exits
    are held until the entry fills, then work as one-cancels-other. Alpaca brackets take a market or limit entry.
  - **Option brackets on the chart** (IB): the bracket ticket's Shares/Options toggle buys a call or a put from the
    chain (the first expiry after today, the strike nearest the price; five strikes below the price and five at or above
    it to pick from) at a limit or the market, with exits that wait for the underlying's
    price on the chart, held by IB. Each level shows the option's estimated ("≈") price and P&L.
  - **Orders on the chart**: the app's working orders and brackets are drawn as lines with a tag, a P&L and a ×
    to cancel; outside orders are dimmed. Drag a working line to modify it (after a prompt you can turn off in
    Settings → Trading). A bracket's card has **Cancel exits** and **Flatten** (cancels its orders, then opens
    the ticket for what it holds; never sends the close itself). Fifteen minutes before the session closes, a warning
    shows on a filled bracket whose Day exits are about to expire. The chart's account chip picks whose orders are
    drawn.
  - Per-account limits on contracts, shares and notional value apply before anything is sent.
  - **View → Orders** lists Working, Filled, Closed and Unknown orders, then the account's Positions and
    Transactions. An order is Unknown when the app has not had a clear answer from the broker (for example, no
    acknowledgement within 10 seconds); it blocks a duplicate of itself until you resolve it with **Mark resolved**.
    Orders survive restarts, and orders placed outside the app are shown read-only.
  - `--demo` trades against a synthetic demo broker.
  - **Live accounts stay unavailable** until the owner signs off: the app reads
    `live_signed_off` from the `[trading]` section of `trading.ini` in the data folder and never writes it.
- **Trade history** (**View → Trade history**, Ctrl+2; Ctrl+1 goes back to the charts, which keep streaming): the
  journal's fills paired into round trips, every broker and year, outside orders included. Filters by timeframe,
  month, account and ticker; KPI cards (net P&L, win rate, profit factor, averages, medians, largest win and loss);
  a Monday-to-Friday P&L calendar with weekly totals and the chosen day's trades; cumulative P&L, calls against puts,
  and win rate and P&L by ticker. Fees are estimated from Settings → Trading for a broker that doesn't report
  commissions (Alpaca). **Clear history** hides a paper account's earlier fills (after a paper reset) and **Restore**
  brings them back; nothing is deleted. `--demo --demo-trade-history` shows about three years of synthetic fills.
- **Trades on the chart**: a Trades layer marks one account's entries and exits on the symbol's chart (an option's
  on its underlying's), with lines from entry to exit, badges, open-position lines and a hover card with the trade's
  figures. The chart's Trades menu picks the account, today's trades or all, stocks, options, lines, and text always
  or on hover.
- **Chart legend and price axis**: the legend shows the day's change after the timeframe. A stock's latest
  pre-market or after-hours price shows as a **Pre** or **Post** tag on the price axis, with a dotted line, until a
  regular-hours trade (beside the last-price tag, or in its place on an extended-hours intraday chart).
- **Up to 20 chart windows** (dock, tab, split, float) with layout presets and symbol-link groups.
- **Layers** are containers: indicator layers hold indicators, trigger layers hold triggers and
  drawings layers hold drawings, beside the chart layer (Bars, Candles, Hollow, Volume Candles, Line,
  Stepped Line, Heikin Ashi, Renko, Kagi) and the volume layer. Each layer has visibility, z-order,
  opacity, icon and lock for everything on it; items move between layers; everything can be undone.
  Click a layer in the layer manager to send new indicators, triggers or drawings to it.
- **Setups**: the layer manager's **Save** stores a window's chart settings and layers as the setup for
  its symbol, loaded whenever a window switches to that symbol. *Save as default* and *Load default*
  manage the setup for symbols without their own (without drawings). Layers are per window, so two
  windows on one symbol can differ. **Save as…** and **Load…** in the main window save and restore
  every window with its layers.
- **Shared scales**: one time axis per window; layers in a pane share its right-hand price axis.
  Drawings use only those axes, so they also show on Renko and Kagi charts (mapped through brick times).
  Zoom and pan both axes (dragging moves the bars with the pointer: right shows earlier bars, down
  shows higher prices), and use auto or manual scaling. Layout presets give every window the same size.
- **Indicators**: Indicators are written in **C++** against the Native C++ Trading Framework (NTF),
  a scripting environment like other commercial scripting interfaces, and every built-in indicator
  is itself an editable script built by the same pipeline as yours.
  MA (SMA, EMA, SMMA, WMA or VWMA; offset; one line — add a second MA for a signal line), VWAP
  (session, week, month, quarter, year, decade or century anchor; from 1-minute prices, so the same on every
  intraday chart;
  standard-deviation or percentage bands), ATR (RMA/SMA/EMA/WMA), RSI (one line, optional smoothing,
  editable levels, divergence), session open levels and volume profile (rows or ticks per row,
  up/down, total or delta, POC, value area). **Fill items** shade between any two lines or levels
  (a centre and an outlier line, one colour above, another below), under the lines.
  Like commercial charting apps, a script is **compiled once** and every instance has its own inputs: change them
  in Settings (layer manager ⚙, the legend's gear, or double-click the legend or a plotted line),
  preview live, OK or Cancel, and *Defaults ▸ Save as default* for new instances. The legend shows
  each indicator's inputs and values. A `</>` button opens the C++ source.
- **Script editor**: syntax highlighting, Ctrl+B to build, a problems list and **hot reload**.
- **Triggers** (rule builder or indicator alert conditions), **drawings** anchored to time and price,
  and a **watchlist** (its column widths are kept). The Watchlist, Portfolio, Orders, Trigger events and Live symbols
  (every symbol wanted live, who wants it, whether it streams, and a switch to mute it) are windows of their own that
  can be moved, tabbed, floated and closed independently (View menu to reopen them).
- **Demo mode**: synthetic US instruments (DEMO1, DEMO2, DEMOETF), a synthetic live feed with bid/ask,
  a synthetic option chain and a synthetic broker, offline, with no account. Demo data is always labelled
  synthetic and is kept in a separate cache.

## Building (Windows, MinGW — the verified configuration)

Prerequisites: Qt 6.8 LTS for MinGW 64-bit (with Qt WebSockets), its MinGW 13.1 toolchain, CMake ≥
3.24 and Ninja. For example, with `aqtinstall`:

```powershell
python -m pip install aqtinstall
aqt install-qt windows desktop 6.8.3 win64_mingw -m qtwebsockets --outputdir C:\Qt
aqt install-tool windows desktop tools_mingw1310 --outputdir C:\Qt
```

```powershell
$env:PATH = "C:\Qt\Tools\mingw1310_64\bin;$env:PATH"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/mingw_64 `
      -DCMAKE_C_COMPILER=C:/Qt/Tools/mingw1310_64/bin/gcc.exe -DCMAKE_CXX_COMPILER=C:/Qt/Tools/mingw1310_64/bin/g++.exe
cmake --build build
```

The build produces a **self-contained `build/bin` folder**: copy it to another Windows PC and run
`ShareWatchingApp.exe` from it. Nothing is read from the source or build tree. The folder holds:

| In `bin` | Contents |
|---|---|
| `ShareWatchingApp.exe`, Qt and MinGW runtime DLLs, Qt plugin folders | the app (Qt deployed by `windeployqt`) |
| `share/swa/tzdata` | time-zone database |
| `share/swa/indicators` | built-in indicator sources (read-only in the script editor) |
| `share/swa/plugins` | the built-in indicators, already built, for PCs without a C++ compiler |
| `share/swa/templates` | templates for new indicator scripts |
| `sdk` | the relocatable indicator SDK (headers, `trading_core`, CMake package) |
| `LICENSE`, `NOTICE`, `THIRD_PARTY_NOTICES.md` | licence notices |

The built-in indicator modules in `share/swa/plugins` are built during the app build from the copies in
`share/swa/indicators`, against `bin/sdk`, with the same CMake steps the app uses for user scripts
(`packaging/bundle_plugins.cmake`). On a PC with a compatible toolchain the app builds every script
itself; without one, built-in indicators load the shipped modules and only your own scripts need a
compiler. The test executables in `bin` are not needed to run the app.

The framework alone (no Qt) builds with `-DSWA_BUILD_APP=OFF` (or `cmake --preset framework-only`).

## Building (Windows, MSVC)

Prerequisites: Visual Studio Build Tools (2022 or 2026) with *Desktop development with C++* (it
includes CMake and Ninja), and Qt 6.8 for MSVC 64-bit with Qt WebSockets:

```powershell
python -m pip install aqtinstall
python -m aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 -m qtwebsockets --outputdir C:\Qt
```

Set two environment variables, `VCVARS` (the full path to `vcvars64.bat`, e.g.
`C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat`) and
`VSCMAKE` (`…\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake`). `SWA_QT_DIR` overrides the
Qt folder (default `C:\Qt\6.8.3\msvc2022_64`). Then:

```powershell
scripts\build-msvc.bat          # configure on first run, then build into build-msvc\bin
scripts\build-msvc.bat test     # build and run both test suites
scripts\build-msvc.bat clean    # rebuild from scratch
```

The app builds indicator scripts with the same MSVC: when it was not started from a Developer
prompt, it loads the environment of the matching `vcvars64.bat` itself.

## Building (Linux and macOS)

The same CMake project (GCC ≥ 12, Clang ≥ 16 or AppleClang) with Qt 6.8 and Qt WebSockets. The
executable is `build/bin/ShareWatchingApp`.

```bash
./buildlinux.sh          # Linux: needs libsecret-1-dev and pkg-config; QT_DIR=<qt>/gcc_64 if Qt isn't found
./buildlinux.sh test     # build, then run the tests (not the 60 s load test)
./buildmac.sh            # macOS: Homebrew Qt (brew --prefix qt), CMake and Ninja
```

On Linux, a Wayland session runs the app through XWayland, so windows can float; set
`QT_QPA_PLATFORM=wayland` to use native Wayland instead (then windows cannot float).

API secrets go to the OS keychain through QtKeychain (libsecret on Linux, Keychain on macOS), used
from the system or fetched during configure (`-DSWA_QTKEYCHAIN=AUTO|FETCH|OFF`). On macOS an unsigned
local build may ask for Keychain access again after a rebuild: choose **Always Allow**. CI builds
and tests all three platforms. Running the app on a Linux desktop and on Apple Silicon is still to be
confirmed (decision 0009).

### Packaging for macOS

`packaging/macos/package.sh` builds a universal `Share Watching App.app`, signs it with a Developer ID
(hardened runtime) and writes a `.dmg` to `build-mac-package/dist/`. It needs an official Qt kit under
`~/Qt` (or `QT_DIR`), not Homebrew's. Notarization runs when `NOTARY_PROFILE` names a `notarytool`
keychain profile:

```bash
xcrun notarytool store-credentials swa-notary --apple-id <apple id> --team-id <team id>   # once
NOTARY_PROFILE=swa-notary packaging/macos/package.sh
```

The script's header lists the other settings. Inside the app, logs go to the data directory's `logs/`.

Each GitHub release gets the notarized `.dmg` from the `macos-package` job in `.github/workflows/release.yml`.
That job needs the repository secrets `MACOS_CERT_P12` (base64 of the exported Developer ID `.p12`),
`MACOS_CERT_PASSWORD`, `NOTARY_API_KEY` (the App Store Connect `.p8`), `NOTARY_KEY_ID` and `NOTARY_ISSUER_ID`.

## Running

```powershell
build\bin\ShareWatchingApp.exe --demo                       # synthetic offline data, no account
build\bin\ShareWatchingApp.exe --build-indicators --demo    # build and load every indicator, then exit
```

On macOS and Linux, run `build/bin/ShareWatchingApp` the same way.

### Alpaca

Enter the API key ID and secret (paper or live keys both give market data), the market data plan
(Basic: IEX, 30 streamed symbols; Algo Trader Plus: SIP) and the rate limit in
**Tools → Settings → Brokers → Alpaca**, then **Test connection**. The secret is kept in the OS keychain
(Windows Credential Manager, macOS Keychain, libsecret), never in a file; Alpaca's
`APCA_API_KEY_ID` and `APCA_API_SECRET_KEY` environment variables are read when nothing is stored.
With keys set, Alpaca is the default for stock history and live data; "Use for" picks a provider per
feature. `--alpaca` forces Alpaca (demo mode with a note when there is no key). Alpaca allows one stock
stream per account: a second instance streaming with the same account is refused and refreshes its
watchlist by snapshots instead.

### Interactive Brokers

Run TWS or IB Gateway on this computer, then in its settings (TWS: **Edit → Global Configuration → API →
Settings**) turn on *Enable ActiveX and Socket Clients*, leave *Read-Only API* off (it is only needed for
trading), and add `127.0.0.1` to *Trusted IPs*. In **Tools → Settings → Brokers → Interactive Brokers**:

| Port | Application |
|---|---|
| 7497 | TWS paper (the default) |
| 7496 | TWS live |
| 4002 | IB Gateway paper |
| 4001 | IB Gateway live |

Turn on **Connect at start** to use IB for stock history, live data, option chains and the portfolio;
**Test connection** checks the link. `--ib` uses IB for one run, whatever "Connect at start" says, and
`--ib-port <port>` picks the port for that run.

The IB connection is plain, unencrypted TCP. The app connects to loopback by default; a remote host
is refused unless **Allow a remote host** is on, and a remote connection should go through a protected
transport such as an SSH tunnel to loopback. Each app instance needs its own client ID.

### Command-line options

```powershell
build\bin\ShareWatchingApp.exe --symbol DEMO1 --interval 5m --indicators swa.vwap,swa.rsi --layout 2x2 `
      --chart-type heikin_ashi --data-dir <dir> --screenshot out.png --exit-after 10000
```

| Option | Meaning |
|---|---|
| `--demo` | demo mode: synthetic data and a synthetic broker, with a separate cache |
| `--alpaca` | Alpaca for stock history and live data |
| `--ib`, `--ib-port <port>` | IB (TWS or IB Gateway on this computer) for stock history and live data, for this run |
| `--option-chain` | open the Option Chain window |
| `--trade-history` | start on the Trade history view instead of the charts |
| `--demo-trade-history` | with `--demo` only: about three years of synthetic fills on the Trade history page, never stored |
| `--symbol <s>`, `--interval <i>` | open a symbol in the active window, at an interval |
| `--indicators <ids>` | add indicators (comma-separated ids) to the active window |
| `--layout <preset>`, `--chart-type <key>` | layout preset (`1`, `2x2`, `2x4`, …) and chart type for the active window |
| `--data-dir <dir>` | data directory (default: the per-user app data folder) |
| `--fresh-workspace` | ignore the saved workspace |
| `--prebuilt-indicators` | use the shipped built-in modules and no compiler |
| `--build-indicators` | build and load every indicator script, then exit |
| `--screenshot <file>`, `--screenshot-delay <ms>` | save a PNG of the main window after the delay (default 8000 ms) |
| `--exit-after <ms>` | quit after this many milliseconds |

On first start SWA builds every indicator script (built-ins and yours) with the detected C++
toolchain, CMake and Ninja (about 10 s for the seven built-ins), then caches the modules by source
hash. Without a toolchain, the built-ins load the modules shipped in `share/swa/plugins`. **Windows Smart App Control** in enforcement mode can refuse unsigned modules built on the PC;
see `docs/decisions/0003-windows-smart-app-control.md`.

## Writing an indicator

*Indicators → New indicator…* creates a script from a template in your scripts folder
(`%APPDATA%/ShareWatchingApp/scripts`). Edit `study.hpp` in the script editor and press **Ctrl+B**:
SWA builds it, loads it through the NTF C ABI and recreates every layer that uses it. A minimal
overlay:

```cpp
class MyLine final : public trading::IStudy {
public:
    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY_ASSIGN(len, b.inputs().integer("length", "Length", 50, 1, 5000));
        TRADING_TRY_ASSIGN(ma, b.ta().wma(b.market().close(), len));
        TRADING_TRY(b.chart().plot("WMA", ma, PlotStyle::Line, Color::rgb(0, 150, 136)));
        return {};
    }
    trading::Result<void> on_bar(trading::BarContext&) override { return {}; }
};
TRADING_REGISTER_STUDY(MyLine, "user.my_line", 1)
```

Native indicators run with your privileges and are **not sandboxed**. Share indicators as source,
and read source before you build it.

## Tests

Catch2 tests, run through CTest or directly:

```powershell
build\bin\ntf_tests.exe                                  # NTF: golden vectors, rollback, time zones, built-ins, plugin ABI
$env:QT_QPA_PLATFORM = "offscreen"; build\bin\swa_tests.exe   # SWA: store, history, live, options, IB, trading, UI
ctest --test-dir build --output-on-failure -LE perf      # both suites, without the load test
ctest --test-dir build -L perf                           # the 60 s load test (5,000 messages a second)
build\bin\swa_tests.exe --list-tests                     # every test case
```

Tests use synthetic fixtures only; the repository holds no market data, keys or recorded vendor responses.

Hidden tests that need a paper TWS or IB Gateway are off by default. They read the port from
`SWA_IB_LIVE_PORT` (4002 for Gateway, 7497 for TWS):

```powershell
$env:SWA_IB_LIVE_PORT = "4002"; build\bin\swa_tests.exe "[.ib-live]"      # one connection handshake, no order
$env:SWA_IB_LIVE_PORT = "4002"; build\bin\swa_tests.exe "[.ib-measure]"   # the decision 0009 measurements (close the app first)
$env:SWA_IB_LIVE_PORT = "7497"; build\bin\swa_tests.exe "a real paper TWS reports the portfolio messages"   # read-only
```

## Documentation

- `docs/ib-alpaca-trading-plan.md`: the phased plan, the source of truth for the rebuild.
- `docs/STATUS.md`: what each phase has built, what is merged, and the owner's checks still open.
- Feature plans, each with its decision record in `docs/decisions/`: `docs/alpaca-trading-plan.md` (Alpaca trading,
  0013), `docs/trade-history-plan.md` (0015), `docs/chart-trade-overlays-plan.md` (0016), `docs/quick-trade-plan.md`
  (Quick Trade, 0017), `docs/bracket-orders-plan.md` (brackets on the chart, 0018), `docs/alpaca-bracket-orders-plan.md`
  (Alpaca brackets, 0019, a draft), `docs/quick-trade-tpsl-plan.md` (TP / SL on Quick Trade, 0020),
  `docs/dry-efficiency-plan.md` (DRY and efficiency fixes, 0021), `docs/watchlist-chart-plan.md` (a chart in the
  watchlist, 0022), `docs/add-exits-plan.md` (exits on a held position, 0024, not built) and
  `docs/watchlist-analysis-plan.md` (Chart and Analysis tabs in the watchlist, 0025, being built). Their mockups are in
  `docs/mockups/`.
- `docs/data-model/orm.json` and `docs/RUNTIME_MODEL.md`: what the SQLite stores hold, and what the program holds in
  memory, who owns it and on which thread.
- `docs/USER_JOURNEYS.md`: what a user does, step by step, and the tests behind each step. `docs/GLOSSARY.md`: the
  project's terms.
- `docs/decisions/`: design decisions and the deviations from the original design.
- `docs/requirements-traceability.md`: requirements mapped to code and tests.
- `CONTRIBUTING.md`: how to contribute, and the clean-room rule for the IB client.

## Licence

Apache-2.0 (`LICENSE`, `NOTICE`). Third-party components: `THIRD_PARTY_NOTICES.md`. Market data and
trading: Interactive Brokers and Alpaca, under your own accounts. SWA is an independent client and is
not affiliated with, endorsed by or sponsored by Interactive Brokers LLC or AlpacaDB, Inc.

## Diagnostic log

The app writes `bin\logs\swa.log` (older logs rotate to `swa.log.1` … `swa.log.4`); Help ▸ Open log folder opens
it. API keys and secrets never appear in it (they are replaced by `<redacted>`), and account numbers are masked to
their last three characters. The log is safe to share when reporting a problem.
