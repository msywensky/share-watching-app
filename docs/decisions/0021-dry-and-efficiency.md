# 0021: DRY and efficiency fixes

Status: **accepted (owner, 2026-12-23).** The plan, its twelve findings and its phases DE0 to DE9 are in
[`docs/dry-efficiency-plan.md`](../dry-efficiency-plan.md). Its decisions table gives each question with the option the
owner chose and the one not chosen. The answers are below.

This record:
- **amends [0009](0009-ib-and-alpaca-replace-eodhd.md):** D7 removes `order_preview` ("previews go only to
  `order_preview`") and D8 removes the `order_current` view, both in DE7's migration;
- **carries through decision B of [`trading-cleanup-plan.md`](../trading-cleanup-plan.md)** (order text in the system
  locale), which was half done, and extends it to all number text (D1).

## Context

The documentation review of 2026-12-23 (PR #104) checked `orm.json` and `RUNTIME_MODEL.md` against the code at
`e0ed137` and turned up twelve findings:
- **Copies that already behave differently:** the "≈" option estimate, the option bracket's confirmation, money
  formatting, and table column layouts.
- **Copies that are only waiting to drift:** the confirmation lifetime, small UI helpers, and settings keys.
- **One structural risk on the order path:** order state set in more than one place, recorded as open in
  `RUNTIME_MODEL.md` §2.1.
- **Three possible inefficiencies:** the trade history's rebuild after each fill, the journal's start-up read, and
  settings reads and writes.
- **Storage nothing reads.**

The earlier cleanup plan (2026-12-11) fixed several of these in the Phase 8 order code. They came back as the bracket,
Quick Trade and trade history work copied helpers instead of sharing them. Its decision B, the system locale for order
text, was carried out in the ticket but not in the order service.

## Answers (owner, 2026-12-23)

The owner chose otherwise than recommended on three:
- **D1, the number format: the user's locale everywhere.** The recommendation was US English everywhere.
  - Digits, grouping, decimal mark and signs follow `QLocale()`, on every page and in the order service's messages.
  - The formatter therefore lives in `swa_base`, so `swa_trading` shares it.
  - Dates are not part of it.
- **D9, unused market-store columns: `instrument.fetched_at` stays and is still written, for debugging.**
  - The others (`session_regular`, `listing_source`, `delisted`, `series.earliest_t`) get no writer and are dropped with
    the next market-store migration made for another reason.
  - The recommendation had also stopped writing `fetched_at`.
- **D11, the trade history: build the partial rebuild now.** The recommendation was to measure first.
  - Charts skip re-filtering when their underlying's trades didn't change.
  - The service recomputes only the broker, account and symbol groups a new fill touches, checked against a full
    rebuild by an equality test.
  - The numbers are recorded, not used as a gate.

As recommended:
- **D2:** Quick Trade's estimate rule for both forms.
- **D3:** one builder for the option bracket's confirmation, with the countdown the service has left.
- **D4:** one settings catalogue, `src/store/setting_keys.hpp`.
- **D5:** trading and broker settings writes wait for the commit; display settings are posted; reads come from memory.
- **D6:** every table's layout through `ColumnChooser`, converted once.
- **D7:** stop writing `order_preview` and drop it.
- **D8:** drop the `order_current` view.
- **D10:** keep `OrderJournal::current` and `op_count`, labelled as test and diagnostic seams.
- **D12:** one `apply` function in `src/trading/order_state.{hpp,cpp}`, gated by a restart-equivalence test and the
  owner's paper check.

## Consequences

- One formatting module and one settings catalogue become the places new UI code takes these from. `code-reviewer`
  checks that new code doesn't define its own.
- If the user store's migration (DE7) lands, builds from before it refuse trading on the migrated file, as for v4 and
  v5. Its version number is shared with AB3's bump: whichever merges second takes the next number.
- The market store's unused columns stay until a market-store migration is needed for another reason (D9);
  `instrument.fetched_at` stays for good, as a debugging aid.
- Number text follows the user's locale everywhere (D1), so tests compare with the formatter's output, never with
  literals.

## Measurements (to fill in)

- **DE4:** settings reads, and a width save while a journal batch is queued, before and after.
- **DE7:** the journal's start-up read at 1,000, 10,000 and 50,000 orders, before and after; whether the indexes earned
  their place.
- **DE8:** a fill's GUI-thread time at 4,999 rows, and at 50,000 rows with 1, 4 and 9 charts, before and after the
  partial rebuild.

## DE9 audit (to fill in)

Every write of `TrackedOrder::state` and of the fields `RUNTIME_MODEL.md` §2.1 lists: what triggers it, whether it is
journaled, whether the replay reproduces it, and whether it is transient or persisted.
