# Performance and DRY review: Chart and Analysis tabs in the watchlist

2026-12-31, by the plan's author, of [the plan](watchlist-analysis-plan.md) against the code at `7986efc`. The owner's rule: **the
Analysis tab must not slow down the trading flow.** Every point below is already in the plan. Its phases are named in brackets.
**Since then, finding 1 was fixed: WP1, merged as #137.** "Today" below means before that fix.

**Result:** the plan as first written would have broken the rule. With it, each live trade of the selected symbol would have
cost the GUI thread more than 500 µs, against about 16 µs with a chart. Nearly all of that is a fault in today's code, and a small
change removes it. With that change and the points below, the tab costs about 8 µs per trade.

## Measurements

One PC (the owner's), Release, MSVC, with synthetic bars and a throwaway program that is not in the repository. The app was running
at the time, so expect some noise: the ranges are over three runs each, before and after. "The plan now" was measured once.

**GUI-thread time per live trade of the symbol shown,** from the live bar's publish to the end of `HistoryService::on_live_bar`,
400 minutes into an extended session. Median of seven rounds of 2,000 trades. Painting isn't in it.

| Series open | Today | With WP1's change |
|---|---|---|
| None | 0.8 µs | 0.8 to 1.4 µs |
| A 5m chart, regular hours (3,048 bars) | 15 to 17 µs | 2.4 to 2.7 µs |
| The first plan: 5m and 1m extended, and 1D | 510 to 670 µs | 11 to 13 µs |
| The plan now: 5m and 1m extended, 1D closed after loading | not measured | 7.9 µs |
| The first plan at 900 minutes, late in the evening | 530 to 590 µs | 32 to 33 µs |
| The plan now at 900 minutes | not measured | 9.5 µs |

500 µs a trade means that 200 trades a second, a busy moment in SPY, would take a tenth of the GUI thread, and 1,000 half of it.
That thread also sends orders and shows fills.

**On a worker, or holding the market store's lock:**

| Step | Time |
|---|---|
| Build 5m extended, 60 days, from stored 1-minute bars | 26 to 31 ms |
| Build 1m extended, 30 days | 16 to 20 ms |
| Build 1D, 10 years | 4 to 8 ms |
| Cut to the session, derive 2m, 15m, 1H and 4H, and run eleven averages | 4 to 5 ms |
| A lookup on the GUI thread during a 5m build | median 0.1 ms, longest 10 to 15 ms |
| The same while a month of 1-minute bars is written for the first time | median 2.7 ms, longest 30 ms |

## Performance findings

### 1. Every trade copies the whole history (WP1). Must be fixed first

`src/history/history.cpp:1352`, in `on_live_bar`:

```cpp
auto s = std::make_shared<BarSeries>(*e.snap);
while (!s->bars.isEmpty() && is_placeholder(s->bars.back()) && ...
```

`s->bars` shares its memory with the snapshot before it. `back()` on a non-`const` `QVector` makes a private copy first, even to
read. So every trade copies every open series of that symbol: 0.3 MB for a 5m chart, 1.9 MB for 1m extended. Large blocks also go
back to Windows each time, which is why the 1m series costs far more than its size suggests.

Reading through `std::as_const` avoids it. I tried that change, measured it and took it out again. **It slows today's charts
too, above all 1m charts with extended hours, so it is worth its own fix now, whatever happens to this plan.**

### 2. The daily series gets slower through the day (the data section)

For the daily bar, `on_live_bar` adds up all of the day's minutes again on every trade: 24 µs a trade in the evening for one series.
The tab needs only finished daily bars, so it closes the 1D series once loaded.

### 3. A calculation a second was far too often (E12)

Everything but the price comes from closed bars. One run a minute is enough, 60 times fewer. `series_live` is sent for every trade
and isn't thinned out, so its slot may only set a flag.

### 4. A chart opened to trade from could wait minutes for its bars, on IB (E13, WP2)

`IbPacer` allows 60 history requests in 10 minutes, for everything together, in order of arrival. A new symbol costs the tab three,
and `HistoryService::open` gives every load the same priority. Twenty new symbols would use them all, and the next chart would wait
for up to 10 minutes. The other review expects the queue to handle this cleanly. It does avoid pacing errors, but not the wait.
So the tab gets a lower priority and may use 40 of the 60.

Starting IB's stream of finished minutes counts too (`ib_live.cpp`, the same pacer), for each symbol visited. The tab waits 5
seconds before asking for it.

### 5. Closed series are never let go (WP2)

`HistoryService::entries_` has no eviction. Its closed series cost little time (3.6 µs a trade grew to 5.3 after 200 symbols), but
about 3 MB a symbol with the tab's three series, so roughly 600 MB after a 200-row list. The plan keeps the last 24.

### 6. The trade history would be rebuilt with every fill (E14)

While anybody holds its lease, `TradeHistoryService` rebuilds after fills: 7 to 11 ms on the GUI thread below 5,000 rows (0021, DE8).
A chart's Trades layer already does this. With that layer off, the tab would add it, during a burst of fills above all. The tab
now takes the lease to read and gives it back, 2 seconds after the last fill.

### 7. Listeners run inside the order's own call (WA4)

`OrderService::changed` sends `order_changed` and `orders_changed` directly, so a slot's work delays the order. The tab's slots only
start a timer, as `ChartWindow`'s and the Orders panel's do. WA4 tests it.

### Checked, and no problem

- **Orders and history don't share a lock.** The order journal is in the user database, with its own mutex and writer. The tab's
  loads use the market database.
- **Orders and history don't share a queue.** Alpaca's order lane has its own transport and rate. IB orders have their own message
  queue.
- **What can wait for the market store's lock** is a lookup there: the underlying of an outside option fill, or an instrument by its
  id. The longest wait seen is 30 ms, on a symbol's first load. Any chart causes the same.
- **Data lines:** one demand, the Chart tab's. `BrokerPortfolioService::hold_live` isn't used.

## DRY findings

| # | The first plan would have | Now | Phase |
|---|---|---|---|
| 1 | Written the demand, "muted", feed state, badges and quote hold a second time, because `ChartFeed` needs a `ChartView` | `SymbolFeed` moves out of `ChartFeed`, and both use it | WA2 |
| 2 | Written the heading and its "why it is empty" texts a second time | `SymbolHeader` moves out of `WatchlistChart` | WA2 |
| 3 | Added a third account rule beside `trades_account()` and `orders_account()` | One function for the account list and the default. `orders_account()` stays separate: it answers which account may trade | WA4 |
| 4 | Worked out VWAP from 1-minute bars, though the 5-minute bars carry the same sums (0023) | Uses `BarRec::vw` and `vvar`. VWAP is then there before the 1m series loads | WA1 |
| 5 | Left open how options are matched to a stock | The shared rule, `underlying_of_root` | WA4 |
| 6 | Written EMA, SMA and true range again | It still does. `trading::ta` works only inside a study's runtime. They are a few lines each, and tests hold them to the built-in indicators | WA1 |

**Seen, but not part of this work:** `ui::paper_badge` exists, yet `chart_window.cpp` (twice), `chart_bracket.cpp` and
`chart_working.cpp` each spell out "LIVE", "PAPER" and "?" themselves. The tab calls `paper_badge`. The others can follow in a later
clean-up.

**Tests:** `HistRig` in `test_history.cpp` is what WP2 and WA1 need too. It moves to `test_support.hpp` with WP2.

## What this review couldn't check

- Nothing of the tab exists yet, so its own drawing time and the end-to-end order times are limits to be tested in WA3 to WA5, not
  results.
- IB's pacing was read in the code, not tried against a Gateway. The owner's check in WA5 covers it.
