# 0008 — Show where data is missing; never let a hole pass for data

**Status:** partly superseded by 0009 (Phase 1, 7 Dec 2026).

- **Superseded:** the publication-lag handling ("not yet published" slots, `kBarPending`), the
  `no_trade` table and quiet-slot rows, closing-auction labels, the per-exchange calendars fetched
  from EODHD (`v2/exchange-details`), lunch breaks and the forex and crypto hours. Calendars are now
  the built-in NYSE rules for `US` and `USOPT`, overridden by observed hours from a provider
  (`calendar_day`). Without publication lag, every past slot inside final (or unavailable) coverage
  is a bar or missing; a range the provider answered as empty is compressed like a closure, and a
  short run of empty 1-minute slots is a quiet market.
- **Still in force:** every slot of trading time keeps its place, holes are drawn as bands,
  bars built from part of their data are flagged incomplete, out-of-hours bars are counted in a
  notice, and indicators see missing bars.

## Context

The time axis is a logical index: closures (nights, weekends, holidays) take no space. That hid
holes in the data, which looked like price jumps. Measurements made against EODHD on 28 Nov 2026
(synthetic tests reproduce each case):

- **Publication lag.** EODHD finalises intraday history 2–3 hours after the close. On Saturday at
  22:00 UTC, BTC-USD.CC's 1-minute history ended Friday 23:59 and its 5-minute history Saturday
  03:30, although the market had been open all day.
- **Holes while open.** EURUSD and BTC-USD 5-minute and hourly data have gaps during open market
  (e.g. Monday ending 22:25). AAPL's after-hours 1-minute data stopped an hour early on one Friday.
- **Quiet slots.** For a slot without trades, EODHD's 5-minute and hourly data send an explicit empty
  row (all prices null). SIP.BR: 387 of 520 slots in a week. 1-minute data sends no empty rows.
- **Out-of-hours bars.** EURUSD 1-minute data has 1,440 bars on a Saturday; closing auctions are
  stamped after the close (LSE 16:30, Euronext Brussels 17:35).
- **Extended hours.** US 1-minute data covers 04:00–20:00 New York; 5-minute and hourly data cover
  only the regular session.
- **Trading hours.** `v2/exchange-details` (US, LSE, among others) gives pre-market, after-hours,
  lunch breaks, this year's holidays and early closes. `exchange-details` (v1, every exchange) gives
  regular hours and holidays back to 2016 (with `from`/`to`). EODHD reports forex as open seven
  days a week.
- The NTF spec requires gaps to be preserved, never filled implicitly (§5.1, §10.4), and indicators
  to apply named missing-data policies (§9.3).

## Decision

- **One trading calendar per exchange**, fetched from EODHD on first use and every 30 days
  (`app::ExchangeDetailsLoader`, `eodhd::EodhdClient::exchange_calendar`): v2 where it exists,
  merged with v1's holiday history. `SessionSpec` gains holidays and early closes. Forex
  (Sunday 22:00–Friday 22:00 UTC) and crypto (always) are built in. Indices, money market and
  commodities have unknown hours: nothing is claimed for them.
- **Bars are classified** against the calendar: regular, extended (pre-/after-hours, shaded in
  extended-hours charts), closing auction (up to 10 minutes after the close; joins the session's
  last bar when aggregated), or outside trading hours (hidden and counted in the chart notice). Data
  on a listed holiday or after a listed early close is kept: data outweighs the calendar.
- **Every slot of trading time keeps its place.** A slot with no bar becomes a placeholder without
  prices: *missing* (EODHD's data there is final) or *not yet published* (it is not). A slot with
  EODHD's empty row is a quiet market and is compressed like a closure. 1-minute data has no empty
  rows, so runs under 15 trading minutes are treated as quiet. Placeholders are drawn as hatched
  bands (grey: missing; amber: not yet published) with the duration, and the crosshair header says
  why. EODHD's empty rows are stored (`no_trade` table); 5-minute and hourly data stored earlier is
  fetched once more to learn them.
- **Bars built from part of their data** (aggregated from 5-minute or hourly bars with a missing
  slot) are flagged incomplete and drawn hatched.
- **Indicators see the holes** (option A): the NTF bar gains `missing` (and the plugin interface
  the `NTF_BAR_MISSING` flag, a spare bit, so the struct is unchanged). Every price source is missing
  on such a bar, so StrictWindow indicators have no value while their window holds one and recursive
  ones pause (PauseAndEmitMissing). Built-ins that read raw bars skip missing bars. The legend of an
  indicator whose values in view could depend on missing or incomplete data says
  "⚠ incomplete data (N bars without full data)".
- Script builds are keyed by the SDK's headers and libraries as well as the script source, so a
  framework change like this rebuilds compiled scripts.

## Alternatives considered

- *Option B*: indicators keep running across holes and the chart fades their lines for a look-back.
  Rejected by the owner: values would still be computed across missing data.
- *Placeholders for quiet slots too*: would make StrictWindow indicators on thinly traded shares
  missing most of the time and invent nothing useful; quiet markets are compressed instead, as in
  mainstream charting apps.
- *`exchange_calendars` (Apache-2.0) for hours*: comprehensive, but a Python library and it treats
  extended hours as closed; EODHD's own details match the data source.

## Limitations

- Historical early closes are incomplete in EODHD's data. A past early-close day missing from the
  list shows the time after the close as missing.
- 1-minute holes under 15 minutes are not marked (they cannot be told from a quiet market).
