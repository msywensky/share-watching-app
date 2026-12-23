# 0021: DRY and efficiency fixes

Status: **proposed, 2026-12-23.** Nothing is decided yet. The plan, its twelve findings and its phases DE0 to DE9 are in
[`docs/dry-efficiency-plan.md`](../dry-efficiency-plan.md). The plan's "Decisions for the owner" table holds the
questions D1 to D12, each with a recommendation and an alternative. When the owner answers, the answers go below and
the plan's status line changes.

If accepted as recommended, this record amends:
- [0009](0009-ib-and-alpaca-replace-eodhd.md): D7 removes `order_preview` ("previews go only to `order_preview`") and D8
  removes the `order_current` view;
- decision B of [`trading-cleanup-plan.md`](../trading-cleanup-plan.md) (order text in the system locale): D1 replaces it
  with one rule for all number text.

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

## Answers (owner)

To fill in: D1 to D12, as answered.

## Consequences

- One formatting module and one settings catalogue become the places new UI code takes these from. `code-reviewer`
  checks that new code doesn't define its own.
- If the user store's migration (DE7) lands, builds from before it refuse trading on the migrated file, as for v4 and
  v5. Its version number is shared with AB3's bump: whichever merges second takes the next number.
- The market store's unused columns stay until a market-store migration is needed for another reason (D9).

## Measurements (to fill in)

- **DE4:** settings reads, and a width save while a journal batch is queued, before and after.
- **DE7:** the journal's start-up read at 1,000, 10,000 and 50,000 orders, before and after; whether the indexes earned
  their place.
- **DE8:** a fill's GUI-thread time at 4,999 rows, and at 50,000 rows with 1, 4 and 9 charts; whether any code change
  followed.

## DE9 audit (to fill in)

Every write of `TrackedOrder::state` and of the fields `RUNTIME_MODEL.md` §2.1 lists: what triggers it, whether it is
journaled, whether the replay reproduces it, and whether it is transient or persisted.
