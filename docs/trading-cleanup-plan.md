# Trading code: DRY and efficiency plan

Status: approved 2026-12-11. Scope: the Phase 8 order code on `feat/phase-8` (PR #31) and the shared market types it uses.
Source: the read-only review of 2026-12-11 (DRY and efficiency), plus the follow-up fixes merged into PR #31.

## Decisions

- **A. Orders shown by default.** The journal keeps every order. Startup loads open orders and orders created in the
  current calendar year, not the whole history. The Orders panel shows open orders and today's fills and closures by
  default; a "Show earlier orders" toggle adds the older ones that are loaded. The panel's tabs already filter this way
  (Working shows every open order; Filled and Closed show today only), so Phase 4 adds the toggle and the load bound.
- **B. Number format in order text.** Money and quantities in order text (confirmations, the ticket, the Orders panel)
  use the system locale. `OrderService` stops forcing English. Tests compare against `QLocale`, not literals.
- **C. Phase 7 is a separate PR.** It is based on `main`, not on the Phase 8 stack, and can merge on its own.

## Phases

Each phase is one branch and one PR, stacked in this order: `docs/trading-cleanup-plan` → Phase 0 → 1 → 2 → 3 → 4 → 5 → 6.
Phase 7 is based on `main`. PRs target `msywensky/share-watching-app` `main`; the stack is opened once PR #31 has merged.

### Phase 0: baseline and measurement

- Add a `[bench]` test (`tests/app/test_trading_bench.cpp`, registered in `tests/app/CMakeLists.txt`) on synthetic data:
  journals of 1,000, 10,000 and 50,000 orders; timings for `OrderJournal::load()` plus `OrderService` load, 10,000 updates
  of a fill burst through `on_update()`, and `validate_order()` on a 10,000-order book.
- Record the numbers in the PR description. They are the baseline for Phases 4 and 5.
- Decision record `docs/decisions/0011-router-side-revalidation.md`: the epoch check at the router's write, what is and
  isn't checked, and why the check runs on the router's thread with copies only.
- **Baseline (2026-12-11, `feat/phase-8` at `8acc3f8`, amd64 container under emulation, so absolute times are
  slower than native; compare the rows, not the machine).** `swa_tests "[.bench]"`:

  | Orders in journal | Journal load | Service start (load + state) | Fill burst, 10,000 updates |
  |---|---|---|---|
  | 1,000 | 16.5 ms | 13.5 ms | 50 ms |
  | 10,000 | 117 ms | 128 ms | 647 ms |
  | 50,000 | 618 ms | 667 ms | 12,206 ms |

  Reading: load grows linearly with history (as expected from `load()` replaying every event). The fill burst grows
  faster than the order count, because each update scans `orders_` (Phase 5). At the user's volume (2 to 10 trades a
  day, about 2,500 orders a year) the burst is tens of milliseconds, so Phases 4 and 5 are about history, not today.
  `validate_order()` is not in this benchmark yet: it needs a resolved contract in the synthetic journal.
- **Exit:** baseline recorded; the test is green and not part of the default suite (tag `[.bench]`, hidden).

### Phase 1: one estimate rule

- **Correction found while starting (2026-12-11):** `price_for()` with `Strictness::Estimate` ignores the freshness
  argument; an estimate uses the executable side at any age. So the ticket's `15000` was never a second rule that could
  disagree with the service. The real problem was that the ticket computed the estimate itself.
- Add `OrderService::estimate_price(const Instrument&, Side)`, which calls `price_for` with `Estimate` on the service's
  quote and clock. The ticket's cost estimate (`on_preview`) calls it; the `15000` literal and `wall_now()` go away there.
- Test: the estimate is the service's, at any quote age, and absent when there is no quote.
- **Exit:** no freshness literal in `src/ui`; suite green.

### Phase 2: stable order storage

- `OrderService::orders_` becomes `std::deque<TrackedOrder>`, which keeps references valid across `push_back`.
- Audit every `TrackedOrder*` held across a call that can push; remove the re-find workarounds that are no longer needed.
- Test: push many orders while holding a pointer; run under AddressSanitizer in the Linux container.
- **Exit:** ASan clean; no behaviour change.

### Phase 3: shared rules and helpers (no behaviour change)

Each sub-step is its own commit. The suite must pass without editing existing expectations.

- **3a. Small helpers.** One `now_ms()` in `base` (replaces nine copies); one `kEps` (replaces three); `valid_price` and
  `whole` move to `market`.
- **3b. Formatting.** One header for `money`, `qty`, `price` and `num` (replaces four separate copies). Implements
  decision B. Tests compare with `QLocale` output.
- **3c. State names.** One table maps each `OrderState` to its journal key and its UI label (replaces two 12-case switches).
  Test: every state round-trips through the key and has a label.
- **3d. Error precedence.** One predicate in `journal.hpp`: evidence outranks an error-only `Rejected`. Used by
  `fold_state`, both execution paths in `OrderService`, and the journal replay. Test: the same case gives the same result
  live and after restart.
- **3e. Write-time check.** `market::op_problem()` holds the generation, blocked, deadline and `still_valid` checks; both
  `DemoBroker` and `IbOrderRouter` call it. Adds the IB-path test that PR #31 left out, and a broker conformance case.
- **Exit:** suite green; `op_problem` covered for both routers.

### Phase 4: current-year load and the "show earlier" toggle (decision A)

- `OrderJournal::load()` takes the orders that are not final, plus orders created in the current calendar year.
  Earlier final orders stay in the journal and are not loaded.
- Check first whether `order_current` plus `order_op.payload_json` is enough to rebuild a `TrackedOrder` (request,
  account, broker id, state). If a field is missing, add it with a `PRAGMA user_version` migration.
- Orders panel: "Show earlier orders" checkbox, off by default. When on, Filled and Closed include the loaded orders
  older than today.
- Tests: restart with 1,000 final orders from last year loads none of them, but keeps every non-final one and every
  current-year one; a restart reproduces the state of every loaded order; the toggle changes the Filled tab's rows.
- Bench: against the Phase 0 baseline.
- **Exit:** startup at 50,000 orders is within the Phase 0 target.

### Phase 5: indexes and counters

- `find()` and `match()` use hash indexes on `order_ref` and on `broker_order_id`; the indexes are maintained wherever
  orders are added.
- The unknown-order count is a counter, updated on each state change; `changed()` stops recounting.
- `validate_order()` computes the closing-order totals and the duplicate scan once per call.
- **Exit:** the fill-burst benchmark meets the Phase 0 target; suite green.

### Phase 6: split `order_service.cpp`

- `order_validation.*`: validation over an order snapshot, no service state.
- `order_state.*`: the state transitions and the precedence predicate from Phase 3d.
- `order_reconcile.*`: reconciliation and the journal load.
- The public `OrderService` API does not change, so the UI and tests do not change.
- **Exit:** the file is under the Phase 0 size target; the diff is a move, reviewed as such by `code-reviewer`.

### Phase 7: thread-posting helper (separate PR, based on `main`)

- `post_to(owner, fn)`: one helper for the queued-invocation pattern (`QPointer` plus `invokeMethod` with
  `Qt::QueuedConnection`), replacing about 48 copies in the IB, Alpaca and panel code.
- No behaviour change. Kept separate so it can merge without the trading stack.
- **Exit:** suite green on `main`'s test set.

## Verification for every phase

- `ntf_tests` and `swa_tests` (`ctest -LE perf`) in the amd64 Linux container, the same as CI's Linux job.
- The `[perf]` load test for phases that touch the order path.
- The order-path phases (3d, 3e, 4, 5, 6) also get the `trading-safety-reviewer` and `code-reviewer` agents.
- Phase 2 runs under AddressSanitizer.
- `docs/requirements-traceability.md` is updated where a requirement's code or test moves.

## Risks

- **Phase 4 persistence.** Loading a subset must give the same state as loading everything. The restart test in Phase 4
  guards this; any mismatch blocks the phase.
- **Phase 6 size.** A large move. Keep it one commit, with no logic changes, so the review is a diff of moved code.
- **Phase 3e on the order path.** The checks gate what is sent. The conformance suite and the IB test must both pass before merge.
