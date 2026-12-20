# Third-party notices

Share Watching App (SWA) is licensed under the Apache License 2.0. It uses the components below.
No GPL, AGPL or SSPL code is used (design §3.3). LGPL components are linked dynamically only.

| Component | Version | Licence | How it is used |
|---|---|---|---|
| Qt (Core, Gui, Widgets, Network, WebSockets, Concurrent, Svg) | 6.8.3 | LGPL-3.0 | Dynamically linked DLLs deployed next to the executable by `windeployqt`. Users may replace them. Source: https://download.qt.io |
| Qt Advanced Docking System (ADS) | 4.5.0 | LGPL-2.1 | Built from `third_party/ads` as a shared library (`libqtadvanceddocking-qt6.dll`), dynamically linked. **Modified:** `cmake/modules/Versioning.cmake` falls back to `ADS_VERSION` when no git metadata exists (vendored copy); the original licence is in `third_party/ads/LICENSE`. Source: https://github.com/githubuser0xFFFF/Qt-Advanced-Docking-System |
| SQLite (amalgamation) | 3.54.1 | Public domain | Compiled into the application with WAL and FTS5. https://www.sqlite.org |
| nlohmann/json | 3.12.0 | MIT | Header-only JSON library used by the NTF framework and the indicator SDK. Licence: `third_party/nlohmann/LICENSE.MIT` |
| Catch2 (amalgamated) | 3.16.1 | BSL-1.0 | Test framework, tests only. Licence: `third_party/catch2/LICENSE.txt` |
| IANA Time Zone Database (TZif files) | 2026f | Public domain | Bundled in `resources/tzdata`, taken from the Python `tzdata` package (Apache-2.0 packaging; data public domain). Licence file: `resources/tzdata/LICENSE` |
| QtKeychain | 0.15.0 | BSD-3-Clause | Linux and macOS only: stores API secrets in libsecret / the macOS Keychain. Used from the system when found, otherwise fetched from https://github.com/frankosterfeld/qtkeychain and linked statically into `swa_base`. |
| MinGW-w64 GCC runtime (libstdc++, libgcc, winpthreads) | GCC 13.1 (Qt toolchain) | GPL-3.0 with GCC Runtime Library Exception; winpthreads MIT/BSD | Runtime DLLs deployed with the application; linked statically into indicator plugin modules. The runtime exception permits this for any licence. |

## Build tools (not distributed)

CMake (BSD-3-Clause) and Ninja (Apache-2.0) build the application and the user's indicator
scripts. The design calls for bundling them in release packages; their licences permit that.

## Market data

Market data comes from Interactive Brokers and Alpaca under the user's own accounts and
subscriptions and is cached only for the account holder's personal use. Neither the repository nor
any package contains market data, API keys, account numbers or recorded vendor responses. Demo mode uses synthetic data generated at run time and
labelled as synthetic. Tests use synthetic responses written from the vendors' public documentation.

The symbol list is downloaded at run time from Nasdaq Trader's public symbol directory
(`nasdaqlisted.txt`, `otherlisted.txt`, https://www.nasdaqtrader.com), once a day, for the user's
own symbol search; it is not redistributed.

## Clean-room statement

The code was written for this project, from public documentation only (Alpaca's API and
WebSocket docs, the MessagePack specification, the Nasdaq Trader file definitions). No code was copied from the projects surveyed in
`open_source_market_apps_analysis.md` (several are AGPL-3.0, GPL or EPL).

### Interactive Brokers wire protocol (Phase 4)

The IB client is our own C++ over `QTcpSocket`. No IB SDK code is used. IB's public pages do not document
the wire format, so message layouts were taken from two sources (decision 0009, "Phase 4 Step 0"):
(1) loopback observation of the owner's own application talking to their paper TWS, and
(2) `ib_async` 2.1.0, a reference only (not linked or vendored): BSD 2-Clause, Copyright (c) 2019-2023
Ewald de Wit, Copyright (c) 2024 Matt Stancliff. Its licence text is reproduced in
`docs/licenses/ib_async-BSD-2-Clause.txt`. The layout of price conditions on orders (bracket plan B9) comes from it too,
and was confirmed by a paper spike (decision 0018).
(3) `rust-ibapi` (Rust, wboayue/rust-ibapi, MIT, Copyright (c) 2022 Wil Boayue), a reference only (not linked or
vendored). Its `docs/wire-facts/orders.md` records behaviour observed by its author on paper Gateway and TWS sessions
(servers 220 to 226). Only those observed facts are used (for example, that a whatIf answer can come in two frames, and
that an order sent without `transmit` is held). Only that document was read: no source file from it was read or copied. Its licence
text is in `docs/licenses/rust-ibapi-MIT.txt`.

