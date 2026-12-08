# 0007 — Learn what the EODHD plan allows; lock out the rest

**Status:** superseded by 0009 (Phase 1, 7 Dec 2026). EODHD, its plan probe, `PlanTopic` and every
plan lock-out were removed. Kept for history only.

## Decision

- SWA learns, per API key and without spending API calls, whether the plan includes real-time
  WebSocket streaming, intraday prices, delayed quotes and end-of-day prices (`app::PlanMonitor`),
  keeps it in `user.db` under a hash of the key, applies it and publishes it on `hub::PlanTopic`.
- Real-time streaming is decided by a test connection at every start
  (`eodhd::probe_websocket`). EODHD answers `{"status_code":200,"message":"Authorized"}` for an
  allowed key and, as observed with a key that may not stream, `{"status":403,"message":"Server
  error"}` (a different field name). A live stream that refuses the key stops reconnecting.
- Until streaming is confirmed, quotes are polled (delayed). That always works, whereas streams
  that never deliver would leave symbols without prices.
- The UI locks out what the plan lacks (intraday intervals, extended hours, intraday-only
  indicators, stream and polling settings, Live toggles) with an explanation, and the status bar
  shows the plan's features.
- An authorised stream is not proof that every symbol streams (the owner's key reports plan
  "test" and is authorised, like EODHD's demo key, which streams only a few tickers). A streamed
  symbol silent for 3 minutes of open market falls back to delayed polling for the session; one
  that delivered once stays streamed.

## Choices made where the request left room

| Topic | Chosen | Reason |
|---|---|---|
| Sources of truth | The stream test for streaming; the account's feed list for intraday when it lists feeds; otherwise the first answer or refusal of each endpoint | Plan names are never hard-coded (design §5.1); EODHD's feed names are not documented, so they are only trusted for intraday |
| Refusals needed to decide | One for a US symbol, or two for any symbol | A 403 can concern one market; US is in every plan with the feature. The earlier rule (three refusals) cost 15 of the Free plan's 20 daily calls for intraday |
| Inconclusive stream test (network) | Stays unknown (polling); retried after 5 minutes | Never locks out a feature on a network fault |
| Intraday windows | Switch to daily bars, with a note; restored or linked windows too | A chart that can never load is worse than a daily chart |
| `--check-plan` | Holds every queued request; only `/user` (free) and the stream test go out | The check must cost nothing on a 20-call plan |
| Not handled | The Free plan's one-year end-of-day depth and 20-requests-a-minute rate | Neither can be read from the account; noted for a follow-up |
