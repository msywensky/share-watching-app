# Changelog

## [0.2.0](https://github.com/msywensky/share-watching-app/compare/share-watching-app-v0.1.1...share-watching-app-v0.2.0) (2026-12-08)


### ⚠ BREAKING CHANGES

* EODHD support, FX/base-currency mode and manual portfolio transactions are removed; the app runs in demo mode until the Alpaca providers land in Phase 2.

### Features

* **alpaca:** apply SIP trade-condition rules to live bars and last prices ([687fccc](https://github.com/msywensky/share-watching-app/commit/687fccc53fc07ae33882fb33812692304940194f))
* complete Phase 1: remove EODHD, gap filler and FX; fresh schema; streams-first live pipeline ([f9bbcf8](https://github.com/msywensky/share-watching-app/commit/f9bbcf858db7a53e606032633c9091a031cc38b5))
* **market:** neutral broker and provider types, symbology, Black-Scholes ([231fa3a](https://github.com/msywensky/share-watching-app/commit/231fa3abacfb18f4f4417faa6a25473bf4926bc9))
* Phase 2: Alpaca stock data (history, live, symbols, calendar) on Windows, Linux and macOS ([94483e3](https://github.com/msywensky/share-watching-app/commit/94483e314382fc9d2f88f75d108d719339434566))
* Phase 2: Alpaca stock data, broker registry, QtKeychain secrets ([c81769a](https://github.com/msywensky/share-watching-app/commit/c81769a200698472d3975062abb4189bfbd94f4a))


### Bug Fixes

* build QtKeychain without QT_NO_KEYWORDS; add includes for GCC and Clang ([44b04fc](https://github.com/msywensky/share-watching-app/commit/44b04fc72a717d128cec69fb3716c488d3243935))
* **chart:** a symbol change scales the price axis to the new symbol ([ecd0438](https://github.com/msywensky/share-watching-app/commit/ecd043869fd90981411a72c4d37426155c683ecf))
* **history:** a late final bar corrects its own minute, never appends one ([655d01a](https://github.com/msywensky/share-watching-app/commit/655d01a9ed39cb984471e87fd8e0ae308c2b2d8b))
* **history:** a reopened chart rebuilds and starts its live merge afresh ([8c73cf9](https://github.com/msywensky/share-watching-app/commit/8c73cf953c59a4c5b34534fac38788fa2d67b1b7))
* **history:** live minutes move the bar still forming on charts above 1m ([5267d2a](https://github.com/msywensky/share-watching-app/commit/5267d2a02439439e573dc9b8bbda622fb95814ec))
* **indicators:** leave the forming bar out of study history exactly once ([f0d5f9e](https://github.com/msywensky/share-watching-app/commit/f0d5f9ed0dc8f4fb2e9e318684f6cab9ea4b10e6))
* never block on the OS keychain; tests keep secrets in memory ([56e4d76](https://github.com/msywensky/share-watching-app/commit/56e4d76b70b47e638c603e5ad9997e06f7ee53d8))

## [0.1.1](https://github.com/msywensky/share-watching-app/compare/share-watching-app-v0.1.0...share-watching-app-v0.1.1) (2026-12-07)


### Bug Fixes

* build and test on Linux ([1539fbd](https://github.com/msywensky/share-watching-app/commit/1539fbdc3ac0859dbdafd874c3f47717dd0b4664))
