# Status

Where each phase of the IB and Alpaca rebuild stands, what is still open, and which checks belong to the owner.

- **Scope** of each phase: [`ib-alpaca-trading-plan.md`](ib-alpaca-trading-plan.md). The plan says what a phase must do.
- **Decisions** and deviations: [`decisions/`](decisions/) (0009 records the phase outcomes "as built").
- **State** of each phase: this file. Update the row in the same change that changes the state.

"Built" means the code is merged and tested against the demo broker or the scripted fake server. It does not mean
checked against a live broker, unless the row says so.

## Phases

| Phase | Scope | State | Merged | Still to do |
|---|---|---|---|---|
| 1 | Remove EODHD, the gap filler, FX and non-US code; new schema; US-only demo | Done | #3, 2026-12-07 | none recorded |
| 2 | Alpaca stock data (history, live, symbols, calendar) | Done | #5, 2026-12-08 | none recorded |
| 3 | Options: instruments, chain service, Option Chain window (demo and Alpaca) | Built | #11, 2026-12-08 | Alpaca exit criteria with real keys on Windows, Linux and macOS (owner) |
| 4 | Clean-room IB client (`src/ib/`) | Built; Step 0 passed on Windows; the macOS handshake passed on a MacBook Pro (M1 Pro), 2026-12-12 | #15, 2026-12-09 | On the Mac mini (the owner's machine for the exit criteria): the handshake, and `--ib` against paper TWS or Gateway logging the server version and accounts. Then the Mac mini row of the version matrix in 0009. TWS itself was not tested: the owner uses IBKR Desktop |
| 5 | IB stock data (history, live, symbols, calendar) | Built against the fake server | #19, 2026-12-10 | Measurements (plan item 7) and exit criteria on paper TWS or Gateway, Windows and the Mac mini (owner) |
| 6 | IB option chain | Built against the fake server | #26, 2026-12-10 | Exit criteria on TWS paper, Windows and the Mac mini (owner) |
| 7 | Broker portfolio (IB) | Built against the fake server | #29, 2026-12-10 | The message check and the exit criteria on TWS paper, Windows and the Mac mini (owner). The read-only check is `SWA_IB_LIVE_PORT=7497 … "a real paper TWS reports the portfolio messages"` |
| 8 | Single-leg trading (limit and market) | Built against the demo broker and the fake server | #31, 2026-12-11 | Paper exit criteria on TWS, Windows and the Mac mini (owner). Live enablement (plan item 9) is a separate step that needs the owner's sign-off |
| 9 | IB-versus-Alpaca comparison | Not started | — | The thresholds for dropping Alpaca must be agreed before this phase collects results (plan) |

PR numbers are for `msywensky/share-watching-app`. Dates are the merge dates on `main`.

## Open decisions

- **Linux data and the Alpaca question.** Linux may use Alpaca data alone, or reach TWS or Gateway over a protected
  connection. This decides whether Alpaca orders and account become a phase. Plan, "Open decision for the owner".
- **Dropping Alpaca.** The thresholds (data coverage, quote age at the usual and widest chain, reconnect recovery, and how
  Linux gets data without Alpaca) are agreed before Phase 9. Plan, Phase 9.
- **Live trading.** Off until the owner signs off. The app reads `live_signed_off` from `trading.ini` in the data folder
  and never writes it. Plan, Phase 8 item 9.

## Last checked

Checked against `main` at `7c90276` (2026-12-12). The phase rows come from the merged history and the plan. The
"still to do" items are as the plan recorded them on 2026-12-11, except where a row says otherwise.

- **2026-12-12, Phase 4, macOS:** `swa_tests "a real paper TWS accepts the single-version handshake"` (read-only, places no
  order) passed against IB Gateway 10.50 on port 4002, on a MacBook Pro (M1 Pro) running macOS 26.6.2. The server version
  matched the expected 178 and the accounts were paper (`DU`). The app's own log from the session last night
  (`build/bin/logs/swa.log`) has no IB connection: that session ran without `--ib` and with no broker accounts. The
  app-level `--ib` check on the Mac mini is still to run.
