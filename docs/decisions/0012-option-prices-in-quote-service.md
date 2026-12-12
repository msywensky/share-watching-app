# 0012: An option's price comes from QuoteService

Status: accepted (follow-up to RUNTIME_MODEL.md D4).

## Context

A stock's price has one owner: `history::QuoteService` keeps a `hub::QuoteSnapshot` per held instrument and publishes it
on `SnapshotTopic`. The order checks, the portfolio's marks and the order ticket read that snapshot.

An option had no snapshot. Its order checks read `OptionTickTopic` directly, the portfolio merged its ticks into a
`MarkInputs` copy on the feed, and the ticket subscribed to the tick. So an option's price had two readers with two
merge rules, and each could apply the freshness and delayed rules differently. Greeks and model fields (implied
volatility, delta, gamma, theta, vega, open interest, model price, underlying price) live only on `OptionTick`.

Alpaca streams no Greeks and computes its own locally (`src/alpaca/alpaca_options.cpp`, origin `LocalModel`). IB sends
them with the bid and ask on one market-data line (`TickOptionComputation`), so moving them would save no messages.

## Decision

- `QuoteService` holds an option the same way it holds a stock (`hold()`, refcounted). For an option it subscribes to
  `OptionTickTopic{id}` instead of the stock topics, and maps the tick's bid, ask, last, volume and previous close into
  the `QuoteSnapshot`. The snapshot's origin is `Stream` only when both quote sides stream. Stale generations are dropped, and a
  snapshot quote never overwrites a newer stream quote, as for stocks. The subscription is not throttled: the order
  checks read the snapshot, and only held options are subscribed.
- The order checks (`OrderService::quote`), the portfolio's marks (`inputs_of`) and the order ticket read `SnapshotTopic`
  for every instrument. The option branches are removed.
- The consumers hold the instrument: the order ticket while it shows an option, and a portfolio feed for each
  position, stock or option. The portfolio's demand for an option asks for quotes and trades, as before.
- Greeks, implied volatility, open interest and model fields stay on `OptionTick`. The option chain's rows keep
  subscribing `OptionTickTopic`, and nothing copies them into `QuoteSnapshot`.

## Consequences

- An option with no holder has no snapshot, so an order check refuses it with "no quote", the same as a stock. The
  order ticket and the portfolio hold their instrument, so a live option order is checked against the same rules as a
  stock.
- An option's snapshot has no open, high, low, session open time or bid and ask sizes. Those fields stay empty for
  options, as they do for a stock whose session has not started.
- The demand kind for an option's ticket and portfolio feed is now `snapshot` (it was `optiontick`). The demand is still
  per instrument, so the live coordinator sees the same demand.
- The chain's rows and Greeks are unchanged. A future position-Greeks view would read `OptionTickTopic` or a separate
  option-only block, not `QuoteSnapshot`.

## Alternatives considered

- Keep options on `OptionTick` and let the order checks read it: two readers with two rules, as before.
- Put the Greeks in `QuoteSnapshot`: adds fields that only IB fills, and copies them into every stock snapshot.
