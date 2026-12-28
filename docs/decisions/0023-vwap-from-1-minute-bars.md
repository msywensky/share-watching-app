# 0023: VWAP from 1-minute bars on every intraday chart

Status: **accepted (owner, 2026-12-28).**

## Context

The owner's VWAP did not match two brokers' own. The VWAP script summed HLC3 × volume over the *chart's* bars, so its value
depended on the interval: on a 30-minute chart one HLC3 stood for half an hour of trading, and the value could be far
off early in the day, when few bars are in. A 1-minute chart came close to the value from every trade.

Longer bars had a second fault with pre-market shown. A bar belongs to the session its open time is in, so the
09:00 to 10:00 bar was no part of a VWAP from 09:30, and the first half hour of trading was left out.

## Decision

- **A chart bar carries the prices of its minutes.** While `aggregate_intraday` and the live merge
  (`HistoryService::on_live_bar`) build a bar, they keep the volume-weighted mean of the source bars' HLC3 (`BarRec::vw`) and
  its variance (`vvar`, for the standard-deviation bands). They count the same minutes as the bar's volume. Nothing
  is stored: they are rebuilt with the bars.
- **A bar only partly in the regular session** carries the same for that part (`reg_v`, `reg_vw`, `reg_vvar`).
- **Scripts get them in the bar** (`data::Bar::vwap`, `vwap_variance`, `regular_*`). The plugin interface's
  `vwap` field was there, unused. The others take the space the version 1 bar payload had left, so the event's size
  does not change; a module accepts a host with the shorter bar (`NTF_BAR_V1_MIN_SIZE`).
- **The VWAP script uses them when its source is HLC3** (the default), for every anchor and for the bands. VWAP and its
  bands at a given time are then the same on every intraday chart as on the 1-minute one.

## Limits

- **Another source** (Close, OHLC4, ...) is still the chart bar's own: the bar carries only HLC3's average.
- **Coarser history.** Where the provider or the range has no 1-minute bars (1-hour and longer charts over more than 400 days
  use hourly bars), the prices are those of the bars there are, and a bar over the regular open can't be split.
- **Not every trade.** HLC3 of a minute stands for that minute's trades, and the volume is the provider's. IB's
  historical volume leaves some trades out, so a small difference from another vendor's VWAP remains.
- **Heikin Ashi** charts show the VWAP of the traded prices, not of the smoothed candles. Renko bricks and Kagi
  segments have no minutes: their VWAP is still of the bricks.
- **Daily and longer charts** are unchanged (VWAP is hidden there by default).
- **The minute the history ends in**: the rest of its volume, and so of its prices, comes with the next history refresh, as
  for the bar's volume.
