# Plan: DRY and efficiency fixes (DE0 to DE9)

Status: **accepted by the owner, 2026-12-23.** D2 to D8, D10 and D12 stand as recommended; the owner chose otherwise on
D1 (the user's locale), D9 (keep `instrument.fetched_at`) and D11 (build the partial rebuild now). Written from the documentation review of
2026-12-23 (PR #104), which checked `docs/data-model/orm.json` and `docs/RUNTIME_MODEL.md` against the code. Every
finding below was confirmed in the code at `main` `e0ed137`. Line numbers are as of that commit and drift.
Decisions go in [`decisions/0021-dry-and-efficiency.md`](decisions/0021-dry-and-efficiency.md).

Amended 2026-12-23 after a second review ([`dry-efficiency-plan-review.md`](dry-efficiency-plan-review.md)), each point
checked in the code first. D1 to D12 stand. The amendments raised three questions, which the owner answered the same day:
see [O1 to O3](#questions-from-the-second-review-owner-2026-12-23).

DE9 amended 2026-12-24, before it starts: its restart-equivalence test asked for things the code doesn't do, and DE7 had
moved the replay. The owner accepted three rules: see [O4 to O6](#questions-from-the-review-before-de9-owner-2026-12-24).

The earlier [`trading-cleanup-plan.md`](trading-cleanup-plan.md) (2026-12-11) covered the Phase 8 order code. Several
of its fixes have come apart since: helpers it merged were copied again in the later forms, and its decision B
(the number format) was never carried through. This plan picks those up and adds what the bracket, Quick Trade and
trade history work introduced.

When a phase starts, `STATUS.md` changes in the same change. One branch and one PR per phase, against the fork's `main`.

## The twelve findings

| # | Finding | Kind | Phase |
|---|---|---|---|
| 1 | The "≈" option price is computed in three places, by two rules | DRY, behaviour differs | DE2 |
| 2 | The option bracket's confirmation is assembled twice | DRY, behaviour differs | DE2 |
| 3 | The 30 s confirmation lifetime is defined four times | DRY | DE2 |
| 4 | Money is formatted by twelve helpers that disagree | DRY, behaviour differs | DE1 |
| 5 | Small helpers copied between UI files | DRY | DE1 |
| 6 | Settings keys and defaults are string literals in several files | DRY | DE3 |
| 7 | Table column layouts are saved three ways | DRY, behaviour differs | DE5 |
| 8 | Order state changes in more than one code path | DRY, order path | DE9 |
| 9 | Every new fill rebuilds the whole trade history, and every chart re-filters it | Efficiency | DE8 |
| 10 | The journal's start-up read scans whole tables | Efficiency | DE7 |
| 11 | Settings writes wait behind unrelated writes; every read is a query | Efficiency | DE4 |
| 12 | Storage that nothing reads, and journal API only tests call | Unused | DE6, DE7 |

### 1. The "≈" option price, three places and two rules

Both forms estimate an option's price at a level of the underlying with Black-Scholes (`ui::option_iv`,
`ui::option_estimate`, `src/ui/option_bracket_draft.hpp:19-22`). They feed it different inputs:

| | Chart bracket ticket (B10) | Quick Trade (QB3) |
|---|---|---|
| Where | `BracketTicket`, `chart_bracket.cpp:1055-1074` | `QuickTradePanel::snapshot`, `quick_trade.cpp:1495-1516` |
| Option price | the mid of any two-sided quote, of any age | the mid, only from a live, fresh two-sided quote (`follow_problem`, `Follow::Mid`) |
| Underlying price | `underlying_now()` (`:784-793`): the last trade, else the mid, else the chart's close | the mid, only from a live, fresh quote |
| No usable quote | an estimate from whatever was there | no estimate, and the reason shown |

QB3's review chose Quick Trade's rule on purpose (commit `fea2b42`): an estimate from a stale or delayed quote shows a loss
the market no longer gives. The chart ticket still estimates from such quotes.

**The third place** is the chart's order lines: `ChartWindow::rebuild_orders` builds `env.option_estimate`
(`chart_window.cpp:2317-2332`) with the chart ticket's rule, and `chart_orders.cpp:189` shows an option exit's "≈" price and
P&L from it. Two facts matter for DE2:
- nothing on the chart holds the option's quote. It is there only while something else holds it (the Portfolio, at the
  lowest demand priority, once the position exists; the chain; a ticket);
- the lines are rebuilt when an order changes and every 30 s (`close_clock_`), not when a quote moves.

**The chart ticket's estimate is not display only.** With limit exits, each exit's limit price starts at its estimate and
follows it until the user types one (`chart_bracket.cpp:1076-1082`), and the confirmation binds that limit. So today a
stale quote can set the starting price of an exit that is then sent, although the box and the confirmation show it.

### 2. The option bracket's confirmation, twice

`chart_bracket.cpp:1420-1462` and `quick_trade.cpp:1900-1952` each fill a `BracketConfirmDetails`
(`order_ticket.hpp:130`): the cost, the maximum loss and the gain with their "≈", the quote now, and the cautions. The
caution sentences for a Stock price bracket are copied word for word. They have drifted already: Quick Trade caps the
dialog's countdown at the time the order service has left
(`std::clamp(c->expires_at - svc_->clock_now(), 0, kConfirmMs)`, `:1900`); the chart ticket adds a full 30 s (`:1420`).

### 3. The confirmation lifetime, four times

`kConfirmationMs = 30000` is private to `order_service.cpp:26`. The UI copies it as `kConfirmMs` in `order_form.cpp:22`,
`chart_bracket.cpp:60` and `quick_trade.cpp:115`. A change to the service's value leaves three countdowns wrong.

### 4. Money, twelve formatters

| Where | Locale | Grouping | Negative |
|---|---|---|---|
| `fmt::money`, `order_form.cpp:41` (the ticket) | the user's (`QLocale()`), currency string | yes | the locale's |
| `money`, `panels.cpp:88` (no currency sign) | the system's (`QLocale::system()`) | yes | the locale's |
| `money`, `portfolio_panel.cpp:37` | English | yes | "-" |
| `money_signed` and `money_plain`, `chart_bracket.cpp:66-75` | English | yes | "−" |
| `money`, `chart_orders.cpp:32` | none (`QString::number`) | **no** | "−" |
| `money`, `pnl_style.cpp:49` (trade history) | English | yes | "-" |
| `money_abs`, `pnl_style.cpp:47` | English | yes | none (the magnitude) |
| `money_short`, `pnl_style.cpp:54` | none for "$26.4K" and for amounts under $10, English for the rest | mixed | "-" |
| `signed_money`, `quick_trade.cpp:123` | through `fmt::money`: the user's | yes | "−" |
| `money0`, `order_ticket.cpp:58` | the user's | yes | the locale's, after the "$" |
| `money`, `order_service.cpp:38` | English | yes | "-" |

The order service's own text forces English (`money` and `qty_text`, `order_service.cpp:38-39`). The earlier cleanup
plan's decision B said order text uses the system locale and the service stops forcing English; the ticket does, the
service doesn't. So one order shows its cost in the user's locale on the ticket and in English in the service's
messages, and a loss can read −$1,234.50 on the bracket ticket, −$1234.50 on the chart's order line and -$1,234.50 on the
trade history page.

Other numbers split the same way: `format_price` (`base/types.cpp:104`, about 40 calls: the watchlist, the chart) uses the C
locale; about 45 `QString::number(…, 'f', …)` calls in `swa_ui`, `swa_chart` and `swa_trading` use none; the volumes at
`panels.cpp:327`, `:366` and `option_chain.cpp:179` use the system's; the percentage at `portfolio_panel.cpp:169` and
`percent` and `count` in `pnl_style.cpp:73-80` use English or none.

### 5. Copied helpers

| Helper | Copies |
|---|---|
| `wall_now()` | `chart_bracket.cpp:59`, `orders_panel.cpp:37`, `order_form.cpp:23`, `order_ticket.cpp:45`, `quick_trade.cpp:50`. `base::now_ms()` (`src/base/types.hpp:27`) is the same function; the earlier plan's 3a made it the one copy. |
| strike text (3 decimals, trailing zeros trimmed) | `strike_text`, `option_chain.cpp:58` and `quick_trade.cpp:52`; `number_text`, `chart_trades.cpp:27`; inline in `contract_label` (`round_trips.cpp:489`), `Instrument::display_name` (`base/types.cpp:127`) and `occ_display` (`symbology.cpp:51`). Identical. |
| price text | `orders_panel.cpp:39`, `pnl_style.cpp:82`, `portfolio_panel.cpp:43`, `order_form.cpp:28` (`fmt::price_text`), `chart_working.cpp:88`. Three different decimal rules, and a fourth in `format_price` (`auto_decimals`, `base/types.cpp:94`). |
| `plural` | `pnl_charts.cpp:25`, `trade_history_panel.cpp:73` |
| `paper_badge` | `chart_trades.cpp:33` (`market::PaperFlag`; unknown gives no text), `portfolio_panel.cpp:56` (`hub::BrokerPaper`; unknown gives "UNKNOWN") |
| `age_text` | `order_form.cpp:33` (`fmt::age_text`: a time and now; seconds, minutes, hours), `portfolio_panel.cpp:64` (a duration; no hours, so "120 min") |
| a bare quantity | `qty` (`chart_orders.cpp:38`) and `qty_text` (`chart_working.cpp:387`), identical, 2 decimals; `quantity` (`portfolio_panel.cpp:51`), 4 decimals; `count` (`pnl_style.cpp:75`), up to 4, trimmed; `num` (`orders_panel.cpp:38`), `qty_text` (`order_service.cpp:39`) and inline calls in the ticket and Quick Trade, 10 or 12 significant digits |
| contracts and shares ("2 contracts · 100 shares") | `quantity` (`pnl_charts.cpp:27`), `contracts_text` (`quick_trade.cpp:58`) |
| `en_us()`, `en()` | `pnl_calendar.cpp:22`, `pnl_charts.cpp:20`, `trade_history_panel.cpp:68`, `pnl_style.cpp:15`. Used for dates too, which stay (D1). |

### 6. Settings keys

| Key | Where it is spelled out |
|---|---|
| `trading_qty_buttons_shares`, `trading_qty_buttons_options` | constants in `order_ticket.cpp:42-43`; literals again in `dialogs.cpp:1560-1561` and `:1729-1730` |
| `portfolio_mark_freshness_s` (default 15) | `main.cpp:309`, `:353`; `dialogs.cpp:1392`, `:1475` |
| `build_on_save` (default true) | `dialogs.cpp:1413`, `:1474`; `script_editor.cpp:261`, `:314` |
| `use_for_<feature>` | `BrokerRegistry` owns it (`registry.cpp:109`, `:116`); the Settings dialog builds the key itself (`dialogs.cpp:1100-1107`) |
| `chain_strikes` | the fallback is `kDefaultStrikes` on one path and a literal `10` on another (`option_chain.cpp:429`) |
| `theme` (default "dark") | `main_window.cpp:227`, `:496`, `:500`, `:685`; `dialogs.cpp:1272`, `:1470` |
| `tool_cmake`, `tool_ninja`, `tool_cxx` | `main.cpp:474-475`; `dialogs.cpp:1403-1405`, `:1471-1473` |

A typo in one copy splits a setting in two with no error. `ChartPrefs` (`chart_prefs.hpp:27`) and `UiFont`
(`ui_font.hpp`) already show the better shape: one `load` and one `save` beside the struct. `BracketDefaults`
(`chart_bracket.hpp:57`) and `QuickTradeTpslDefaults` (`quick_trade.hpp:48`) are half of it: they only read, and
`TradingPage::save` writes their keys (`dialogs.cpp:1720-1728`), through shared constants.

`orm.json` F22 says it lists every key, but misses three: `retention_1m_days` and `retention_5m_days` (`main.cpp:490-491`,
read only: no page writes them) and `indicator_defaults/<script_id>` (`chart_window.cpp:1952`, `:1975`). `link_intervals`
(`main_window.cpp:723`) is read and has never had a writer, so its feature (charts in a link group sharing the interval)
can't be switched on.

### 7. Column layouts, three ways

| Mechanism | Tables | Stored as |
|---|---|---|
| `remember_columns` (`panels.cpp:177`) | option chain (`chain_columns`), Live symbols (`live_symbols_columns`), Trigger events (`trigger_event_columns`) | Qt's header state, base64 |
| `ColumnChooser` (`column_chooser.hpp`) | the Portfolio's positions; the Orders window's Positions and Transactions (`*_layout`) | JSON, by column name |
| the watchlist's own code (`panels.cpp:456-503`, `:594`, `:821`) | watchlist | two keys: `watchlist_columns`, `watchlist_widths` |

`ColumnChooser`'s header comment gives the reason it keeps layouts by name: Qt's saved state is discarded whole when the
column count changes. The option chain's column count follows its chosen fields (`option_chain.cpp:124`: two per field
and the strike), so choosing different fields loses the saved widths and order.

`ColumnChooser` can't take the option chain as it is: it finds a column by its header text, and the chain's call and put
columns have the same text ("Bid" twice; only the tooltip and the colour differ, `option_chain.cpp:242-255`). It also reads
the column names once, in its constructor, while the chain's columns change with `set_fields`.

### 8. Order state in more than one path

`RUNTIME_MODEL.md` §2.1 records this as open: "One `apply(TrackedOrder&, event)` function, called by the live path and by
the journal replay. **Not implemented.**" Today:
- `fold_state` (`journal.cpp:43`) is called by the replay (`journal.cpp:477`) and twice by the live path
  (`order_service.cpp:2780`, `:2966`), each with its own surrounding code;
- eleven places assign a `TrackedOrder`'s `state` (`order_service.cpp`), one of them (`:2967`) storing `fold_state`'s
  result:
  - a new order: `:1368`, `:2216`;
  - `set_state`: `:2537`;
  - an order from outside the app: `:2752`, `:2923`;
  - the live path: `:2785`, `:2882`, `:2959`, `:2967`;
  - a restore from the journal: `:3143`, `:3146`;
- the replay has a rule of its own beside `fold_state`: fills over a Rejected that only an error reported make the order
  PartiallyFilled (`journal.cpp:514-517`). The live path does the same in its own code (`order_service.cpp:2955-2970`), but
  can reach Filled;
- `TrackedOrder` holds 33 fields (`order_service.hpp:144-193`), several of which no event carries (§2.1 lists them).

Each local transition appears to be journaled; DE9's audit confirms it write by write. The next change is a risk: a new
transition written in one path and not the other gives a different state after a restart.

**The paths already disagree** in five cases (found 2026-12-24 by reading `cfc0f3c`, not by a test):

| Sequence | The running app | After a restart |
|---|---|---|
| An error's Rejected, then the broker's own Rejected | Rejected, error flag clear | Rejected, error flag set |
| The broker's Rejected, then an error's, on an order with a permanent reference | Unknown | Rejected |
| A partial fill, then an error's Rejected before the permanent reference is known | Rejected | PartiallyFilled, so Unknown |
| A fill known only from the broker's status (`status_filled`) | counted by `filled()` | 0: `from_journal` doesn't restore it |
| An error refuses one change while another is pending (found by DE9's audit) | still waiting | Rejected |

The rule for which states are final is also written a third time, in SQL: `startup_read_sql` (DE7).

### 9. The trade history after a fill

While the history is leased (the page, or any visible chart, whose Trades layer is on by default), a new fill re-reads
the new rows and then recomputes everything: `normalise` and `build_trades` over every fill ever recorded
(`TradeHistoryService::compute`, `trade_history.cpp:349`; `rebuild`, `:405`). Below 5,000 rows this runs on the GUI
thread (`worker_rows_`, `trade_history.hpp:204`); above, on a worker over a copy of all rows. Each chart then calls
`trades::for_underlying` again (`chart_window.cpp:3192`), which first builds a hash index over every fill, then scans every
trade (`chart_trades.cpp:57-78`), even when the chart's symbol has no trades.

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

- `UserStore::setting` (`stores.cpp:780-788`) takes the store lock, runs a query and parses JSON on every read. `src`
  has 67 reads and 54 writes.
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

### Questions from the second review (owner, 2026-12-23)

| ID | Question | Decided | Phase |
|---|---|---|---|
| O1 | D2 names the two forms. Does its rule also apply to the "≈" on the chart's **order lines** (finding 1)? | **No, a looser rule.** The lines keep today's inputs and keep showing "≈"; it is hidden only when the option's or the underlying's data is delayed, or the options market is closed. A snapshot, or a quote more than a few seconds old, still counts: a quote's time moves only when the broker sends one, so D2's rule would hide good estimates of quiet options. Nothing is sent from a line's "≈". | DE2 |
| O2 | D2 was put to the owner as a display change. It also decides where the chart ticket's **limit exits** start (finding 1): without a live quote, outside market hours for example, the two limit boxes no longer fill in and must be typed. Is that wanted? | **Yes, D2's strict rule**: a limit that will be sent shouldn't start from a stale price. | DE2 |
| O3 | `link_intervals` has a reader and no writer (finding 6). Add a checkbox in Settings, or delete it? | **Delete it**, the reader and the code behind it: no page has ever offered it. | DE3 |

### Questions from the review before DE9 (owner, 2026-12-24)

| ID | Question | Decided | Phase |
|---|---|---|---|
| O4 | A fill known only from the broker's status is lost at a restart. Restore it? | **Yes**, from `order_event.filled`, which is already written. It counts in the order's filled quantity, and not a second time against the shares free to close. | DE9 |
| O5 | Which wins, the broker's own Rejected or an error's? | **The broker's.** It is final and clears the error flag, and a later error can't reopen it. (A lookup that finds no order isn't the broker's word: 0021, "As built in DE9".) | DE9 |
| O6 | An error says Rejected on an order that has fills. Is it final? | **Never.** It is PartiallyFilled, or Filled when the fills cover the quantity. This also answers the question DE7 left in 0021. | DE9 |

## Phases

Order: text and helpers first (no order-path risk), then settings, then storage, then the order path. DE8 can run at any
time. DE9 goes last: it touches every order.

| Phase | Findings | Area | Implementer | Extra reviewer |
|---|---|---|---|---|
| DE0 | — | documents | — | — |
| DE1 | 4, 5 | `swa_base` (new formatter), `swa_market`, `swa_trading`, `swa_trades` (strike text), `swa_ui`, `swa_chart` | infra-dev (below `swa_ui`), then ui-dev | — |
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
  the UI share one rule: `money`, `money_signed`, `money_short`, `price`, `strike`, `quantity`, `contracts_and_shares`,
  `percent`, `age`, `plural`. They format with `QLocale()` (D1), never `QLocale::system()`, which ignores
  `QLocale::setDefault`. The `fmt` block in `order_form.hpp:34-38` is replaced by it.
- **`format_price`** (the C locale, about 40 calls) moves into it and follows the locale. So do the
  `QString::number(…, 'f', …)` calls whose text is shown.
- **Not touched: text a program reads.** Stored settings (`dialogs.cpp:1698`), JSON, wire messages and OCC symbols keep the C
  locale.
- **UI-only text** that needs types above `swa_base` (`paper_badge` takes `market::PaperFlag` or `hub::BrokerPaper`)
  goes in `src/ui/format.{hpp,cpp}`, built on the base functions.
- **Price decimals:** one rule for the five price helpers (today: "4 under 1, else 2"; "2, up to 4 when needed"; "the
  decimals given"). Recommended: 2, up to 4 when the value has them; a caller that knows the tick size passes the
  decimals. The watchlist and the chart pass theirs, so their decimals don't change.
- **Where the copies disagree, the one that stays:**
  - `quantity`: whole when whole, else up to 4 decimals, trimmed (`count`'s rule). A caller that needs more passes the
    decimals (the order service's messages, which show up to 12 digits today);
  - `age`: takes a duration, with hours (the ticket's rule, so the Portfolio's "120 min" becomes "2 h"). No time still gives
    no text in the ticket;
  - `paper_badge`: one overload per enum and one set of words. The text for an unknown flag is the caller's: none on a chart
    trade, "UNKNOWN" in the Portfolio, as today.
- **Strikes** use `fmt::strike` in contract names too (`contract_label`, `display_name`, `occ_display`), after a check
  that nothing compares or stores those names.
- **The order service's text** (`money` and `qty_text`, `order_service.cpp:38-39`, which force English today) uses the
  base functions, so its messages and the ticket agree.
- Every copy in findings 4 and 5 is deleted; `wall_now()` becomes `base::now_ms()`.
- **Dates keep their format.** Month names (`round_trips.cpp:493`, `chart_trades.cpp:136`) are not part of D1. Counts and
  percentages are numbers, so they are. The trade history's `en_us()` stays for dates only, as one shared helper with a name
  that says so.
- **Tests:**
  - a `[format]` test per function under two locales set with `QLocale::setDefault` (US English and German, restored
    afterwards): negatives, zero, NaN ("—"), grouping, sub-dollar prices, strikes such as 182.5 and 0.125;
  - tests that compared formatted literals compare with the formatter's output instead (decision B), so they pass
    whatever locale a CI machine has. A green suite in one locale doesn't prove it: find them with a grep for number
    literals in `tests/app`, then run the suite once with `LC_ALL=de_DE.UTF-8` on Linux.
- **Behaviour:**
  - on a US English system, the minus sign is the locale's "-" where the chart ticket, Quick Trade and the order lines
    showed "−", and the chart's order lines gain digit grouping;
  - on any other locale, every page follows it (the trade history, the portfolio, the order service's messages, the
    charts' order and trade lines), not only the ticket.
- **Exit:**
  - no display number is formatted with `QLocale(QLocale::English)`, `en_us()`, `en()`, `QLocale::c()`,
    `QLocale::system()` or a bare `QString::number(…, 'f', …)` under `src` (dates and program-read text excepted);
  - no money, price, quantity, strike or clock helper is defined outside the two format files;
  - suite green;
  - `--screenshot` of a chart with order lines, the bracket ticket, Quick Trade and the trade history page, once under
    the system locale and once under a German one (`LC_ALL=de_DE.UTF-8` on Linux).

### DE2. One estimate, one confirmation (findings 1, 2, 3)

- **The lifetime:** `OrderService::kConfirmationMs`, public in `order_service.hpp`; the three UI copies go.
- **The estimate inputs:** `ui::option_estimate_inputs(...)` in `option_bracket_draft.{hpp,cpp}` returns the option
  mid, the underlying mid, the years (with today's one-minute floor), the rate, the IV, and the reason when one is
  missing. It takes the rule to apply:
  - **strict (D2):** `QuickTradePanel::snapshot` and the chart ticket's estimate (`chart_bracket.cpp:1055-1074`);
  - **display (O1):** the order lines' (`chart_window.cpp:2317-2332`). Any two-sided option quote, and the underlying's last
    trade, else its mid, else the chart's close, as today; none when either quote is delayed or the regular session is
    closed (`MarketCalendar::is_open`; hours that aren't known count as open). The lines are still rebuilt on an order's
    change and every 30 s.
- **Limit exits on the chart ticket (O2):** a limit box starts from, and follows, an estimate only while D2's rule gives
  one. When the quote stops being live, a value already there stays. With no estimate yet, the box is empty and the note says
  why.
- **The confirmation:** `ui::option_bracket_confirm_details(...)` fills `BracketConfirmDetails` for an option bracket:
  the cost, the loss and gain at each level, the quote now, the countdown (D3: the time the service has left), and the
  cautions for each basis (Stock price, and Quick Trade's Option price). The form adds only what is its own (the chart
  ticket's session close, QB3's T6). The stock bracket's confirmation (`chart_bracket.cpp:1466-1490`) has one builder
  already and stays.
- **Tests:**
  - the same draft and quotes give identical details from both forms;
  - a stale option quote: the chart ticket shows no "≈" and gives the reason (new behaviour under D2);
  - limit exits with a stale quote: the boxes don't fill in, the bracket can't be sent until both are typed, and a typed
    limit is kept when the quote comes back;
  - an option exit's order line (O1) shows "≈" from a streaming quote, from a snapshot and from a quote a minute old; it
    shows none from a delayed quote or with the market closed;
  - the countdown equals the service's time left, in both forms;
  - the existing B10 and QB3 confirmation tests pass, changed only where D2 changes what they see.
- **Exit:** one definition of the lifetime; one function builds the estimate inputs and one the option bracket's
  details; trading-safety review (the confirmation is the user's consent).

### DE3. Settings in one catalogue (finding 6)

- **`src/store/setting_keys.hpp`** (D4): a `SettingKey<T>` per key with its name and default, and typed `get` and `set`
  over `UserStore`. Keys with a range keep their clamp next to the key (`trading_market_quote_max_age_s`: 1 to 15).
- Every literal in finding 6, every other key `orm.json` F22 lists, and the three it misses read and write through the
  catalogue. F22 gains those three.
- `BracketDefaults` and `QuickTradeTpslDefaults` get a `save` beside their `load`, as `ChartPrefs` and `UiFont` have, and
  `TradingPage::save` calls it.
- `link_intervals` is deleted (O3): the read and the handler in `main_window.cpp:722-726`, `ChartWindow::interval_chosen`,
  which nothing else uses, and the key in F22.
- The Settings dialog reads and writes `use_for_<feature>` through `BrokerRegistry`, not by building the key.
- `orm.json` F22 points to the catalogue for the list of keys and keeps the encoding and the notes.
- **Tests:** every catalogue key round-trips its type and default; a malformed stored value reads as the default
  (unchanged behaviour). No other test changes.
- **Exit:** no settings key literal outside `setting_keys.hpp` and the owners of run-time-built keys.

### DE4. Settings read from memory (finding 11)

- `UserStore` reads the `setting` table once when it opens, into a map with its own mutex (not the database lock).
  `setting()` reads the map. The map holds each value as it reads back from its JSON, not the `QVariant` passed in, so a
  read gives the same type before and after a restart.
- `set_setting()` updates the map first, then `post()`s the write, or `run()`s it for the keys D5 keeps waiting. The
  catalogue (DE3) marks those keys.
- The posted job captures the key and the text **by value**. Today's lambda captures by reference (`stores.cpp:794`),
  which is safe only because `run()` waits.
- **One key joins D5's waiting list: `chart_order_drag_confirm`.** Off, a dragged line sends the modify without asking, so
  losing a switch back to on would undo a safeguard. It follows D5's reason, and the list didn't name it.
- `trade_history_start.*` stays posted: if a crash loses it, cleared fills show again and the user clears them again.
  Nothing on the order path reads it.
- The writer already drains its queue when the store closes (`StoreWriter::~StoreWriter`, `stores.cpp:149-155`); a test
  pins that.
- `RUNTIME_MODEL.md`: the map is new runtime state (owner `UserStore`, any thread, its own mutex, persisted through
  `StoreWriter`).
- **Tests:**
  - a read after a write returns the new value at once;
  - a second store opened on the same file after the first closes sees every posted write;
  - `trading_enabled` is committed when `set_setting` returns (read through a second connection);
  - a `[.bench]` case: 1,000 reads, and a width save while a journal batch is queued, before and after.
- **Exit:** no settings read reaches SQLite after the store opens; the D5 keys are durable when the call returns. Both hold
  per `UserStore`: a change made to the file by another process shows after a restart (`RUNTIME_MODEL.md` says so).

### DE5. One column layout mechanism (finding 7)

- `ColumnChooser` works on any item view with a horizontal header, so the tree views (Live symbols, Trigger events) can
  use it. Today its constructor takes a `QTableView`.
- **A column's name is its own, not its header text.** The model gives it through a header role, falling back to the header
  text, so layouts already saved still read. The option chain gives "Call Bid", "Put Bid" and so on, and the menu and the
  dialog show those names.
- **Columns that change:** when the chain's fields change, `ColumnChooser` reads the names again and applies the saved order
  and widths. It keeps the widths of fields that are not shown now, so a field taken out and put back returns as it was
  (today `save` and `load` drop names the model doesn't have).
- **Hiding a chain column:** the chain already chooses its columns with its own menu (`columns_menu`, `chain_fields`). Its
  header menu offers order and reset only, so there is one way to hide a column.
- **Sizes the program sets are not the user's.** `LiveSymbolsPanel::rebuild` fits its first three columns on every rebuild
  (`panels.cpp:938`); it calls `refit()` instead (`fit_to_contents`), which leaves the user's widths alone.
- The option chain, Live symbols, Trigger events and the watchlist move to it, each under a `<name>_layout` key.
- **Conversion, once:** when the old key exists and the new one doesn't, the old state is restored through Qt (or the
  watchlist's two keys are read), then saved by name, and only then is the old key removed. A state Qt refuses is
  dropped, as today. For Live symbols only the order and the last column's width are converted: the other widths came from
  the automatic fit, and saved as the user's they would stop it for good.
- `remember_columns` and the watchlist's own layout code are deleted.
- **Tests:**
  - converting each old key keeps the order and the widths (Live symbols: as above);
  - on the option chain, choosing another field keeps the other columns' widths, and "Call Bid" and "Put Bid" keep
    different widths;
  - a Live symbols rebuild saves no width, and keeps one the user dragged;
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
- `orm.json`: observation 8 ("Columns that nothing reads" since DE7) records each item's fate. `session_regular`, `listing_source`, `delisted` and
  `series.earliest_t` are marked "drop with the next market-store migration"; `fetched_at` is marked "kept for
  debugging (D9)".
- **Exit:** no code writes a column that nothing reads, except `instrument.fetched_at` (D9) and the columns kept as a record
  (`orm.json` "Columns that nothing reads": the journal's record of what was confirmed and sent, and the times rows were saved).

### DE7. The journal's start-up read, and the user store's one migration (findings 10, 12)

1. **Code only, first.** `OrderJournal::load` is split into the start-up read and a one-order read for `restore`,
   which then uses the `order_ref` indexes. Run the `[.bench]` cases at 1,000, 10,000 and 50,000 orders before and
   after; the numbers go in 0021.
2. **The migration** (the next `user_version`):
   - a partial index `order_event(order_ref, id) WHERE state IS NOT NULL`, so the "last state" subquery reads only
     state-bearing events, and an index on `order_op(created_at)`; added only if a test build with them is faster by
     a quarter or more at 50,000 orders (*as built: the first earned its place, the second didn't; 0021*);
   - `DROP TABLE order_preview` (D7), `DROP VIEW order_current` (D8), and `ALTER TABLE watch_item DROP COLUMN
     instrument_id`.
3. **Version order.** AB3 also bumps `user_version` (the v5 comment in `stores.cpp`). Whichever merges second takes the
   next number. As for v4 and v5, builds from before refuse trading on the migrated file (`UserStore::newer_than_build`),
   and the migration leaves `user2.db.bak-vN`.

- **Tests:** an `EXPLAIN QUERY PLAN` test against the bundled SQLite (3.54.1) shows that the start-up read doesn't scan
  `order_event` whole; `load` returns the same orders, field by field, before and after the split and the indexes; the
  existing restart tests pass; a migration test from v5 (or AB3's version) keeps every journal row.
- **Documents:** `orm.json` (the indexes, the dropped table, view and column, observation 8), `RUNTIME_MODEL.md` §4.4(b)
  (the view is gone), and a note in 0009 that 0021 amends it.
- **Exit:** the start-up read meets the target set in step 1; trading-safety review (the journal is the order path's
  record).

### DE8. The trade history's partial rebuild (finding 9)

Built without a measurement gate (D11). The numbers are recorded before and after.

1. **Baseline.** Add to the hidden `[perf][trades]` test (`tests/app/test_trades_service.cpp:441`):
   - one fill at 4,999 rows, with the rebuild on the GUI thread;
   - one fill at 50,000 rows with 1, 4 and 9 charts' `for_underlying`;
   - in each case, the GUI-thread time from the journal append to the last chart's layer update, and how it divides between
     `rebuild_env`, `normalise`, `build_trades`, `accounts` and the charts.

   The numbers before and after go in 0015 and 0021.
2. **Charts skip unchanged underlyings.** `apply` reports the underlyings whose trades changed, by the charts' own rule
   (`market::symbology::root_underlying`). A chart whose underlying isn't among them keeps its layer and doesn't call
   `for_underlying` (`chart_window.cpp:3192`). Refresh, a settings change and a new lease still redraw every chart.
   - The skip is each chart's own. `changed()` still fires on every apply: the trade history page and the charts' order lines
     (`chart_window.cpp:609`) listen to it too.
   - The chart's key holds `applied_generation()` (`chart_window.cpp:3178`), which every rebuild changes; it takes a
     generation per underlying instead.
   - `for_underlying` stops indexing every fill: it looks up only the matching trades' legs. The fills are in id order, so a
     binary search does.
3. **The service recomputes only what a fill touches.**
   - New rows are grouped **by broker**. `normalise` runs again over each touched broker's rows only. Corrections,
     commissions and the recorded underlying are joined by exec id alone (`round_trips.cpp:52-71`), and nothing in the store
     says that the two rows name the same account, so broker and account together is not a safe group. Rows whose broker
     isn't known are a group of their own.
   - The price of that: with one broker in use, `normalise` still reads every row, and the saving is in `build_trades` and
     the charts. If the baseline shows `normalise` is most of the cost, say so in 0021 before narrowing the group.
   - `rebuild_env` walks every row on the GUI thread, also when a worker does the rest (`trade_history.cpp:365`). It keeps
     the brokers and accounts it has seen and looks only at new rows.
   - `build_trades` runs again only for the (broker, account, symbol) groups whose fills changed. That is its own
     grouping key (`round_trips.cpp:462`).
   - The account list and the cached results are rebuilt from the merged groups.
   - A full rebuild stays for the first build, Refresh, a settings change (fee rates, the history start, the demo
     switch), a change to the symbol master (`on_instruments_changed`), the clock (`on_clock`: options expire at the close
     with no new fill), and a lease taken while the result is stale. The worker rule applies to the rows being recomputed:
     a touched group of 5,000 rows or more goes to the worker.
- **Tests:**
  - an equality test: seeded random batches of fills, corrections, late commissions and duplicate exec ids over several
    brokers and accounts; after each batch the partial result equals a full rebuild (fills, trades, accounts, skips, and
    their order, trades that close at the same time included), and the same over the synthetic history
    `--demo-trade-history` uses. The seeds must include a correction and a commission recorded under another account than
    their execution's, and rows with no broker;
  - an option that expires with no new fill closes at the clock, after a partial rebuild too;
  - a partial rebuild logs only new skips (`log_new_skips`);
  - a chart whose underlying had no new fill isn't re-filtered; one whose underlying had one is;
  - the existing trade history and chart trades tests pass unchanged.
- **Exit:** the equality test passes for 1,000 seeds; the numbers are recorded. D11 sets no gate, but if the time at 4,999
  rows (all on the GUI thread) hasn't fallen, 0021 says which part is left.

### DE9. One rule for order state (finding 8)

Amended 2026-12-24, after DE7 and DE8, against `main` `cfc0f3c` (line numbers in this section are as of that commit). It is
more than a refactor: O5 and O6 change what the running app does with an order, and O4 what a restart restores. The safety
review covers all three.

1. **Audit, no code.** A table in 0021 of every write of `TrackedOrder::state` (eleven, as finding 8 lists), of
   `JournalOrder::state` (`journal.cpp:448`, `:486`) and of the 33 fields of `TrackedOrder`: what triggers it, whether it is
   journaled, and whether the replay reproduces it. The replay's PartiallyFilled at `:486`, where the live path can say
   Filled, gets its own row, and so does each case under O4 to O6. Each field is classed as transient (rebuilt or reset on
   restart) or persisted.
2. **The function.** `src/trading/order_state.{hpp,cpp}`: one `apply` that takes a broker update, an execution, a local
   transition (dispatch, ack timeout, cancel or amend request, reconcile) or a restore, and returns the new state and
   the event to journal. The live path calls it, and so does `replay` (`journal.cpp:373`), the one replay behind
   `OrderJournal::load` and `load_order` since DE7 (`load_order` also runs while the app does, from `restore`); `fold_state`
   becomes its internal rule. (The earlier cleanup plan's Phase 6 proposed this file; `order_service.cpp` was never split.)
3. **The three rules** (O4 to O6), in `apply`, so the live path and the replay share them:
   - **O4, fills known only from a status.** The replay restores `status_filled`: the largest `order_event.filled` among the
     order's events that carry a state (a warning's doesn't count, as live). The column is already written, so there is no
     migration. **A restored one must not count in `available_to_close`'s hold-back for finished orders**
     (`order_service.cpp:463-470`): the position list of the new connection already has that fill, as it has a journal
     execution's, and holding it back again would refuse a covered close.
   - **O5, the broker's own Rejected** (from any source but "error", or a "lookup": 0021) is final and clears the error flag, also over a
     Rejected that an error reported first. A later error doesn't reopen it.
   - **O6, an error's Rejected on an order with fills** is never final: the order is PartiallyFilled, or Filled when the
     fills cover its quantity, whichever came first. An order with a permanent reference still goes Unknown and is asked
     about, as now. In the replay "its quantity" is the largest one recorded (`max_quantity`), so an order whose amend may
     not have landed isn't called Filled too early.
4. **The start-up read's own copy of the rule.** `startup_read_sql` (`journal.cpp:509`) says in SQL which orders are final. It
   may read an order that turns out final, and must never skip one that the replay would call unfinished. Its exception for
   a Rejected order with an execution must then also cover one whose events report a fill (O4 with O6). It keeps using
   `order_event_state` (DE7's query-plan test).
5. **The equivalence test.** Seeded random sequences of updates, executions and local transitions through `TradeRig`;
   then a fresh `OrderService` loads the journal. It runs over the broker conformance suite's fakes too. It covers the
   **app's own orders**: one from outside the app has no op, isn't loaded from the journal, and comes back only when the
   broker reports it. What must be equal:
   - for every app order: the filled quantity (O4), the average price and the executions;
   - for an order in a final state: the state and the error flag (O5, O6);
   - for any other order: the state is **Unknown** after the load, not the live one. That is deliberate (`from_journal`,
     `order_service.cpp:3157`): the app doesn't claim that an order still works until the broker says so;
   - after a reconcile with the same fake broker, the state again, once **both** services have reconciled and nothing is
     pending: a cancel or an amend still waited on, or an order that timed out to Unknown, is only the running app's
     knowledge. This part is driven through the fake broker (its faults and fills), because an update published by hand never
     reaches it.

- **Tests, besides the equivalence test:** each of these live and after a restart, by name:
  - an error's Rejected, then the broker's own: Rejected, the error flag clear;
  - the broker's Rejected, then an error's, with and without a permanent reference: stays Rejected, the error flag clear;
  - a partial fill, then an error's Rejected before the permanent reference is known: PartiallyFilled, Unknown after the load;
  - the same with fills that cover the quantity: Filled;
  - a fill known only from the status: the filled quantity is the same after the load, and `available_to_close` isn't
    reduced by it;
  - the start-up read against `load(0)`: every order the replay calls unfinished is in both.
- **Documents:**
  - `RUNTIME_MODEL.md` §2.1's enforcement rule 1 is marked implemented, with the function's place, and rule 2 gets the
    audit's classes. Its rule "the state after a restart must equal the state the running app had" gains the exception above
    (Unknown until the broker reports), which the code already makes. `status_filled` leaves its list of fields no event
    carries, and its line numbers in §2.1 are brought up to date;
  - `orm.json`: `order_event.filled` leaves "Columns that nothing reads", and so does 0021's note of it in DE6.
- **Exit:**
  - no assignment to `TrackedOrder::state` or `JournalOrder::state` outside `order_state.cpp`;
  - the equivalence test passes for 1,000 seeds;
  - trading-safety review;
  - the owner's paper check on IB and Alpaca: place, amend, cancel, a partial and a full fill, a bracket, and a restart
    between each.

## Risks

- **DE1 and DE2 change visible text.** Tests that compared literals change in the same commit. Screenshots go with the PR.
- **DE2 changes where the chart ticket's limit exits start** (O2). With no live quote the boxes stay empty rather than
  start from an old price.
- **DE4: a posted write is lost if the app crashes before the commit.** D5 limits that to display settings. A
  switch-off or a limit is never posted.
- **DE5: a user's layout lost in conversion.** Each old key has a conversion test, and the old key is removed only after
  the new one is saved.
- **DE7: the migration.** Older builds refuse trading on the migrated store. Coordinate the version number with AB3.
- **DE8: a partial result that differs from a full one.** The equality test gates the merge; Refresh still runs a full
  rebuild.
- **DE9: the order path.** The largest change in the plan, and O4 to O6 change behaviour with it. The equivalence test,
  the conformance suite, the safety review and the owner's paper check each gate the merge.

## Not in this plan

- Splitting the largest files (`chart_view.cpp` 3,550 lines, `chart_window.cpp` 3,401, `order_service.cpp` 3,172,
  `quick_trade.cpp` 2,027) beyond DE9's `order_state.*`. That is a separate decision.
- The line numbers that have drifted in `RUNTIME_MODEL.md` and `USER_JOURNEYS.md`.
- Moving the market store's `.bak` copy off the migration path.

## Verification for every phase

- Build on Windows (MinGW or MSVC); `ctest --test-dir build --output-on-failure -LE perf`. CI runs Linux, macOS and
  Windows.
- UI phases (DE1, DE2, DE5): the `--screenshot` smoke test of the views they touch.
- Store phases (DE4, DE6, DE7) and DE9 (it reads `order_event.filled`): `orm.json` updated in the same change, with the commit in `source`.
- Runtime state (DE4, DE9): `RUNTIME_MODEL.md` updated in the same change.
- `STATUS.md` and `requirements-traceability.md` updated where a phase or a requirement's test moves.
