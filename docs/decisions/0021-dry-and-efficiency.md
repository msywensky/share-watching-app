# 0021: DRY and efficiency fixes

Status: **accepted (owner, 2026-12-23).** The plan, its twelve findings and its phases DE0 to DE9 are in
[`docs/dry-efficiency-plan.md`](../dry-efficiency-plan.md). Its decisions table gives each question with the option the
owner chose and the one not chosen. The answers are below.

This record:
- **amends [0009](0009-ib-and-alpaca-replace-eodhd.md):** D7 removes `order_preview` ("previews go only to
  `order_preview`") and D8 removes the `order_current` view, both in DE7's migration;
- **carries through decision B of [`trading-cleanup-plan.md`](../trading-cleanup-plan.md)** (order text in the system
  locale), which was half done, and extends it to all number text (D1).

## Context

The documentation review of 2026-12-23 (PR #104) checked `orm.json` and `RUNTIME_MODEL.md` against the code at
`e0ed137` and turned up twelve findings:
- **Copies that already behave differently:** the "≈" option estimate, the option bracket's confirmation, money
  formatting, and table column layouts.
- **Copies that are only waiting to drift:** the confirmation lifetime, small UI helpers, and settings keys.
- **One structural risk on the order path:** order state set in more than one place, recorded as open in
  `RUNTIME_MODEL.md` §2.1.
- **Three possible inefficiencies:** the trade history's rebuild after each fill, the journal's start-up read, and
  settings reads and writes.
- **Storage nothing reads.**

The earlier cleanup plan (2026-12-11) fixed several of these in the Phase 8 order code. They came back as the bracket,
Quick Trade and trade history work copied helpers instead of sharing them. Its decision B, the system locale for order
text, was carried out in the ticket but not in the order service.

## Answers (owner, 2026-12-23)

The owner chose otherwise than recommended on three:
- **D1, the number format: the user's locale everywhere.** The recommendation was US English everywhere.
  - Digits, grouping, decimal mark and signs follow `QLocale()`, on every page and in the order service's messages.
  - The formatter therefore lives in `swa_base`, so `swa_trading` shares it.
  - Dates are not part of it.
- **D9, unused market-store columns: `instrument.fetched_at` stays and is still written, for debugging.**
  - The others (`session_regular`, `listing_source`, `delisted`, `series.earliest_t`) get no writer and are dropped with
    the next market-store migration made for another reason.
  - The recommendation had also stopped writing `fetched_at`.
- **D11, the trade history: build the partial rebuild now.** The recommendation was to measure first.
  - Charts skip re-filtering when their underlying's trades didn't change.
  - The service recomputes only the broker, account and symbol groups a new fill touches, checked against a full
    rebuild by an equality test.
  - The numbers are recorded, not used as a gate.

As recommended:
- **D2:** Quick Trade's estimate rule for both forms.
- **D3:** one builder for the option bracket's confirmation, with the countdown the service has left.
- **D4:** one settings catalogue, `src/store/setting_keys.hpp`.
- **D5:** trading and broker settings writes wait for the commit; display settings are posted; reads come from memory.
- **D6:** every table's layout through `ColumnChooser`, converted once.
- **D7:** stop writing `order_preview` and drop it.
- **D8:** drop the `order_current` view.
- **D10:** keep `OrderJournal::current` and `op_count`, labelled as test and diagnostic seams.
- **D12:** one `apply` function in `src/trading/order_state.{hpp,cpp}`, gated by a restart-equivalence test and the
  owner's paper check.

## Amended after the second review (2026-12-23)

A second review ([`dry-efficiency-plan-review.md`](../dry-efficiency-plan-review.md)) was checked against the code, and the
plan amended. The answers above stand. What matters for the decisions:
- **D1:** counts and percentages are numbers, so they follow the locale; `format_price` and other C-locale display text do
  too. Stored values, JSON, wire messages and OCC symbols never do. The formatter uses `QLocale()`, not
  `QLocale::system()`: they are the same today, and a later "Language" setting (`QLocale::setDefault`) would then be
  followed.
- **D2 was described to the owner as a display change, and is more than that:** the chart ticket's limit exits start at the
  estimate, and that limit is sent. There is also a third user of the estimate, the chart's order lines.
- **D5:** `chart_order_drag_confirm` joins the writes that wait, for D5's own reason (a crash can't undo a safeguard).
- **D11:** the groups `normalise` runs over are by broker, not by broker and account: its joins go by exec id alone.
- **D12:** after a restart an order that isn't final is Unknown until the broker reports it, on purpose. The equivalence test
  allows for that.

The owner's answers to the three questions it raised (2026-12-23):
- **O1, the "≈" on the chart's order lines: a looser rule than D2's.** They keep showing it, and hide it only when the data is
  delayed or the options market is closed. It is display only, and D2's limit of a few seconds would hide good estimates of
  quiet options.
- **O2, the chart ticket's limit exits: D2's strict rule.** Without a live quote the limits aren't filled in and must be
  typed, because they are sent.
- **O3, `link_intervals`: deleted.** Nothing could ever switch it on.

## Amended before DE9 (2026-12-24)

A review of DE9 against `main` `cfc0f3c` found that its restart-equivalence test could not pass as written: the running app and
the replay already disagree in four cases (the plan's finding 8 lists them). D12 stands. The owner's answers:
- **O4, a fill known only from the broker's status is restored** from `order_event.filled` (no migration). It must not be held
  back again from the shares free to close: after a restart the broker's position list already has it.
- **O5, the broker's own Rejected is final** and clears the error flag, also over an error's Rejected; a later error doesn't
  reopen it. Before, such an error made an acknowledged order Unknown until a restart.
- **O6, an error's Rejected never ends an order with fills:** it is PartiallyFilled, or Filled when the fills cover the
  quantity.

So DE9 changes order behaviour and is not only a refactor. The equivalence test covers the app's own orders, and compares the
states of unfinished ones only once both sides have reconciled and nothing is pending.

## Consequences

- One formatting module and one settings catalogue become the places new UI code takes these from. `code-reviewer`
  checks that new code doesn't define its own.
- Builds from B10 (2026-12-21) up to DE7 refuse trading on the file its migration made (version 6), as for v4 and v5; older
  ones have no such check. AB3's bump takes the
  next number, 7.
- The market store's unused columns stay until a market-store migration is needed for another reason (D9);
  `instrument.fetched_at` stays for good, as a debugging aid.
- Number text follows the user's locale everywhere (D1), so tests compare with the formatter's output, never with
  literals.

## Measurements (to fill in)

- **DE4** (one PC, Release, MSVC; three runs; `swa_tests "settings reads*"`):

  | | Before | After |
  |---|---|---|
  | 1,000 settings reads | 4.3 to 7.0 ms | 0.11 to 0.19 ms |
  | A column width save behind 2,000 queued journal writes | 13 to 16 ms | 0.013 to 0.015 ms |
  | A trading limit behind the same queue (waits, by D5) | 14 to 17 ms | 14 to 18 ms |

- **DE7** (one PC, Release, MSVC; three runs of a median of five; `swa_tests "a restart with a year of finished history*"`):
  the start-up read with that many finished orders from an earlier year and 1,000 open ones from this year.

  | Finished orders | Without `order_event_state` | With it |
  |---|---|---|
  | 1,000 | 19 to 22 ms | 18 to 23 ms |
  | 10,000 | 66 to 68 ms | 46 to 55 ms |
  | 50,000 | 415 to 438 ms | 180 to 188 ms |

  One order read by its ref takes about 0.1 ms at every size. Its op statement alone took 34 ms at 50,000 orders before,
  because it scanned `order_op`.
- **DE8** (one PC, Release, MSVC; one broker and account, round trips on nine underlyings, each chart on its own; the
  median of nine single fills on one of them, one run before and two after; `swa_tests "one new fill with*"`). GUI-thread
  time from reading the fill's row to the last chart's layer, in ms. The journal's write and the later repaint aren't in it.

  | Rows | Charts | Before | After | Before: `rebuild_env`, the rebuild, taking the result, the charts | After |
  |---|---|---|---|---|---|
  | 4,997 | 1 | 16 | 12 to 13 | 0.2, 10.4, 0.6, 5.0 | 0.01, 8 to 9, 0.1, 3 to 5 |
  | 4,997 | 4 | 23 | 10 to 11 | 0.2, 12.4, 0.6, 9.3 | 0.01, 7 to 9, 0.04, 3 |
  | 4,997 | 9 | 30 | 10 to 16 | 0.2, 8.1, 0.5, 21 | 0.01, 7 to 11, 0.1, 3 to 5 |
  | 50,009 | 1 | 40 | 35 to 36 | 2.1, on a worker, 4.4, 33 | 0.01, on a worker, 5, 30 to 31 |
  | 50,009 | 4 | 120 | 35 to 36 | 1.7, on a worker, 5.1, 113 | 0.01, on a worker, 5, 30 to 31 |
  | 50,009 | 9 | 258 | 32 to 38 | 1.6, on a worker, 4.1, 252 | 0.01, on a worker, 4 to 5, 29 to 33 |

  The rebuild itself, by step, in ms:

  | Rows | | `normalise` | accounts | `build_trades` | comparing and merging |
  |---|---|---|---|---|---|
  | 4,997 | before | 6 to 9 | 0.7 to 1.0 | 1.5 to 2.9 | — |
  | 4,997 | after | 5 to 9 | 0.6 to 1.0 | 0.02 | 0.6 to 1.1 |
  | 50,009 | before (worker) | 60 to 76 | 6 | 23 to 29 | — |
  | 50,009 | after (worker) | 64 to 86 | 6 to 9 | 0.02 | 6 to 8 |

  What is left: with one broker in use, `normalise` still reads every row and is now four fifths of the rebuild. The group
  stays the broker: below 5,000 rows that is under 10 ms, and above it a worker does it. One chart's 30 ms at 50,000 rows is
  building the layer of its own underlying's 1,400 trades.

## DE9 audit (2026-12-24)

Taken at `cfc0f3c`, before the change. Every write of an order's state, whether the journal has it, and what the replay made of
it:

| Write | Trigger | Journaled | The replay |
|---|---|---|---|
| `send`, `send_bracket`: Submitting | the app sends an order | the op, and a local event | the same |
| `set_state`: PendingReplace, PendingCancel | an amend or a cancel is sent | a local event | the same |
| `set_state`: Unknown | no acknowledgement in 10 s; no answer for a bracket's leg; an error on an acknowledged order | a local event | the same |
| `set_state`: Rejected | the router refused before the transmit | a local event | the same |
| `set_state`: the state before the change | a change refused or undone | a local event, only when the state moved | **a gap:** with another change still pending the state didn't move, so the error's Rejected was the last row, and a restart loaded a working order as Rejected |
| `on_update`: a new outside order | a report on an order the app doesn't know | the report | not read: an outside order has no op |
| `on_update`: a final state gives way (Unknown for a moment) | broker evidence over an error's Rejected | the report | the same |
| `on_update`: the report's state | any other report | the report, before it is applied | **the error flag differed** when the broker's Rejected followed an error's; **the state differed** when an error's followed the broker's on an acknowledged order (O5) |
| `on_execution`: a new outside order, Filled | a fill of an order the app doesn't know | the execution | not read |
| `on_execution`: an error's Rejected gives way (Unknown for a moment) | a fill after it | the execution | the same |
| `on_execution`: PartiallyFilled, Filled | the fills' total | a local event when the state moved | the same |
| `from_journal`: a final state, or Unknown | a restart, or an order the broker reports that isn't in memory | nothing new | - |
| `journal.cpp:448`: the fold | the replay | - | the rule |
| `journal.cpp:486`: PartiallyFilled | the replay: fills under an error's Rejected | - | **only here:** the running app left a Rejected that came after the fills (O6), and said Filled where the fills covered the order |

The fields of `TrackedOrder`:

| Class | Fields |
|---|---|
| Persisted, from the order's ops | `order_ref`, `broker`, `account`, `paper`, `request` (as last sent; a finished order as the broker last described it), `client_id`, `last_op`, `replaces`, `created`, `dispatched` |
| Persisted, from its events | `state` (Unknown when not final), `final_from_error`, `broker_status`, `message`, `broker_order_id`, `perm_ref`, `executions` (without `received`, the time this run got them), `updated`; `status_filled` was not restored (O4) |
| Derived when read | `app_owned` (true: only the app's orders have ops), `changed_outside`, `conditions_outside` (the last report's details against the request), `maybe_sent` (not dispatched), `resolved` (the last status is the app's "resolved"), `pending_amend` and `net_floor` (an amend that may not have landed) |
| Runtime only, reset | `warning` (its text is in the event's message), `amend_waiting`, `pending_cancel`, `before_change`, `replaced_by` (comes back with the broker's report), `checked`, `reconcile_mark` |

From DE7's second review: an order that an error rejected and that then filled replayed as partially filled even when its fills
covered the whole quantity, so it showed as Unknown at every start until it was marked resolved. Decided 2026-12-24 (O6): the
replay says Filled then. The running app already journaled Filled after such an execution, so this is for rows without that event.

## As built in DE1 (2026-12-23)

- `swa::fmt` is in `src/base/format.{hpp,cpp}`. Beyond the planned functions it has `number`, `number_signed` and `decimal`
  (greeks, volumes, percentages), `plain` (the C locale, for the chart's draw log) and `english_dates`.
- **Money's place follows the locale too:** "$1,985.00" in English, "1.985,00 $" in German.
- **Order text never rounds a quantity:** tickets, confirmations, the Orders panel, Quick Trade and the order service's
  messages pass `fmt::kShareDecimals` (9). The duplicate-order key keeps the C locale.
- **`paper_badge` is one function, not two:** `market::PaperFlag` is an alias of `hub::BrokerPaper`.
- **The tests keep their literals.** The plan had them compare with the formatter's own output, which can't catch a wrong
  formatter. Instead `test_main.cpp` pins US English, so every machine gives the same text, and `SWA_TEST_LOCALE=de_DE`
  runs the suite in German. What failed there was US text in a comparison, or US text typed into a German number box
  ("103.5" reads as 1035, which is how Qt's box already worked): nothing in the app reads its own display text back.
- **Visible in US English:** "-" where the chart ticket, Quick Trade and the order lines had "−"; digit grouping in the
  chart's prices and order lines; a quote's last or mid shows up to 4 decimals (10.025, not 10.03), and so do the order
  prices; a strike has one form everywhere (the Portfolio's "200.00" is "200"); "2 h", not "120 min", in the Portfolio.

## As built in DE2 (2026-12-23)

- **The estimate:** `ui::option_estimate_inputs` serves the chart ticket and Quick Trade (`EstimateRule::Strict`) and the
  chart's order lines (`EstimateRule::Display`, O1). The chart ticket's note gives the reason when there is no estimate, in
  Quick Trade's words.
- **A quote can stop being live without a tick,** so the chart ticket checks once a second.
- **Limit exits (O2), one addition:** a limit that is already there stays when the quotes stop being live, as decided, but is
  cleared if its level then moves. It was the estimate for another level, and it would be sent.
- **The confirmation:** `ui::option_bracket_confirm_details` reads everything from the confirmation itself and from quotes taken
  at the press, for both forms and both bases, including the close caution (both forms made it the same way). The chart
  ticket's "Quote now" gives the underlying's live mid, as Quick Trade's does, not its last trade.
- **One addition:** without an estimate the confirmation says why the loss and the gain aren't shown. Before, the two rows
  were just missing.
- **The countdown** is the time the service has left (`ui::confirm_deadline`), for a single order and a stock bracket too.
- **After the trading-safety review (2026-12-23).** It found nothing sent that differs from what is confirmed. Changed:
  - **The wheel** changes a box of the chart ticket only while it has focus, as in Quick Trade (`ui::wheel_only_with_focus`, now
    one rule for both), and an empty box can't be stepped. A scroll over the ticket could set both limits to one tick.
  - **A value typed again** counts as typed, though it didn't change the box. 0 is no limit: it follows the estimate again.
  - **"Live" is never older than 15 s** for an estimate, whatever "Live marks no older than" allows (up to 10 minutes).
  - **A limit exit's loss and gain are at its limit**, the least it sells for, with the estimate beside it.
  - **Review takes text typed and not yet committed,** and refuses text that isn't a value.
  - **"Quote now" says when the option's quote** is delayed, a snapshot or old. The ticket's note says when limits that weren't
    typed are from the last live quotes.

## As built in DE3 (2026-12-23)

- **The catalogue:** `src/store/setting_keys.hpp` has a `SettingKey<T>` per key (name, type, default and, where it has one, its
  range), read with `store::get_setting` and written with `store::set_setting`. A key built at run time has its prefix there
  and is built by its owner. No stored name or encoding changed, so no migration.
- **A damaged value reads as the key's default.** Most readers did this already; the plain ones read damaged text as
  0 or on. The exception is the trading limits: a damaged `trading_max_contracts`, `trading_max_shares` or
  `trading_max_notional` counts as 0, as before, which refuses opening orders until it is set again (the default could be above
  the owner's limit; changed after DE4's safety review). A damaged `trading_enabled` still reads as no account enabled.
- **On and off** are read the same way for every switch (true, 1, on, yes; false, 0, off, no; else the default).
- **`link_intervals`** and `ChartWindow::interval_chosen` are gone (O3). A row left in a store is ignored.

## As built in DE4 (2026-12-23)

- **Reads:** `UserStore` reads the `setting` table once, when it opens, and answers from that copy under its own lock. A read
  no longer waits for a journal write on another thread.
- **Writes that wait** are marked in the catalogue (`SettingKey::waits`); `keys::waits` adds every `broker_*` and `use_for_*`
  key. The rule goes by the key's name inside `UserStore::set_setting`, so a caller that writes by name can't miss it.
- **Memory and file stay in step:** the copy changes and the write is queued under one lock, so two threads writing one key
  leave the file with what a read returns. The wait for the commit is outside that lock (`StoreWriter::submit`).
- **When a waited write fails** (a full disk), the app keeps the new value until it closes, Settings names the settings that
  weren't saved, and pressing OK there again retries them. Before, a read went back to the old value and nothing was said.

After the trading-safety review:
- **Two windows of the app on one store** (the real one and `--demo`): a value that didn't change isn't written, and an account
  switch changes only its own entry in the file, so a window with an old copy can't put back a safeguard the other changed.
  It still works with its old copy until it restarts.
- **The store doesn't open when its settings can't be read to the end:** the safeguards would read as their defaults.
- **`portfolio_mark_freshness_s` waits too:** it decides whether a dragged order line has a price to warn with.
- **A failed COMMIT is rolled back** (`Transaction::commit`). It could stay open, so that a write reported as failed, an order
  intent among them, was saved with a later one.
- **"Waits for the disk" means a crash of the app, not a power cut:** the stores use WAL with `synchronous=NORMAL`, so the last
  commits can be lost with the power. That was so before, for the order journal too.
- **Kept as it is (owner, 2026-12-23):** with drag confirmation off, a limit dragged through the market asks first only when
  there is a recent price to compare with; without one the change is sent. Asking whenever there is none would ask often for
  quiet options.

## As built in DE5 (2026-12-23)

- **One mechanism:** the option chain, the watchlist, Live symbols and Trigger events use `ui::ColumnChooser`, as the
  positions and transactions tables do. `remember_columns` and the watchlist's own layout code are gone. Every header now has
  the same right-click menu; the watchlist's keeps "Fit columns to contents".
- **The option chain's widths aren't the user's.** The plan expected them to be kept when the fields change, but the chain's
  columns stretch across the window (so Strike stays in the middle) and can't be dragged wider. Its order is what is kept: a
  field taken out and put back returns to its place. The mechanism itself keeps widths by name for columns that come and go
  (tested on a model of its own).
- **A column's own name** comes from the header role `kColumnNameRole` ("Call Bid", "Put Bid"), else its text.
- **The watchlist's model holds every column** and the header hides those not chosen, as `ColumnChooser` expects. Showing Bid or
  Ask from the header's menu asks for quotes at once.
- **What counts as the user's width:** not one the program sets, nor that of a column that stretches, nor the one a column gets
  back when it stops stretching.
- **Conversion:** an old key is read on a header of its own, saved by name, then removed, when its table is first made. Default
  and stretched widths aren't converted. An older build run afterwards starts from its defaults for these four tables, and what
  it saves is not converted again.
- **A closing tree deletes its header before its model,** whose last reset the chooser hears; it does nothing once the header is
  gone (a crash found by the tests before this was merged).

## As built in DE6 (2026-12-23)

- **Previews aren't stored** (D7): `OrderJournal::record_preview` is gone and the ticket shows the broker's answer as before.
  The table, with what older versions wrote, goes in DE7.
- **A watchlist row has no instrument id:** `store::WatchItem::instrument` is gone; rows were always found by symbol.
- **`MarketStore::set_earliest` and `earliest` (series) are gone** (D9). The instrument's own bound, which IB uses, stays.
- **`OrderJournal::current` and `op_count`** are labelled as for tests and diagnosis (D10).
- **More columns are written and never read** than the plan listed, found by checking every column. They are kept as a record:
  on `order_op`, the profile, connection generation, payload hash and acknowledgements; on `order_event`, the broker's reported
  filled (read again since DE9), average and remaining; and the times plugins, workspaces, layouts and scripts were saved. The plan's exit criterion
  now says so, and `orm.json` ("Columns that nothing reads") lists them.

## As built in DE7 (2026-12-23)

- **One replay, two reads:** `OrderJournal::load(since)` for the start and `load_order(ref)` for one order share it. The one-order
  read uses the ref indexes and no longer scans `order_op`. Which orders a start reads changed in one case, below.
- **The event index earned its place, the `created_at` one didn't** (another 5 % at 50,000 orders, against the plan's quarter),
  so only `order_event_state` was added. Asking for the last state order by order, or choosing the orders from indexes alone,
  was slower than the query as it stood, so that stayed.
- **The gain depends on real order refs.** They are UUIDs, so an order's rows are scattered through the index. The benchmark
  used "ref-1", "ref-2", which showed almost no gain; it now uses UUIDs.
- **User version 6** drops the `order_current` view, the `order_preview` table and `watch_item.instrument_id`, and adds the index.
  No `order_op` or `order_event` row changes (tested row by row), and `user2.db.bak-v5` holds the store from before.
- **Older builds on a version 6 file:** builds from B10 (2026-12-21) on refuse to place or change orders when they open it;
  earlier ones have no such check. A build already running when the file is updated goes on trading, and what it records is
  kept. Builds from before DE6 also show an
  empty watchlist there, because they ask for the dropped column. The rows are still in the file.
- **Two windows updating the store at once:** the second one sees that the step is done instead of failing on it
  (`store::migrate`).

After the trading-safety review:
- **An update step is made whole or not at all, also when another program holds the lock.** A `BEGIN` that failed was ignored, so
  each statement went in on its own, and a store left half updated never opened again. The app now says that another program is
  using the store, and the next start tries again.
- **The same for order intents:** when the writer gets no transaction, a write whose caller waits for the answer doesn't run. An
  intent reported as not recorded (so nothing was sent) could be in the file and come back at the next start as an order that
  may have been sent. Queued writes (fills, statuses) are still tried one by one.
- **The price cache has the same writer,** so its waiting writes are skipped too: bars that couldn't be saved leave their range
  uncovered, the chart says so, and the range is asked for again at the next load. Clearing a corrected minute's coverage is a
  queued write, which is still tried.
- **A newer build that updates the store first counts:** the version check (`store.newer`) sees the version the file has then.
- **The copy from before an update is SQLite's own backup,** made under the lock: it holds what other windows still have in the
  WAL, and is never one of a store already updated. An earlier copy goes only once the new one is whole. If it can't be made, the
  update goes on and the log says so; if an earlier copy is in use, the new one keeps its `.part` name and the log gives it.
- **A journal that can't be read to its end refuses placing and changing orders** (`journal.unread`) until a start reads it
  whole. A read that breaks off is tried once more first. An order the app could read can still be cancelled; one it couldn't
  comes back from the broker as an order from outside the app, which can only be cancelled with the broker. Before, a damaged
  file looked like a journal without those orders. "Show earlier orders" failing changes nothing about trading: the start's
  read has every order that may be open. It adds no order then, and the panel says so.
- **The start-up read keeps an old order that an error rejected and that then filled** (the replay counts it as working:
  the start now reads every rejected order that has an execution and lets the replay decide), and an
  event without a ref, which the app never writes, no longer hides the open orders of earlier years.

## As built in DE8 (2026-12-23)

- **`trades::rebuild_all` and `rebuild_brokers`** (`src/trades/rebuild.{hpp,cpp}`) are pure functions over the rows by broker.
  The partial one normalises the touched brokers' rows again, compares their fills with the last ones, and builds again only
  the trades of contracts whose fills differ. `TradeHistoryService` runs either, on the GUI thread or a worker.
- **Two rules of the engine changed, so that a part can equal the whole:**
  - corrections, commissions and the recorded underlying are joined by exec id **within a broker** (any account). The
    store keeps an exec id once for all brokers, so two brokers' executions never share one; but a commission or a correction
    could join another broker's execution. Rows with no broker join only each other: the journal writes an
    order's rows under one ref, so their executions have no broker either;
  - trades that open and close at the same times are ordered by the fill that opened them, not by which contract came first.
- **An account's answers are compared too.** The paper flag is known only from the login on, and a rate or a history start can
  change: a broker whose answers differ from the last time is normalised again with the next rows. Before, every fill did that.
- **The clock:** a fill read after the close and before the clock's timer gives a full rebuild, and a result that was started
  before the close keeps the close as its next clock. Before, a rebuild on a worker that ran over the close left the day's
  options open until midnight.
- **An expired option's value and check** (a cash-settled one's intrinsic value, in the money or not) need its underlying's
  close from the price cache. The service remembers the closes it asked for and didn't get, for options that expired within
  the last week; once one is there, the next fill gives a full rebuild. A close from longer ago counts at the next full
  rebuild.
- **A lease taken after new rows or a change nobody looked at** gets a full rebuild, so every chart is drawn again.
- **Charts** keep their layer while `underlying_generation(symbol)` is unchanged. `for_underlying` finds a leg's fill by a
  binary search.
- **Checked:** partial against full over 1,000 seeds of random rows (40 in the suite), the synthetic history read in parts, and
  the service on either thread. The measurement is in `test_chart_trades.cpp`, where the chart windows are, not in
  `test_trades_service.cpp` as the plan said.

After the code review: a change marked while nobody looked was lost when a read already scheduled then ran (an option could stay
open past its expiry until midnight, or a symbol the master had just learnt stay missing); that read's rebuild is now a full one.
The closes above were left to the next full rebuild, which also showed a cash-settled option's P&L without its value until then.

## As built in DE9 (2026-12-24)

- **`src/trading/order_state.{hpp,cpp}`** holds the rule (`fold_state`, with O5) and the only code that assigns an order's state:
  `apply` (an event), `apply_fills` (the fills changed) and `apply_restore`, for `TrackedOrder`, and `apply` and `apply_fills` for
  the replay's `JournalOrder`. `OrderService` still decides what an event is about: which pending change it answers, whether an
  error is about the order at all. It returns whether the state moved, and the caller journals; the plan had it return the event.
- **O6 in the replay is applied after the last event,** not at each one. The running app journals what it made of the fills, so
  only rows without that event need it, and applying it at each event could make an order final that the app still held as
  waiting. The quantity is the largest any op or report gave.
- **A fifth difference, found by the audit:** an error that refuses one change while another is pending now journals the state the
  order keeps. Before, a restart loaded that order as Rejected until the broker reported it.
- **O4 needed one more field,** `status_restored`: the part of `status_filled` read from the journal. `TrackedOrder::status_ahead`
  (a status's fill whose execution hasn't arrived) leaves it out, for the shares free to close and for Flatten, which would
  otherwise have refused after every restart.
- **One addition:** when an error rejects an order that already has fills, the broker is asked about it, as for one set aside as
  Unknown. When the error came first and a fill follows, nothing is asked: the fill is the broker's evidence.
- **The start-up read** also keeps a rejected or replaced order whose events report a fill. It may read an order that turns out
  final, as before. With 50,000 finished orders it took 190 to 224 ms over two runs, against DE7's 180 to 188 ms (the same run's
  read without the index was slower than DE7's too: 458 ms against 415 to 438 ms).
- **Checked:** 1,000 seeds of random events (40 in the suite) in both amend models, the state compared after every event and the
  whole journal per rig; 100 seeds driven through the demo broker, restarted and reconciled; and one order life each on the
  scripted TWS and the Alpaca fake (`restart_equivalence.hpp`). Each rule taken out makes a test fail.
- **A test changed with O5:** an error's Rejected, the broker's, then a fill replayed as partially filled; it is Rejected now, as
  the running app already said.
- **Fixed after the two reviews** (trading safety and code, 2026-12-24):
  - **Whether the fills cover an order is measured against the most it can be for at the broker**
    (`TrackedOrder::largest_quantity`: its quantity, or a larger one while an amend isn't confirmed), as the replay already did.
    Before, fills that covered only the smaller quantity made a working order Filled for good: it couldn't be cancelled from the
    app, and its shares counted as free to close. It needed an amend with no answer, or a restart in the middle of one. Older than
    DE9. After a restart the floor also takes the quantity the broker last reported, for an order raised in TWS.
  - **An execution that a correction replaced counts no more** (`TrackedOrder::corrected`, restored from the journal). The IB module
    forgets corrections with each connection, and a late commission publishes the original again: counting both could make the
    order Filled for good. Older than DE9; whether TWS sends the original before its correction isn't known.
  - **Flatten also refuses while the broker reported more filled than the app has executions for**
    (`TrackedOrder::fills_missing`), after a restart too. With `status_ahead` alone (new in DE9) it would have cancelled both exits
    and closed only the part it knew.
  - **"Resolved" comes back only when nothing followed it:** a later state that isn't Unknown ends it in the replay, as in the app.
  - The tests' restart now starts with an empty hub, as a new process does.
- **Then the rest of the reviews' findings** (asked for by the owner, 2026-12-24), all older than DE9:
  - **A finished order keeps its quantity and prices over a restart:** what the broker last described while it worked, else what
    was placed. Before, it showed the last amend sent, also a refused one (a filled 10 as 10 of 12). An amend that only the fill
    confirms (Filled at exactly its quantity) is shown as made, live too.
  - **A status's fill whose execution hasn't come is held back from the shares free to close** (and counted in the cover sums)
    while the order still works, as it was for an ended one.
  - **A lookup that finds no order isn't the broker rejecting it.** This narrows O5's "any source but error": the Rejected of a
    replacement Alpaca didn't have yet gives way to Alpaca's later reports, as an error's does.
  - A report after a final state no longer changes the message a restart shows.
- **Left as it is:** an order that its fills keep alive after an error's Rejected (O6), and that the broker then doesn't list, stays
  PartiallyFilled until the next start, when it is Unknown and can be marked resolved. It holds shares back meanwhile, the safe
  side, and needs an error on an order the broker filled without ever acknowledging it.
