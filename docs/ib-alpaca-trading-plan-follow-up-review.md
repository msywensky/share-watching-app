# Follow-up review: IB + Alpaca trading plan

Reviewed the current [plan](ib-alpaca-trading-plan.md) against the [previous review](plan-review-ib-alpaca-trading.md), [proposed ADR 0009](decisions/0009-ib-and-alpaca-replace-eodhd.md), and the relevant store and hub code. Line references below refer to the reviewed revision. No broker sessions were exercised.

**Verdict:** Keep Alpaca-first and the paper-first trading rollout. The existing provider boundaries and synthetic fixtures are good foundations. Before freezing the Phase 1 interfaces and schema, resolve resource accounting, cache identity, and threading. Before enabling live trading, require crash recovery and enforce safety checks again at dispatch for both new orders and amendments.

## P0 — Block live trading

### 1. Make uncertain submissions recoverable across restarts

**Plan:** `ib-alpaca-trading-plan.md:288–292,712–728,760`. Never automatically resending is right, but open-order snapshots cannot distinguish “never reached IB” from “accepted and already filled, cancelled, or rejected.” A mutable row with a unique `order_ref` also does not define the promised transition history or protect the crash window before the first write.

**Change:** Commit the intent and a unique operation ID before queuing a place or amend; fail closed if that commit fails. Keep an append-only operation/event journal plus a current-state view. Scope broker identities to the connection profile/account and retain IB client ID, order ID and permanent ID when known; initialize the ID floor above IDs observed where IB requires it (including Master-client mode). Reconcile open orders, completed orders where supported, and executions; define the retention limits of each source. Missing evidence stays Unknown and visible across restarts, not Cancelled or safe to resubmit. Keep previews separate from working orders. Merge execution and order-status events idempotently, without losing partial fills when notifications arrive late or twice.

**Gate:** Kill the process after the intent commit, after socket write, and after a fill but before its local commit. Restart in each case; verify no duplicate transmit, no lost known fill and no silent disappearance of unresolved orders.

### 2. Treat confirmation and validation as dispatch requirements, not UI state

**Plan:** `ib-alpaca-trading-plan.md:717–750`. Revalidation is specified for `place()` only. A queued submit or amend can outlive the quote, connection, or account state it was confirmed against. A delayed quote delivered just now is not fresh. The close exemption can open a reverse position if another close is already outstanding or the position changes between confirmation and execution.

**Change:** Bind confirmation and acknowledgements to the exact payload, IB connection generation, account and paper/live classification; expire them and revalidate immediately before dispatch. Do not replay order mutations on reconnect or retry them through the market-data scheduler. For live market orders require a fresh, finite, positive executable-side quote from a real-time feed; reject missing or crossed quotes rather than using last/mid, and label notional as an estimate, not a fill-price bound. Covered closes must account for working, pending and unresolved closing orders and fresh, reconciled positions. Since external activity can still race the check and the plan does not specify a broker-enforced reduce-only guarantee, keep the above-limit exemption disabled for live in v1. Scope bulk cancel to app-owned, cancellable orders in the selected account; don't use a broker-wide cancel operation. Document supported paper/live classifications and refuse unrecognized account types.

**Gate:** Prove no new order or amend is sent after switching accounts/sessions, losing real-time quotes, or exceeding limits while queued. Test concurrent closes, a partial fill during amend, and cancellation with both app-owned and external orders present. Require explicit owner sign-off after paper acceptance before exposing live enablement.

## P1 — Resolve before the relevant phase is built

### 3. Model subscription pools and measure achievable refresh age

**Plan:** `ib-alpaca-trading-plan.md:97–106,194,351–355,502,612–616,657`. Per-kind `capacity()` cannot express a shared IB stock/option pool plus any smaller tick-by-tick or historical-update pools. Two independent per-kind grants can each allocate the full IB limit. The 5-second rotation is also not achievable when many overflow contracts compete for a small snapshot reserve: batching at the interface does not turn IB's per-contract requests into one broker call. Unconditional priming can steal lines from streams it is meant to help.

**Change:** Define provider-declared shared resource pools and costs per demand/channel, including snapshots where they consume lines. Specify priorities so pinned chain rows cannot starve charts or an open ticket. Make rotation budget-aware and fair, prime only missing fields, and show actual per-field age and stale state rather than promising a universal interval. Return per-symbol completion/failure and enforce deadlines; on reconnect distinguish desired, acknowledged and suspended subscriptions. Model IB delayed fallback at the adapter/session level and verify its effect on existing subscriptions before describing it as per-instrument.

**Gate:** Simulate 100 shared lines, mixed stocks/options, a 400-contract expiry, slow/missing snapshot completions and a reconnect. Check combined budget, no starvation, truthful quote ages and no repeated full-demand churn.

### 4. Separate series identity from display settings and define bar authority

**Plan:** `ib-alpaca-trading-plan.md:154–156,257–276,338–341,432,594–610,658,828`. A `SeriesKey` price-source field alone won't separate TRADES and MIDPOINT: the existing bar and coverage keys are based on instrument and interval (`src/store/stores.cpp:34–38`), and coverage is listed as unchanged. Feed changes within one history provider can mix IEX and SIP; mixed live/history vendors can persist incompatible bars into the active history cache. A healthy transport also doesn't establish continuous coverage for an individual series.

**Change:** Define a stored series namespace shared by bars, coverage, negative cache and availability bounds: provider/feed, price basis, session scope and adjustment semantics as applicable. Write streamed bars to a history namespace only when semantics match; otherwise use a live overlay. Reconcile on per-series gaps and correction events, with authoritative replacements and no inferred coverage for outages. For IB `keepUpToDate`, leave `endDateTime` empty (a documented exception to the “always UTC” rule), handle `historicalDataUpdate` and bust/restart events, and specify how rollover finalizes the prior bar without letting a late provisional update overwrite it. Use a typed unavailable/empty distinction, not any error as empty coverage.

**Gate:** Exercise TRADES/MIDPOINT toggles, SIP/IEX changes, Alpaca live + IB history, a slow reconnect and a correction arriving after a bar is stored. Define “zero history requests” as zero redundant backfill for covered ranges; the current wording conflicts with split probes, stream bootstrap and session-end reconciliation. Rate-limit split probes per session/day and verify corporate-action evidence or multiple bars before invalidating on a single close difference.

### 5. Invalidate data when the chain or live provider changes

**Plan:** `ib-alpaca-trading-plan.md:154–156,240–252,497–506,754`. A cache keyed only by underlying/expiry and an option tick keyed only by instrument can leak a previous provider's chain, greeks or quotes into the new provider. An underlying or expiry guard won't catch a late callback after an IB → Alpaca switch on the same expiry. `DataHub` also replays the last payload on subscribe (`src/hub/hub.hpp:231–244`).

**Change:** Include provider/feed and relevant class scope in chain cache and in-flight keys, and attach a generation to requests and deliveries. Clear or reject replayed values on switch/reconnect; track timestamp and origin per quote side and per greek, not only per row. Bind order resolution to the broker contract's exact identity and deliverable; decline ambiguous or unsupported adjusted contracts for v1 rather than assuming OCC string and multiplier prove economic equivalence. Give the order ticket explicit demand for its instrument and the chain an independent underlying-price demand.

**Gate:** Switch providers twice on the same expiry while requests are in flight; inject delayed callbacks, a snapshot older than a stream tick and alternate option classes. Verify no stale provider value becomes eligible for display as current or for an order check.

### 6. Put the clean-room IB assumption behind an early go/no-go gate

**Plan:** `ib-alpaca-trading-plan.md:553–587,609–621,677–686,711–721`. A fake server confirms the client's assumptions, not compatibility with current TWS/Gateway. The Phase 4 inventory omits later dependencies such as tick-by-tick request/cancel and callbacks, `historicalDataUpdate`, account-update responses and cancellation lifecycles, and completed-order reconciliation. Capping the advertised version is not evidence that a current build supports the needed legacy layouts.

**Change:** Before committing to the IB adapter design, prove on a supported paper TWS/Gateway build that permitted public references suffice for the selected protocol and messages; record provenance and what is not documented. Start with handshake, one contract/history request and an order preview on paper. Pin and test the supported version matrix; treat unsupported versions or malformed/oversize frames as fail-closed. Update the complete request/cancel/callback inventory, with a documented stop/re-scope decision if the clean-room source constraint prevents implementation. Default to loopback; keep remote trading disabled unless an owner-approved protected transport and explicit opt-in are specified. A TWS trusted-IP entry is not encryption.

### 7. Make feed-thread ownership and overload behavior explicit

**Plan:** `ib-alpaca-trading-plan.md:204,231–238,357,561`. `DataHub::subscribe_direct()` executes on the publisher thread (`src/hub/hub.hpp:246–256`). Moving publishers therefore changes more than socket ownership. Latest-value throttling is useful for the UI but can drop information needed for bars, corrections, orders and fills.

**Change:** Define the owner thread for every mutable builder, scheduler and provider; create/destroy sockets and timers on their owner thread, queue cross-thread calls, and make shutdown/update generations explicit. Separate lossy GUI coalescing from ordered consumers. Bound queues and decoder work; when market-data backlog is dropped, mark a gap and reconcile, and when order state falls behind, pause trading and resync. Use centralized store transactions rather than assuming arbitrary pool jobs can interleave writes on one connection. Define a repeatable CI load test for queue depth, dropped events and latency, with a separate fixed-hardware GUI frame/CPU benchmark (the plan does not specify the CPU threshold or reference machine).

### 8. Use a new demo cache file and split Phase 1 into verifiable increments

**Plan:** `ib-alpaca-trading-plan.md:255–293,309–402`. The plan says fresh v1 and old files untouched but reuses `market-demo.db`, already opened by `src/app/main.cpp:138`. An existing file could be treated as current or fail on incompatible schema. Phase 1 also removes the only shipped real-data provider before its replacement exists.

**Change:** Use a distinct demo path (e.g. `market-demo2.db`); test startup with old files present and assert those files are unchanged. Land independently testable increments for generic extraction, new cache/schema and demo, then UI/history cleanup. Keep intermediate demo-only builds off the release channel unless deliberately accepted. Update ADR 0009 to match the actual phase order, account scope, no-FX behavior and contract-ID storage before marking it accepted.

## P2 — Tighten acceptance criteria

- **Alpaca feed/endpoint matrix** (`ib-alpaca-trading-plan.md:419–444,488–495`): Basic is real-time IEX and indicative options, not SIP/OPRA. Tie feed choices to entitlements, and document the actual hosts, paging, entitlement errors and limits per endpoint rather than expecting every endpoint to use `next_page_token`. Separate bad credentials from missing feed entitlement and invalid parameters from unknown symbols. Treat the 60-second greeks cross-check as explicit diagnostics traffic, not normal snapshot rotation. Reserve enough budget for active work.
- **Portfolio valuation** (`ib-alpaca-trading-plan.md:679–699`): Identify currency per monetary field. In the All view, don't sum across currencies or divide a USD live mark by non-USD net liquidation; group by currency or show the ratio as unavailable. Define quote freshness, mark basis and signed/multiplier math for shorts and options.
- **Decision to drop Alpaca** (`ib-alpaca-trading-plan.md:18–22,793–810`): Agree on thresholds before collecting results: data coverage, quote age at the usual and widest chain, reconnect recovery, and Linux access without Alpaca. Compare matching sessions and sufficiently close quote timestamps; label IB sampled/filtered data and local Greeks separately. Report the sample sizes and whether the comparison itself consumed lines or displaced normal subscriptions. One AAPL expiry is a smoke test, not cancellation evidence.

## Public references checked

- [IBKR TWS API Introduction](https://ibkrcampus.com/campus/ibkr-api-page/twsapi-doc/) for the client/protocol scope; [IBKR historical bar reference (legacy)](https://interactivebrokers.github.io/tws-api/historical_bars.html) for `keepUpToDate`, `historicalDataUpdate`, and the empty end-time requirement. Verify pinned-build behavior on paper.
- [Alpaca Market Data API plans](https://docs.alpaca.markets/docs/about-market-data-api) for entitlements and published plan limits; [Alpaca real-time stock data](https://docs.alpaca.markets/docs/real-time-stock-pricing-data) for minute-bar updates and trade corrections/cancels.
