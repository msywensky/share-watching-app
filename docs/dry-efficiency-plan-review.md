# Review: DRY and efficiency fixes (DE0 to DE9)

Review of [`dry-efficiency-plan.md`](dry-efficiency-plan.md) and
[`decisions/0021-dry-and-efficiency.md`](decisions/0021-dry-and-efficiency.md), 2026-12-23.
Every finding was re-checked against the code at `main` `be0ae0d` (the plan's baseline `e0ed137` plus two
docs-only commits, so no line number has moved). Line numbers below are at `be0ae0d`.

**Verdict: the plan is accurate and safe to execute as written, with the corrections in §1 applied first.**
All twelve findings are real; no finding is wrong in substance. The gaps are of three kinds: copies the findings
missed (§1, mostly minor), one phase whose design needs a correction before it starts (DE8, §3), and decisions
whose consequences the phase text understates (D1 in DE1, D5 in DE4, D6 in DE5). Nothing needs re-deciding.

## 1. Corrections to the findings (apply before DE1 starts)

| # | Plan says | Code says | Fix |
|---|---|---|---|
| 1 | Two "≈" computations (chart ticket, Quick Trade) | A **third** copy: `chart_window.cpp:2317-2332` builds `env.option_estimate` with the chart-ticket rule (any two-sided quote, `last` else mid else chart close) for `chart_orders.cpp:189` order lines | DE2 must name this caller and say whether D2's rule applies to order-line estimates too. Recommendation: yes — same helper, same reasons; order lines show "≈" from the same inputs as the tickets |
| 2 | `money`, `panels.cpp:88`: negative "-" | `QLocale::system()`'s own sign (it is the locale's, like `fmt::money`) | Table fix only; DE1 exit criterion already covers it |
| 4 | Seven money helpers | At least three more: `money0` (`order_ticket.cpp:58`), `money_abs` and `money_short` (`pnl_style.cpp:47,54`) — the last mixes `QString::number` and `en()` within one function. Also unlisted `en_us()` helpers at `pnl_calendar.cpp:22`, `pnl_charts.cpp:20`, `trade_history_panel.cpp:68`, and `QLocale::English`/`system()` number formatting at `portfolio_panel.cpp:169`, `option_chain.cpp:179`, `panels.cpp:327,366` | DE1's exit ("no `QLocale(QLocale::English)` … under `src`") already catches these; add them to finding 4/5 so DE1's test list includes `money_short`'s magnitude branches |
| 5 | `quantity`: two copies | The two are **different functions** (`pnl_charts.cpp:27` joins contracts·shares; `portfolio_panel.cpp:51` formats one number), plus two more copies the plan missed: `qty` (`chart_orders.cpp:38`) and `qty_text` (`chart_working.cpp:387`) are character-identical, and `contracts_text` (`quick_trade.cpp:58`) overlaps the first | DE1: one `quantity` for a bare number, one contracts-and-shares joiner; delete all four copies |
| 5 | `plural`, `paper_badge`, `age_text` pairs | All confirmed, but the pairs differ: `paper_badge` returns `{}` vs `"UNKNOWN"` on an unknown flag and takes different enums (`market::PaperFlag` vs `hub::BrokerPaper`); `age_text` differs in signature and range (one has hours, one doesn't) | DE1 must pick one behaviour per pair and say so; the plan's "UI-only text" note for `paper_badge` is right but should name the enum conversion (probably at the `hub` boundary, not in `ui/format`) |
| 6 | `BracketDefaults` / `QuickTradeTpslDefaults` "read and write their keys" | Both are **read-only** (`load()` only, `chart_bracket.hpp:57`, `quick_trade.hpp:48`); writes happen in `TradingPage::save()` (`dialogs.cpp:1719-1730`). The read/write structs are `ChartPrefs` and `UiFont` | DE3's catalogue design should follow `ChartPrefs`/`UiFont`, and the plan's example is misleading as written |
| 6 | Five duplicated keys | Also duplicated across files: `"theme"`, `"tool_cmake"/"tool_ninja"/"tool_cxx"`. Three keys in `src/` are missing from `orm.json` F22 entirely: `retention_1m_days`, `retention_5m_days` (`main.cpp:490-491`), `indicator_defaults/<script_id>` (`chart_window.cpp:1952`). `"link_intervals"` (`main_window.cpp:723`) has a reader and no writer anywhere | DE3 should sweep all of these (its "every other key F22 lists" misses the three F22 doesn't list); DE3 should also decide `link_intervals`: writer missing is a bug or dead code, not just a literal |
| 8 | Eleven direct state writes, all in `order_service.cpp` | Confirmed (exactly 11), plus one the plan missed in the replay itself: `journal.cpp:515` assigns `o.state = PartiallyFilled` directly, guarded by `outranks_error_rejection` at `:514`, beside the `fold_state` write at `:478`. Also `:2967` is the `fold_state` result being stored, so "eleven other places" double-counts one | DE9's audit table must include `journal.cpp:515`; it is exactly the live/replay divergence DE9 exists to remove |
| 9 | Charts call `for_underlying` over all trades per fill | Understated: `for_underlying` (`chart_trades.cpp:57-78`) builds a `QHash` index over **all fills** on every call, even when the chart's underlying has no trades, then scans all trades. The per-chart cost is O(fills + trades), not O(matching trades) | Strengthens DE8's case; see §3 |
| 11 | "`setting()` … from about 120 call sites" | 66–67 reads; **120 is reads + writes combined** in `src/` (54 writes) | Numbers fix only. The read-after-posted-write hazard DE4 must handle is real: `setting()` never flushes the writer, and `set_setting`'s lambda captures `[&]` (`stores.cpp:794`), which would dangle under `post()` — DE4 should say captures become by-value |
| 12 | `orm.json` observation 8, `RUNTIME_MODEL.md` §4.4(b) | All eight rows confirmed exactly as stated | — |

## 2. Decisions D1–D12: what to watch during execution

The decisions themselves are sound and consistent with 0002/0018/0020. Three have consequences the phase text
understates:

- **D1 (user's locale everywhere) + DE1.** The exit criterion ("no `QLocale(QLocale::English)` under `src`") is
  stronger than the decision: several of those calls format **dates and counts**, and D1 explicitly excludes dates.
  `pnl_style.cpp:73,75` (`percent`, `count`) and `contract_label` (`round_trips.cpp:493`, inside `swa_trades`,
  which DE1's area list does not include) need an explicit ruling, or DE1's implementer will either miss them or
  sweep dates in by accident. Also: `QLocale()` with no `setDefault` anywhere is the *system* locale, so the
  decision-B wording "system locale" and D1's "user's locale" are the same thing today; if a future "Language"
  setting calls `QLocale::setDefault`, DE1's formatter follows it automatically — worth one line in 0021.
  Test risk: tests that compare formatted literals must be found by grepping literals, not by test failures alone,
  because CI machines are en_US and will pass with the wrong expectation. The plan says this ("compare with the
  formatter's output"); DE1 should name the grep as the method.
- **D5 (posted display writes) + DE4.** Correct, but the dangerous list is longer than "trading `_enabled`/`max_*`":
  `broker_*` credentials and `use_for_*` are listed, good; also consider `trade_history_start.*` (a user's cleared
  history accidentally restored by a replayed posted write after a crash — benign but confusing) and, above all,
  the **in-memory map must be updated before `post()` returns**, or a read-after-write on the GUI thread reads the
  old value. The plan says "updates the map, then posts" — keep that order pinned in the test ("a read after a
  write returns the new value at once" already does). One more: `UserStore` is also opened by tests and possibly
  a second instance on the same file; the map is per-instance, so DE4's exit ("no settings read reaches SQLite
  after the store opens") holds per instance only. State that.
- **D9 (`fetched_at` stays).** Fine, but `orm.json` F38 marking it "kept for debugging" while DE6's exit says "no
  code writes a column that nothing reads, except `fetched_at`" is a permanent exception in the exit criterion.
  Acceptable; just note the exception will outlive the plan.

## 3. DE8 needs a design correction before it starts

DE8 step 3 groups new rows "by broker and account" and re-runs `normalise` per group. Reading `normalise`
(`round_trips.cpp:44-260`): the cross-row constructs are keyed by **exec id alone** — `corrected` (`:52`),
`marks` (`:61`), `commissions` (`:53`), and the duplicate guard's `key` (`:201`, broker+account+order_key+…).
Exec ids are broker-scoped in practice, but nothing in the journal guarantees a commission row and its execution
row share broker+account, and a correction arriving for an exec id recorded under a different account would be
missed by a per-(broker,account) group. The plan's own check ("if any rule reaches across accounts, the groups
are by broker alone") is therefore not a formality: **by broker alone is the safe default**, and exec-id-keyed
state (`corrected`, `marks`, `commissions`) should be treated as broker-scoped unless a test proves otherwise.
The seeded equality test (1,000 seeds incl. cross-account corrections and late commissions) will catch a wrong
grouping, but only if the seeds generate those cases — say so in the phase text.

Two smaller DE8 points:

- Step 2's chart skip duplicates logic that partly exists: `ChartWindow::rebuild_trades` already short-circuits
  on an unchanged key (`chart_window.cpp:3178-3182`), but the key includes `applied_generation()`, which changes
  on every rebuild — hence the re-filter. DE8's "report changed underlyings from `apply`" is the right fix; the
  phase text should also name the other `changed()` listeners (trade history page, watch positions,
  completeness) so the skip is per-chart, not a change to `changed()` itself. `apply()` currently clears the
  results cache and re-arms the clock unconditionally (`trade_history.cpp:436-440`); a partial apply must not
  skip `log_new_skips` bookkeeping for untouched groups' already-logged skips (it iterates `normalised_.skipped`
  against `logged_` — safe if merged groups keep prior skip lists intact).
- The baseline numbers (step 1) are recorded "before and after" but DE8 is the one phase with **no numeric exit
  criterion** (D11 removed the gate deliberately). At minimum, record the GUI-thread time at 4,999 rows: below
  the 5,000 threshold the rebuild runs synchronously on the GUI thread (`trade_history.cpp:408`), and a partial
  rebuild that still re-runs `accounts()`/`apply_history_start` over all groups may leave that path's cost where
  it was. If the 4,999-row number doesn't move, DE8's step 3 should extend to the account list.

## 4. Phase ordering and independence

- DE1 → DE2 dependency (STATUS.md) is right: DE2's confirmation builder emits money text.
- DE3 → DE4 dependency is right and load-bearing (the catalogue marks D5 keys).
- DE5 is under-specified in one place the plan doesn't mention: `ColumnChooser` keys columns by **header display
  name**, and `OptionChainModel::headerData` returns identical DisplayRole strings for Call and Put columns
  ("Bid", "Ask", … distinguished only by ToolTip, `option_chain.cpp:251`). Moving the option chain to
  `ColumnChooser` needs unique logical names (e.g. per-side keys) and a decision on model resets when fields
  change (`set_fields` rebuilds columns, `option_chain.cpp:126-131`) — `ColumnChooser` snapshots names once in
  its constructor. Also, `LiveSymbolsPanel::rebuild` calls `resizeColumnToContents` on every rebuild
  (`panels.cpp:938`), which would record non-user widths; DE5 should route that through `ColumnChooser::refit()`.
  The constructor change itself is small (three `view_`-only call sites: `horizontalHeader()`, `model()`,
  `resizeColumnToContents`, `column_chooser.cpp:36-37,178`).
- DE7's version coordination with AB3 is handled correctly and has precedent (QB2 took v5 alone,
  `0020:61`; B10's v4 was empty). One addition: DE7 step 2's partial index is gated on "faster by a quarter or
  more at 50,000" — but the bundled-SQLite (3.54.1) `EXPLAIN QUERY PLAN` test in the same phase can settle
  whether the index is *used* without a benchmark; keep both, benchmark decides.
- DE9 last is right. Its audit (step 1) should reuse the `JournalOrder`/`TrackedOrder` field list in
  `RUNTIME_MODEL.md` §2.1 (33 fields, `order_service.hpp:144-193`) rather than re-deriving it, and should
  include `journal.cpp:515` (§1) and the `set_state` helper's journaling (each direct write is journaled today —
  the audit must confirm that claim per write, since the equivalence test only passes if it holds).

## 5. What the plan gets right (keep)

- Baseline discipline: every finding pinned to a commit, every phase with tests and an exit criterion, measurements
  recorded in 0021 (the template is already there). DE0's correction of the Orders-dock source is done.
- DE4's crash-safety split (D5) and DE7's refuse-trading-on-newer-store guard are the right safety shapes; both
  match decisions 0018/0020 precedent.
- DE2 correctly separates display (the "≈" rule) from binding (levels), and routes the countdown through the
  service's remaining time — the one behaviour change that is a strict improvement.
- "Not in this plan" is honest about file splitting and line-number drift.

## 6. Recommended amendments (no re-decision needed)

1. Finding 1: add the `chart_window.cpp:2317-2332` caller; DE2 applies D2's rule (or explicitly exempts order lines).
2. Finding 4/5 tables: add `money0`, `money_abs`, `money_short`, `qty`/`qty_text`, `contracts_text`, the three
   `en_us()` helpers; fix the `panels.cpp:88` negative-sign cell; split `quantity` into its two real functions.
3. Finding 6: correct the `BracketDefaults` sentence (read-only; follow `ChartPrefs`/`UiFont`); add `theme`,
   `tool_*`, the three keys missing from F22, and a ruling on `link_intervals`.
4. Finding 8: add `journal.cpp:515`; note `:2967` is `fold_state`'s result.
5. Finding 11: "about 120 setting reads and writes (67 reads, 54 writes)".
6. DE1: rule on `percent`/`count`/`contract_label` (dates excluded, counts in); name the literal-grep method.
7. DE4: by-value captures for `post()`; map-before-post order pinned by test; per-instance scope stated.
8. DE5: unique logical column names for the option chain; model-reset handling; `refit()` for programmatic resizes.
9. DE8: group by **broker** by default (exec-id-keyed state), seeds must include cross-account corrections;
   record the 4,999-row GUI-thread number as a named (non-gating) target.
10. DE9 audit: include `journal.cpp:515` and per-write journaling confirmation.

With those amendments written into the plan, DE1 can start. DE8's amendment (9) should land before DE8 starts,
not before DE1.
