# Plan: DRY and efficiency fixes (DE0 to DE9)

Status: **accepted by the owner, 2026-12-23.** D2 to D8, D10 and D12 stand as recommended; the owner chose otherwise on
D1 (the user's locale), D9 (keep `instrument.fetched_at`) and D11 (build the partial rebuild now). Written from the documentation review of
2026-12-23 (PR #104), which checked `docs/data-model/orm.json` and `docs/RUNTIME_MODEL.md` against the code. Every
finding below was confirmed in the code at `main` `e0ed137`. Line numbers are as of that commit and drift.
Decisions go in [`decisions/0021-dry-and-efficiency.md`](decisions/0021-dry-and-efficiency.md).

The earlier [`trading-cleanup-plan.md`](trading-cleanup-plan.md) (2026-12-11) covered the Phase 8 order code. Several
of its fixes have come apart since: helpers it merged were copied again in the later forms, and its decision B
(the number format) was never carried through. This plan picks those up and adds what the bracket, Quick Trade and
trade history work introduced.

When a phase starts, `STATUS.md` changes in the same change. One branch and one PR per phase, against the fork's `main`.

## The twelve findings

| # | Finding | Kind | Phase |
|---|---|---|---|
| 1 | The "≈" option price is computed two ways, from different quotes | DRY, behaviour differs | DE2 |
| 2 | The option bracket's confirmation is assembled twice | DRY, behaviour differs | DE2 |
| 3 | The 30 s confirmation lifetime is defined four times | DRY | DE2 |
| 4 | Money is formatted by seven helpers that disagree | DRY, behaviour differs | DE1 |
| 5 | Small helpers copied between UI files | DRY | DE1 |
| 6 | Settings keys and defaults are string literals in several files | DRY | DE3 |
| 7 | Table column layouts are saved three ways | DRY, behaviour differs | DE5 |
| 8 | Order state changes in more than one code path | DRY, order path | DE9 |
| 9 | Every new fill rebuilds the whole trade history, and every chart re-filters it | Efficiency | DE8 |
| 10 | The journal's start-up read scans whole tables | Efficiency | DE7 |
| 11 | Settings writes wait behind unrelated writes; every read is a query | Efficiency | DE4 |
| 12 | Storage that nothing reads, and journal API only tests call | Unused | DE6, DE7 |

### 1. The "≈" option price, two ways

Both forms estimate an option's price at a level of the underlying with Black-Scholes (`ui::option_iv`,
`ui::option_estimate`, `src/ui/option_bracket_draft.hpp:19-22`). They feed it different inputs:

| | Chart bracket ticket (B10) | Quick Trade (QB3) |
|---|---|---|
| Where | `BracketTicket`, `chart_bracket.cpp:1055-1074` | `QuickTradePanel::snapshot`, `quick_trade.cpp:1495-1516` |
| Option price | the mid of any two-sided quote, of any age | the mid, only from a live, fresh two-sided quote (`follow_problem`, `Follow::Mid`) |
| Underlying price | `underlying_now()` (`:784-793`): the last trade, else the mid, else the chart's close | the mid, only from a live, fresh quote |
| No usable quote | an estimate from whatever was there | no estimate, and the reason shown |

QB3's review chose Quick Trade's rule on purpose (commit `fea2b42`): an estimate from a stale or delayed quote shows a loss
the market no longer gives. The chart ticket still estimates from such quotes. Only the display is affected: the
confirmation binds the levels, not the estimates.

### 2. The option bracket's confirmation, twice

`chart_bracket.cpp:1420-1462` and `quick_trade.cpp:1900-1952` each fill a `BracketConfirmDetails`
(`order_ticket.hpp:130`): the cost, the maximum loss and the gain with their "≈", the quote now, and the cautions. The
caution sentences for a Stock price bracket are copied word for word. They have drifted already: Quick Trade caps the
dialog's countdown at the time the order service has left
(`std::clamp(c->expires_at - svc_->clock_now(), 0, kConfirmMs)`, `:1900`); the chart ticket adds a full 30 s (`:1420`).

### 3. The confirmation lifetime, four times

`kConfirmationMs = 30000` is private to `order_service.cpp:26`. The UI copies it as `kConfirmMs` in `order_form.cpp:22`,
`chart_bracket.cpp:60` and `quick_trade.cpp:115`. A change to the service's value leaves three countdowns wrong.

### 4. Money, seven formatters

| Where | Locale | Grouping | Negative |
|---|---|---|---|
| `fmt::money`, `order_form.cpp:41` (the ticket) | the user's (`QLocale()`), currency string | yes | the locale's |
| `money`, `panels.cpp:88` | the system's | yes | "-" |
| `money`, `portfolio_panel.cpp:37` | English | yes | "-" |
| `money_signed` and `money_plain`, `chart_bracket.cpp:66-75` | English | yes | "−" |
| `money`, `chart_orders.cpp:32` | none (`QString::number`) | **no** | "−" |
| `money`, `pnl_style.cpp:49` (trade history) | English | yes | "-" |
| `signed_money`, `quick_trade.cpp:123` | through `fmt::money`: the user's | yes | "−" |

The order service's own text forces English (`money` and `qty_text`, `order_service.cpp:38-39`). The earlier cleanup
plan's decision B said order text uses the system locale and the service stops forcing English; the ticket does, the
service doesn't. So one order shows its cost in the user's locale on the ticket and in English in the service's
messages, and a loss can read −$1,234.50 on the bracket ticket, −$1234.50 on the chart's order line and -$1,234.50 on the
trade history page.

### 5. Copied helpers

| Helper | Copies |
|---|---|
| `wall_now()` | `chart_bracket.cpp:59`, `orders_panel.cpp:37`, `order_form.cpp:23`, `order_ticket.cpp:45`, `quick_trade.cpp:50`. `base::now_ms()` (`src/base/types.hpp:27`) is the same function; the earlier plan's 3a made it the one copy. |
| strike text (3 decimals, trailing zeros trimmed) | `strike_text`, `option_chain.cpp:58` and `quick_trade.cpp:52`; `number_text`, `chart_trades.cpp:27`. Identical. |
| price text | `orders_panel.cpp:39`, `pnl_style.cpp:82`, `portfolio_panel.cpp:43`, `order_form.cpp:28` (`fmt::price_text`), `chart_working.cpp:88`. Three different decimal rules. |
| `plural` | `pnl_charts.cpp:25`, `trade_history_panel.cpp:73` |
| `paper_badge` | `chart_trades.cpp:33`, `portfolio_panel.cpp:56` |
| `age_text` | `order_form.cpp:33` (`fmt::age_text`), `portfolio_panel.cpp:64` |
| `quantity` | `pnl_charts.cpp:27`, `portfolio_panel.cpp:51` |

### 6. Settings keys

| Key | Where it is spelled out |
|---|---|
| `trading_qty_buttons_shares`, `trading_qty_buttons_options` | constants in `order_ticket.cpp:42-43`; literals again in `dialogs.cpp:1560-1561` and `:1729-1730` |
| `portfolio_mark_freshness_s` (default 15) | `main.cpp:309`, `:353`; `dialogs.cpp:1392`, `:1475` |
| `build_on_save` (default true) | `dialogs.cpp:1413`, `:1474`; `script_editor.cpp:261`, `:314` |
| `use_for_<feature>` | `BrokerRegistry` owns it (`registry.cpp:109`, `:116`); the Settings dialog builds the key itself (`dialogs.cpp:1100-1107`) |
| `chain_strikes` | the fallback is `kDefaultStrikes` on one path and a literal `10` on another (`option_chain.cpp:429`) |

A typo in one copy splits a setting in two with no error. `BracketDefaults` (`chart_bracket.hpp:57`) and
`QuickTradeTpslDefaults` (`quick_trade.hpp:48`) already show the better shape: one struct reads and writes its keys.

### 7. Column layouts, three ways

| Mechanism | Tables | Stored as |
|---|---|---|
| `remember_columns` (`panels.cpp:177`) | option chain (`chain_columns`), Live symbols (`live_symbols_columns`), Trigger events (`trigger_event_columns`) | Qt's header state, base64 |
| `ColumnChooser` (`column_chooser.hpp`) | the Portfolio's positions; the Orders window's Positions and Transactions (`*_layout`) | JSON, by column name |
| the watchlist's own code (`panels.cpp:456-503`, `:594`, `:821`) | watchlist | two keys: `watchlist_columns`, `watchlist_widths` |

`ColumnChooser`'s header comment gives the reason it keeps layouts by name: Qt's saved state is discarded whole when the
column count changes. The option chain's column count follows its chosen fields (`option_chain.cpp:124`: two per field
and the strike), so choosing different fields loses the saved widths and order.

### 8. Order state in more than one path

`RUNTIME_MODEL.md` §2.1 records this as open: "One `apply(TrackedOrder&, event)` function, called by the live path and by
the journal replay. **Not implemented.**" Today:
- `fold_state` (`journal.cpp:43`) is called by the replay (`journal.cpp:477`) and twice by the live path
  (`order_service.cpp:2780`, `:2966`), each with its own surrounding code;
- eleven other places assign a `TrackedOrder`'s `state` directly (`order_service.cpp`):
  - a new order: `:1368`, `:2216`;
  - `set_state`: `:2537`;
  - an order from outside the app: `:2752`, `:2923`;
  - the live path: `:2785`, `:2882`, `:2959`, `:2967`;
  - a restore from the journal: `:3143`, `:3146`;
- `TrackedOrder` holds about 30 fields, several of which no event carries (§2.1 lists them).

Each local transition is journaled, so the replay covers it today. The risk is the next change: a new transition written
in one path and not the other gives a different state after a restart.

### 9. The trade history after a fill

While the history is leased (the page, or any visible chart, whose Trades layer is on by default), a new fill re-reads
the new rows and then recomputes everything: `normalise` and `build_trades` over every fill ever recorded
(`TradeHistoryService::compute`, `trade_history.cpp:349`; `rebuild`, `:405`). Below 5,000 rows this runs on the GUI
thread (`worker_rows_`, `trade_history.hpp:204`); above, on a worker over a copy of all rows. Each chart then calls
`trades::for_underlying` over all trades again (`chart_window.cpp:3192`).

What is measured (0015, H3): at 50,000 rows the rebuild took 36 to 42 ms on the worker and about 1 ms of GUI time. Not
measured: the charts' part, and a fill's whole cost with several charts open. The owner chose to build the partial
rebuild without waiting for those numbers (D11).

### 10. The journal's start-up read

`OrderJournal::load` (`journal.cpp:381-440`). SQLite's `EXPLAIN QUERY PLAN` on the store's schema shows the following
(run with Python's `sqlite3`, SQLite 3.50.4; the app bundles 3.54.1, so DE7 checks it again):
- the "last state" subquery scans all of `order_event` through `order_event_ref` and looks each row up for `state`, which
  that index doesn't hold;
- `order_op` is scanned twice: `created_at` has no index;
- `(?2 = '' OR order_ref = ?2)` keeps the one-order read (`OrderService::restore`, `order_service.cpp:3110`) from using
  `order_op_ref`: its `order_op` statement scans the table even with a ref given.

The cost grows with every event ever written. At the owner's volume (a few orders a day) it is small; the existing
`[.bench]` cases (`tests/app/test_trading_bench.cpp:67`, `:167`) measure 1,000 to 50,000 orders.

### 11. Settings: reads and writes

- `UserStore::setting` (`stores.cpp:780-788`) takes the store lock, runs a query and parses JSON on every read, from
  about 120 call sites.
- `UserStore::set_setting` (`:790-798`) uses `StoreWriter::run`, which waits for the commit of the writer's whole
  current batch (`:158-167`, `:179-199`). Saving a column width waits behind any queued journal writes.

### 12. Unused storage and test-only API

| Item | State |
|---|---|
| `order_preview` table | written for each preview (`journal.cpp:376`), never read, never pruned. Decision 0009 created it. |
| `order_current` view | no code queries it; it shows the last reported status, which can disagree with the app (`RUNTIME_MODEL.md` §4.4(b)). Decision 0009 created it. |
| `instrument.fetched_at` | written on each upsert, never read |
| `instrument.session_regular`, `listing_source`, `delisted` | declared, never read or written |
| `series.earliest_t` | `MarketStore::set_earliest` and `earliest` (`stores.hpp:177`, `:181`) have no caller |
| `watch_item.instrument_id` | written and read into the row, never used |
| `OrderJournal::current`, `op_count` | only tests call them |
| the journal's `instrument.id` in `payload_json` | written; a restore resolves the instrument by code and ignores it on purpose (§4.4(a)) |

## Decisions (owner, 2026-12-23)

Recorded in 0021. "Not chosen" is the other option the owner was offered.

| ID | Question | Decided | Not chosen |
|---|---|---|---|
| D1 | One number format for money, prices and quantities | **The user's locale everywhere** (`QLocale()`, which is the system's: no code sets a default). Digits, grouping, decimal mark and signs come from the locale; "$" marks USD amounts and the currency code marks others; "+" is added where the text is a change (P&L, a move). This is decision B of the earlier cleanup plan, carried through and extended from order text to all number text. Dates (month names) are not part of it. *Changed from the recommendation.* | US English everywhere. |
| D2 | Inputs of the "≈" estimate | **Quick Trade's rule for both forms:** the option's and the underlying's mids, each only from a live, fresh two-sided quote; otherwise no estimate and the reason. The chart ticket's `underlying_now()` stays for drawing and judging levels. | Keep both rules and document the difference. |
| D3 | The option bracket's confirmation | **One builder**, used by both forms; the countdown is the time the service has left. | Keep two, share the caution texts only. |
| D4 | Where settings keys live | **One catalogue, `src/store/setting_keys.hpp`** (`swa_store`, so `main.cpp`, `swa_trading` and `swa_ui` can all use it): each key's name, type and default; keys built at run time (`broker_<id>_<field>`, `chart_button_<key>`) list their prefix. Area structs such as `BracketDefaults` stay and use it. | Keys stay with their owners; only the duplicated ones move to a shared header. |
| D5 | Which settings writes wait | **Writes that gate trading or choose a broker wait for the commit** (`trading_enabled`, `trading_max_*`, `trading_market_quote_max_age_s`, `trading_accounts_seen`, `use_for_*`, `broker_*`), so a crash can't undo a switch-off. **All others are posted.** Reads come from an in-memory copy. | Every write waits, as now; only the reads are cached. |
| D6 | Column layouts | **Every table uses `ColumnChooser`.** An old saved layout is converted once, by name, and the old key removed. | Leave the three mechanisms; fix only the option chain's lost layout. |
| D7 | `order_preview` | **Stop writing it and drop it.** A preview is shown in the ticket and not needed later. Amends 0009. | Keep it, pruned to 30 days. |
| D8 | `order_current` | **Drop the view.** Nothing reads it, and it can contradict the app. Amends 0009. | Keep it, documented as "last reported status". |
| D9 | Unused market-store columns | **`instrument.fetched_at` stays and is still written, for debugging** (when the row was last fetched, read with an SQLite browser; no code reads it). **The others are never written** (`series.earliest_t`'s accessors are deleted; `session_regular`, `listing_source` and `delisted` have no writer) **and are dropped with the next market-store migration made for another reason**: a market migration copies the whole market cache to `market.db.bak-vN` first (`db.cpp:151-153`). *Changed from the recommendation, which also stopped writing `fetched_at`.* | Stop writing `fetched_at` too; or a market migration now. |
| D10 | `OrderJournal::current` and `op_count` | **Keep them, labelled as test and diagnostic seams** in `journal.hpp`. `current` is the replay check the runtime model's tests use. | Move them into the test rig. |
| D11 | The trade history after a fill | **Build the partial rebuild now**, without a measurement gate: charts skip re-filtering when their underlying's trades didn't change, and the service recomputes only the groups a new fill touches, checked against a full rebuild by a test. Before-and-after numbers are recorded, not used as a gate. *Changed from the recommendation (measure first, change code only over a 16 ms budget).* | Measure first. |
| D12 | One rule for order state | **One `apply` function in a new `src/trading/order_state.{hpp,cpp}`**, used by the live path and the replay, and gated by a restart-equivalence test and the owner's paper check. | Keep `fold_state` as the shared rule and only list the direct writes in `RUNTIME_MODEL.md`. |

## Phases

Order: text and helpers first (no order-path risk), then settings, then storage, then the order path. DE8 can run at any
time. DE9 goes last: it touches every order.

| Phase | Findings | Area | Implementer | Extra reviewer |
|---|---|---|---|---|
| DE0 | — | documents | — | — |
| DE1 | 4, 5 | `swa_base` (new formatter), `swa_trading`, `swa_ui`, `swa_chart` | infra-dev (`swa_base`, `swa_trading`), then ui-dev | — |
| DE2 | 1, 2, 3 | `swa_ui`, `swa_trading` (a constant) | ui-dev | trading-safety-reviewer |
| DE3 | 6 | `swa_store`, `swa_ui`, `main.cpp` | infra-dev | — |
| DE4 | 11 | `swa_store` | infra-dev | trading-safety-reviewer |
| DE5 | 7 | `swa_ui` | ui-dev | — |
| DE6 | 12 (code) | `swa_store`, `swa_trading` | infra-dev | — |
| DE7 | 10, 12 (schema) | `swa_store`, `swa_trading` | infra-dev | trading-safety-reviewer |
| DE8 | 9 | `swa_trades`, `swa_ui` (the chart window) | infra-dev, then ui-dev | — |
| DE9 | 8 | `swa_trading` | infra-dev | trading-safety-reviewer |

`code-reviewer` reviews every phase.

### DE0. Documents

- This plan, decision record 0021, the `STATUS.md` rows, and the plan's line in `CLAUDE.md` and `README.md`.
- The `RUNTIME_MODEL.md` correction found by the review: the Orders dock reads `OrderService::orders()`, not
  `OrderJournal::current`.
- **Exit:** the owner's answers to D1 to D12 are recorded in 0021 and in this plan's decisions table. Done 2026-12-23.

### DE1. One formatting module (findings 4, 5)

- **New `src/base/format.{hpp,cpp}`**, namespace `swa::fmt`, in `swa_base`, so the order service (`swa_trading`) and
  the UI share one rule: `money`, `money_signed`, `price`, `strike`, `quantity`, `age`, `plural`. They format with
  `QLocale()` (D1). The `fmt` block in `order_form.hpp:34-38` is replaced by it.
- **UI-only text** that needs types above `swa_base` (`paper_badge` takes `market::PaperFlag` or `hub::BrokerPaper`)
  goes in `src/ui/format.{hpp,cpp}`, built on the base functions.
- **Price decimals:** one rule for the five price helpers (today: "4 under 1, else 2"; "2, up to 4 when needed"; "the
  decimals given"). Recommended: 2, up to 4 when the value has them; a caller that knows the tick size passes the
  decimals.
- **The order service's text** (`money` and `qty_text`, `order_service.cpp:38-39`, which force English today) uses the
  base functions, so its messages and the ticket agree.
- Every copy in findings 4 and 5 is deleted; `wall_now()` becomes `base::now_ms()`.
- **Dates keep their format.** Month names (`round_trips.cpp:493`, `chart_trades.cpp:136`) are not part of D1.
- **Tests:**
  - a `[format]` test per function under two locales set with `QLocale::setDefault` (US English and German, restored
    afterwards): negatives, zero, NaN ("—"), grouping, sub-dollar prices, strikes such as 182.5 and 0.125;
  - tests that compared formatted literals compare with the formatter's output instead (decision B), so they pass
    whatever locale a CI machine has.
- **Behaviour:**
  - on a US English system, the minus sign is the locale's "-" where the chart ticket, Quick Trade and the order lines
    showed "−", and the chart's order lines gain digit grouping;
  - on any other locale, every page follows it (the trade history, the portfolio, the order service's messages, the
    charts' order and trade lines), not only the ticket.
- **Exit:**
  - no display number is formatted with `QLocale(QLocale::English)`, `en_us()` or `en()` under `src` (dates excepted);
  - no money, price, strike or clock helper is defined outside the two format files;
  - suite green;
  - `--screenshot` of a chart with order lines, the bracket ticket, Quick Trade and the trade history page, once under
    the system locale and once under a German one (`LC_ALL=de_DE.UTF-8` on Linux).

### DE2. One estimate, one confirmation (findings 1, 2, 3)

- **The lifetime:** `OrderService::kConfirmationMs`, public in `order_service.hpp`; the three UI copies go.
- **The estimate inputs:** `ui::option_estimate_inputs(...)` in `option_bracket_draft.{hpp,cpp}` returns the option
  mid, the underlying mid, the years (with today's one-minute floor), the rate, the IV, and the reason when one is
  missing, under D2's rule. `QuickTradePanel::snapshot` and the chart ticket's estimate (`chart_bracket.cpp:1055-1074`)
  both call it.
- **The confirmation:** `ui::option_bracket_confirm_details(...)` fills `BracketConfirmDetails` for an option bracket:
  the cost, the loss and gain at each level, the quote now, the countdown (D3: the time the service has left), and the
  cautions for each basis (Stock price, and Quick Trade's Option price). The form adds only what is its own (the chart
  ticket's session close, QB3's T6). The stock bracket's confirmation (`chart_bracket.cpp:1466-1490`) has one builder
  already and stays.
- **Tests:**
  - the same draft and quotes give identical details from both forms;
  - a stale option quote: the chart ticket shows no "≈" and gives the reason (new behaviour under D2);
  - the countdown equals the service's time left, in both forms;
  - the existing B10 and QB3 confirmation tests pass, changed only where D2 changes what they see.
- **Exit:** one definition of the lifetime; one function builds the estimate inputs and one the option bracket's
  details; trading-safety review (the confirmation is the user's consent).

### DE3. Settings in one catalogue (finding 6)

- **`src/store/setting_keys.hpp`** (D4): a `SettingKey<T>` per key with its name and default, and typed `get` and `set`
  over `UserStore`. Keys with a range keep their clamp next to the key (`trading_market_quote_max_age_s`: 1 to 15).
- Every literal in finding 6, and every other key `orm.json` F22 lists, reads through the catalogue.
- The Settings dialog reads and writes `use_for_<feature>` through `BrokerRegistry`, not by building the key.
- `orm.json` F22 points to the catalogue for the list of keys and keeps the encoding and the notes.
- **Tests:** every catalogue key round-trips its type and default; a malformed stored value reads as the default
  (unchanged behaviour). No other test changes.
- **Exit:** no settings key literal outside `setting_keys.hpp` and the owners of run-time-built keys.

### DE4. Settings read from memory (finding 11)

- `UserStore` reads the `setting` table once when it opens, into a map with its own mutex (not the database lock).
  `setting()` reads the map.
- `set_setting()` updates the map, then `post()`s the write, or `run()`s it for the keys D5 keeps waiting. The catalogue
  (DE3) marks those keys.
- The writer already drains its queue when the store closes (`StoreWriter::~StoreWriter`, `stores.cpp:149-155`); a test
  pins that.
- `RUNTIME_MODEL.md`: the map is new runtime state (owner `UserStore`, any thread, its own mutex, persisted through
  `StoreWriter`).
- **Tests:**
  - a read after a write returns the new value at once;
  - a second store opened on the same file after the first closes sees every posted write;
  - `trading_enabled` is committed when `set_setting` returns (read through a second connection);
  - a `[.bench]` case: 1,000 reads, and a width save while a journal batch is queued, before and after.
- **Exit:** no settings read reaches SQLite after the store opens; the D5 keys are durable when the call returns.

### DE5. One column layout mechanism (finding 7)

- `ColumnChooser` works on any item view with a horizontal header, so the tree views (Live symbols, Trigger events) can
  use it. Today its constructor takes a `QTableView`.
- The option chain, Live symbols, Trigger events and the watchlist move to it, each under a `<name>_layout` key.
- **Conversion, once:** when the old key exists and the new one doesn't, the old state is restored through Qt (or the
  watchlist's two keys are read), then saved by name, and only then is the old key removed. A state Qt refuses is
  dropped, as today.
- `remember_columns` and the watchlist's own layout code are deleted.
- **Tests:**
  - converting each old key keeps the order and the widths;
  - on the option chain, choosing another field keeps the other columns' widths;
  - the watchlist test for kept column widths (owner request 2026-12-17) passes; `requirements-traceability.md` follows
    it if it moves.
- **Exit:** one mechanism; the owner opens each table after upgrading and finds the layout kept.

### DE6. Unused storage, code only (finding 12)

- `instrument.fetched_at` stays and `upsert_locked` still writes it, for debugging (D9). `orm.json` F38 says why.
- `MarketStore::set_earliest` and `earliest` (series) are deleted, so nothing can write `series.earliest_t`.
- `instrument.session_regular`, `listing_source` and `delisted`: no code change; nothing writes them.
- `watch_item.instrument_id`: the code stops writing and reading it; the column goes in DE7's migration.
- `order_preview` (D7): the journal stops writing it; the table goes in DE7's migration.
- `OrderJournal::current` and `op_count` (D10): labelled as test and diagnostic seams in `journal.hpp`.
- The journal's `instrument.id`: no change.
- `orm.json`: observation 8 records each item's fate. `session_regular`, `listing_source`, `delisted` and
  `series.earliest_t` are marked "drop with the next market-store migration"; `fetched_at` is marked "kept for
  debugging (D9)".
- **Exit:** no code writes a column that nothing reads, except `instrument.fetched_at` (D9).

### DE7. The journal's start-up read, and the user store's one migration (findings 10, 12)

1. **Code only, first.** `OrderJournal::load` is split into the start-up read and a one-order read for `restore`,
   which then uses the `order_ref` indexes. Run the `[.bench]` cases at 1,000, 10,000 and 50,000 orders before and
   after; the numbers go in 0021.
2. **The migration** (the next `user_version`):
   - a partial index `order_event(order_ref, id) WHERE state IS NOT NULL`, so the "last state" subquery reads only
     state-bearing events, and an index on `order_op(created_at)`; added only if a test build with them is faster by
     a quarter or more at 50,000 orders;
   - `DROP TABLE order_preview` (D7), `DROP VIEW order_current` (D8), and `ALTER TABLE watch_item DROP COLUMN
     instrument_id`.
3. **Version order.** AB3 also bumps `user_version` (the v5 comment in `stores.cpp`). Whichever merges second takes the
   next number. As for v4 and v5, builds from before refuse trading on the migrated file (`UserStore::newer_than_build`),
   and the migration leaves `user2.db.bak-vN`.

- **Tests:** an `EXPLAIN QUERY PLAN` test against the bundled SQLite (3.54.1) shows that the start-up read doesn't scan
  `order_event` whole; the restart tests (every loaded order's state after a restart equals the state before) pass; a
  migration test from v5 (or AB3's version) keeps every journal row.
- **Documents:** `orm.json` (the indexes, the dropped table, view and column, observation 8), `RUNTIME_MODEL.md` §4.4(b)
  (the view is gone), and a note in 0009 that 0021 amends it.
- **Exit:** the start-up read meets the target set in step 1; trading-safety review (the journal is the order path's
  record).

### DE8. The trade history's partial rebuild (finding 9)

Built without a measurement gate (D11). The numbers are recorded before and after.

1. **Baseline.** Add to the hidden `[perf][trades]` test (`tests/app/test_trades_service.cpp:441`):
   - one fill at 4,999 rows, with the rebuild on the GUI thread;
   - one fill at 50,000 rows with 1, 4 and 9 charts' `for_underlying`;
   - in each case, the GUI-thread time from the journal append to the last chart's layer update.

   The numbers before and after go in 0015 and 0021.
2. **Charts skip unchanged underlyings.** `apply` reports the underlyings whose trades changed, by the charts' own rule
   (`market::symbology::root_underlying`). A chart whose underlying isn't among them keeps its layer and doesn't call
   `for_underlying` (`chart_window.cpp:3192`). Refresh, a settings change and a new lease still redraw every chart.
3. **The service recomputes only what a fill touches.**
   - New rows are grouped by broker and account. `normalise` runs again over each touched group's rows only. Its
     cross-row rules (corrections, commissions joined by exec id, one fill under two exec ids) stay within one broker
     and account. **Checked first:** if any rule reaches across accounts, the groups are by broker alone.
   - `build_trades` runs again only for the (broker, account, symbol) groups whose fills changed. That is its own
     grouping key (`round_trips.cpp:462`).
   - The account list and the cached results are rebuilt from the merged groups.
   - A full rebuild stays for the first build, Refresh, and a settings change (fee rates, the history start, the demo
     switch). The worker rule applies to the rows being recomputed: a touched group of 5,000 rows or more goes to the
     worker.
- **Tests:**
  - an equality test: seeded random batches of fills, corrections, late commissions and duplicate exec ids over several
    brokers and accounts; after each batch the partial result equals a full rebuild (fills, trades, accounts, skips),
    and the same over the synthetic history `--demo-trade-history` uses;
  - a chart whose underlying had no new fill isn't re-filtered; one whose underlying had one is;
  - the existing trade history and chart trades tests pass unchanged.
- **Exit:** the equality test passes for 1,000 seeds; the numbers are recorded.

### DE9. One rule for order state (finding 8)

1. **Audit, no code.** A table in 0021 of every write of `TrackedOrder::state` and of the fields §2.1 lists: what
   triggers it, whether it is journaled, and whether the replay reproduces it. Each field is classed as transient
   (rebuilt or reset on restart) or persisted.
2. **The function.** `src/trading/order_state.{hpp,cpp}`: one `apply` that takes a broker update, an execution, a local
   transition (dispatch, ack timeout, cancel or amend request, reconcile) or a restore, and returns the new state and
   the event to journal. The live path and `OrderJournal::load` both call it; `fold_state` becomes its internal rule.
   (The earlier cleanup plan's Phase 6 proposed this file; `order_service.cpp` was never split.)
3. **The equivalence test.** Seeded random sequences of updates, executions and local transitions through `TradeRig`;
   then a fresh `OrderService` loads the journal; every order's state, filled quantity, average price, error flag and
   executions must equal the live ones. It runs over the broker conformance suite's fakes too.

- **Documents:** `RUNTIME_MODEL.md` §2.1's enforcement rule 1 is marked implemented, with the function's place.
- **Exit:**
  - no assignment to `TrackedOrder::state` outside `order_state.cpp`;
  - the equivalence test passes for 1,000 seeds;
  - trading-safety review;
  - the owner's paper check on IB and Alpaca: place, amend, cancel, a partial and a full fill, a bracket, and a restart
    between each.

## Risks

- **DE1 and DE2 change visible text.** Tests that compared literals change in the same commit. Screenshots go with the PR.
- **DE4: a posted write is lost if the app crashes before the commit.** D5 limits that to display settings. A
  switch-off or a limit is never posted.
- **DE5: a user's layout lost in conversion.** Each old key has a conversion test, and the old key is removed only after
  the new one is saved.
- **DE7: the migration.** Older builds refuse trading on the migrated store. Coordinate the version number with AB3.
- **DE8: a partial result that differs from a full one.** The equality test gates the merge; Refresh still runs a full
  rebuild.
- **DE9: the order path.** The largest change in the plan. The equivalence test, the conformance suite, the safety
  review and the owner's paper check each gate the merge.

## Not in this plan

- Splitting the largest files (`chart_view.cpp` 3,550 lines, `chart_window.cpp` 3,401, `order_service.cpp` 3,172,
  `quick_trade.cpp` 2,027) beyond DE9's `order_state.*`. That is a separate decision.
- The line numbers that have drifted in `RUNTIME_MODEL.md` and `USER_JOURNEYS.md`.
- Moving the market store's `.bak` copy off the migration path.

## Verification for every phase

- Build on Windows (MinGW or MSVC); `ctest --test-dir build --output-on-failure -LE perf`. CI runs Linux, macOS and
  Windows.
- UI phases (DE1, DE2, DE5): the `--screenshot` smoke test of the views they touch.
- Store phases (DE4, DE6, DE7): `orm.json` updated in the same change, with the commit in `source`.
- Runtime state (DE4, DE9): `RUNTIME_MODEL.md` updated in the same change.
- `STATUS.md` and `requirements-traceability.md` updated where a phase or a requirement's test moves.
