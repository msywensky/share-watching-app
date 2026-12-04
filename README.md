# Share Watching App

An open-source (Apache-2.0) native desktop application for watching and analysing shares, ETFs,
forex and crypto, using **EODHD** as its data source.

## Background and Future Development (if any)

**This was primarilly a tinkering excercise to see what can be done in a weekend with a Claude Code Pro 
account and an "EOD-IntraDay All World" subscription.**

**After this weekend I'm not planning on keeping up its development becuase it's burning through my Claude
Code limits (up to 52% of my weekly at 9pm on Sat) and the EODHD subscription is too much for a
tinkering exercise.**

**That said, if it's useful enough for people to actually sign up to EODHD to use it, please use this
affiliate link:**
   eodhd.com?via=ChillinItsRainy

**If I get enough credits to add more EODHD months, I'll donate another week's worth of Claude Code limits
(and my time) to fixing any bugs or adding new features**

- Requirements trace: `docs/requirements-traceability.md`. Decisions: `docs/decisions/`.

## Features

- **EODHD interface**: REST client behind a request planner (daily budget from `/user`, 900 req/min
  token bucket, priorities, de-duplication, retry and back-off, 401/402/403/404/429 handling, the key
  in the `Authorization` header and redacted from logs), WebSocket streams with a 50-slot priority
  allocator, delayed `/real-time` polling for everything else, and symbol discovery.
- **Local historical store** (SQLite, WAL, FTS5) with coverage-based read-through. Re-opening a chart
  costs zero requests. Intervals 1m–1M are derived locally (session-anchored), and **Tools → Data
  Browser** queries the store like the API.
- **Base currency** everywhere: live forex mid rates, USD triangulation, minor units (GBX/GBp, ZAc,
  ILA, USX). A missing rate is shown as missing and never assumed to be 1.0.
- **Up to eight chart windows** (dock, tab, split, float) with layout presets and symbol-link groups.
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
  shows higher prices), use auto or manual scaling, and switch the price axis between actual and
  base currency. Layout presets give every window the same size.
- **Indicators**: Indicators are written in **C++** against the Native C++ Trading Framework (NTF),
  a scripting environment like other commercial scripting interfaces, and every built-in indicator
  is itself an editable script built by the same pipeline as yours.
  MA (SMA, EMA, SMMA, WMA or VWMA; offset; one line — add a second MA for a signal line), VWAP
  (session, week, month, quarter, year, decade or century anchor;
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
  a **watchlist** and a transaction-based **portfolio** (FIFO or average cost, cash ledgers, splits,
  CSV import and export). The Watchlist, Portfolio and Trigger events are windows of their own that
  can be moved, tabbed, floated and closed independently (View menu to reopen them).
- **Demo mode**: synthetic instruments and a synthetic live feed, offline, with no key. Demo data is
  always labelled synthetic and is kept in a separate cache.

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
| `share/swa/tzdata`, `share/swa/aliases.json` | time-zone database and symbol aliases |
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

The framework alone (no Qt) builds with `-DSWA_BUILD_APP=OFF`.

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

Linux and macOS use the same CMake project (GCC ≥ 12, Clang ≥ 16 or AppleClang). Only Windows has
been built and run so far.

## Running

```powershell
build\bin\ShareWatchingApp.exe --demo          # synthetic offline data, no key
build\bin\ShareWatchingApp.exe --eodhd         # asks for your EODHD key (stored in the OS keychain)
build\bin\ShareWatchingApp.exe --build-indicators --demo   # build and load every indicator, then exit
build\bin\ShareWatchingApp.exe --eodhd --check-plan        # what your EODHD plan allows; spends no API calls
```

**EODHD plans differ.** The Free/Sandbox and EOD Historical plans have no real-time WebSocket
stream and no intraday prices. SWA tests the stream at start-up and learns the rest from the
account and from refused requests, all without spending API calls, and locks out what the plan
lacks: without a stream, quotes are delayed and polled; without intraday prices, intraday
intervals, extended hours and intraday-only indicators are greyed out and charts show daily bars.
The status bar shows *Real-time* and *Intraday* (hover for details).

Other options: `--symbol AAPL.US --interval 5m --indicators swa.vwap,swa.rsi --layout 2x2
--chart-type heikin_ashi --data-dir <dir> --screenshot out.png`, and `--prebuilt-indicators` (use
the shipped built-in modules and no compiler, as on a PC without one).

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

```powershell
build\bin\ntf_tests.exe     # NTF: golden vectors, rollback, time zones, built-ins, plugin ABI
build\bin\swa_tests.exe     # SWA: data layer, FX, portfolio, search, transforms, planner
```

## Licence

Apache-2.0 (`LICENSE`, `NOTICE`). Third-party components: `THIRD_PARTY_NOTICES.md`. Market data:
EODHD. SWA is an independent client, not affiliated with EODHD.

## Diagnostic log

The app writes `bin\logs\swa.log` (older logs rotate to `swa.log.1` … `swa.log.4`); Help ▸ Open log folder opens
it. API keys never appear in it: the key is replaced by `<redacted>`, and only a short fingerprint is logged so two
PCs' logs show whether they use the same key. The log is safe to share when reporting a problem.
