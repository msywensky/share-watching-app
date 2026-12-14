# 0015: The trade history and performance page

Status: accepted (owner's decisions of 2026-12-13). The plan, its phases H0 to H8 and the test vectors are in
[`docs/trade-history-plan.md`](../trade-history-plan.md). The owner's mockup is
[`docs/mockups/trade-history.png`](../mockups/trade-history.png).

## Context

The app records every fill it sees in the order journal (`order_event` rows with `source = 'execution'`, commissions as
`source = 'commission'` rows with the same exec id). Nothing turns those fills into closed trades, daily P&L, win rates or
the charts in the owner's mockup. This page does that, read-only: it changes nothing in the order path.

The mockup sets the **layout**: the filter bar, the five KPI cards, the Monday-to-Friday calendar with weekly totals, the
day's trades, and three charts. It does **not** set the colours (the app's palette and themes apply), and its figures are
illustrative: several of them don't reconcile (132 W / 61 L is 68.4%, not 88.4%; the four trades listed for 15 October sum
to +$3,672, not +$3,680). Tests use hand-computed vectors, never the mockup's numbers.

## Decisions (owner, 2026-12-13)

- **D1, stocks and options.** Both are included. The filter bar has Options / Stocks / All, defaulting to All. The Calls vs
  Puts and Options volume cards count options only.
- **D2, one account at a time.** There is no "All accounts" view. The account box lists each account with its PAPER or LIVE
  badge, and every figure is that one account's. It starts on the account chosen last, else the first live account, else
  the first paper account. Demo accounts are listed only in `--demo`. (Paper, live and demo fills share `user2.db`.)
- **D3, expired options.** An option with no closing fill after its expiry date's regular session closes is closed at 0 on
  the expiry date (hold ends at 16:00 New York) and marked "Expired (estimated)". If the history cache shows the underlying
  closed in the money that day, it is also marked "Check: may have been exercised or assigned". No broker adapter publishes
  expirations, exercises or assignments.
- **D4, the day a trade lands on.** Its close date, for the whole trade, so a calendar cell equals the sum of the trades
  listed under it.
- **D5, fills the journal never saw.** The page shows what the journal holds and says so (empty state, tooltip), and shows
  a warning when the journal's open positions differ from the broker's complete position list. Backfill is a later plan.
- **D6, fees a broker doesn't report (Alpaca).** Estimated from rates the owner sets in Settings → Trading, per contract
  and per share, for each broker that doesn't report commissions. Stored as the `Setting` keys
  `trade_history_fee_per_contract.<broker>` and `trade_history_fee_per_share.<broker>`; used only by the trade history,
  never by orders. An estimated fee shows with "≈". With no rate set, fees show "—", are marked "fees not reported", and
  Net = Gross. A missing IB commission shows "pending" until it arrives.
- **D7, where the page lives.** A full-window view switch, not a dock: "Charts" and "Trade history" in the Workspace
  toolbar and the View menu, Ctrl+1 and Ctrl+2. The main window's central widget becomes a `QStackedWidget` holding the dock
  workspace and the page. **Charts keep streaming** while the Trade history view is shown: a chart's live demand follows
  "visible in its workspace" (`isVisibleTo` the dock manager) instead of `isVisible()`, so a chart in a front tab keeps its
  demand and a chart in a background tab still releases it. The Watchlist, Option chain and Portfolio panels pause as they
  do in a background tab. The app always starts on Charts. No pop-out window.
- **D8, the per-day denominator.** Avg day and Med day are over the days with at least one closed trade.
- **D9, hold time.** From the first opening fill to the fill that brings the position back to zero.
- **Year buttons.** YTD and the two years before it, computed from today's New York date: YTD, 2025, 2024 in 2026; YTD,
  2026, 2025 in 2027. A year with no trades shows the empty state. In 2028, decide whether older years need buttons. (The
  owner began trading with both brokers in 2026.)

## Definitions

The full tables are in the plan ("Definitions"); these are the rules the tests hold to.

- **Fill:** an execution row that no other execution corrects, with its commission (reported, or estimated per D6). Rows
  with the same broker, account, order, cumulative quantity, quantity and price are one fill (Alpaca's stream and its FILL
  activities may name one fill with two ids).
- **Trade:** per (broker, account, symbol), the fills from the position leaving zero to its return to zero. A fill through
  zero splits, and its commission splits by quantity. Long if it opens with a buy, short if with a sell. With a trade
  defined this way its P&L doesn't depend on the lot method; FIFO lots are kept only for an open trade's realised part.
- **Gross** = (Exit − Entry) × Qty × multiplier (negated for a short); **Net** = Gross − Fees. Win > +0.005, loss
  < −0.005, otherwise a scratch, which is left out of the win rate.
- **Dates** are New York trading dates (`MarketCalendar::trading_date`). **0DTE**: the opening fill's date equals the
  expiry.
- **Calendar:** columns Monday to Friday plus a weekly total of that row's in-month days; 4 or 5 rows a month.

## Design decisions

- **Read path.** `OrderJournal::read_fills(after_id, limit)` in `swa_trading` reads execution and commission rows above an
  event-id watermark, in chunks, with the broker, paper flag and multiplier from the order's first `place` op (or the
  broker from an outside order's `ext:<broker>:<id>` ref). It follows the store rule: `flush()`, then the store lock. Chunks
  stay short because `record_op` waits on the store writer before an order is sent. No migration; `user_version` stays 3.
  Not `OrderService::executions_of`: it holds the current year only, misses outside orders' earlier executions, and
  `show_earlier()` would change what the order service and the Orders panel hold.
- **A new module, `swa_trades` (L6, `DEPS swa_trading`),** holds the pure trade engine and `TradeHistoryService`. Only the
  SQL read goes into `swa_trading`, so the order path's review surface stays small and link dependencies keep the order
  path from ever reading the page's results.
- **Live updates** come from `OrderService::executions_changed` (already coalesced per event-loop turn), read only new rows,
  and wait while the page is hidden. The page loads on first show, not at start-up.
- **No Qt Charts.** It is GPL-3 or commercial, not LGPL, which the dependency rule doesn't allow. The charts are `QPainter`
  widgets; the equity curve uses straight segments, not a spline.
- **Colours** come from the app's palette (dark and light) and its up and down colours (`chart::Theme`), not the mockup's
  hex values.
- **The demo** gets a synthetic fill source (`--demo --demo-trade-history`) for screenshots; it never writes to `user2.db`.

## To be measured (recorded here as each phase measures it)

- H1: `EXPLAIN QUERY PLAN` of the fill read (no new index is expected).
- H3: the longest chunk under the store lock, and the rebuild time for 50,000 fills; whether the rebuild moves to a worker
  (about 30 ms threshold).
