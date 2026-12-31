# 0024: Add exits to a position already held

Status: **accepted (owner, 2026-12-30).** The owner decided the scope on 2026-12-29 and approved the mockup with its choices on
2026-12-30. X2 is built. The plan and its phases X0 to X7 and X9 are in [`docs/add-exits-plan.md`](../add-exits-plan.md). The mockup is
[`docs/mockups/add-exits.html`](../mockups/add-exits.html). It adds what [0018](0018-bracket-orders.md),
[0019](0019-alpaca-option-brackets.md) and [0020](0020-quick-trade-tp-sl.md) left for later: exits on a position that wasn't
opened through a bracket, or whose exits have ended.

## Context

A stop loss and a take profit can be linked only when the position is opened through a bracket. For a position already
held, the order ticket takes one of them; the second is refused, because the first already holds the shares
(`close.over`). A bracket's exits are Day orders, so a position kept overnight has none the next morning and no way to get
the pair back.

What the brokers document (checked 2026-12-29):
- **Alpaca** has an `oco` order class for a stock already held: one request, the take profit on top and the stop loss as its
  child. Options take only `simple` and `mleg`.
- **IB** links any orders that share an OCA group. No parent is needed.

## Decisions (owner, 2026-12-29)

- **Day only.** Exits end at the close and are added again the next day. No GTC.
- **Stock-price exits on a held IB option are in the first version,** beside option-price ones.
- **No short options.** Selling puts or calls (cash-secured puts, covered calls) isn't supported. Short stock is.
- **Alpaca options take one exit at a time,** a stop or a target, once a paper check has shown that Alpaca takes an option
  stop. A pair waits on 0019's app-watched target (X9).
- **No link in Quick Trade.**

## How

- **A pair is a bracket without an entry, and says so.** Both orders carry `exits_only`, bound by the confirmation's hash and
  kept in the journal. A bracket that lost its entry is never taken for a pair.
- **It can only close.** The quantity is never more than the position less what other closing orders hold, checked at the
  confirmation, at submit and at the write. A single exit gets the same guarantee through `OrderRequest::closes_only`.
- **The target is never sent when the stop isn't.** IB gets the stop first, and Alpaca gets both in one request.
- **The broker holds the exits.** The app never re-sends, resizes or cancels one on its own.
- **The same path as any order:** one confirmation that expires after 30 s, the journal before the dispatch, the one apply
  rule. Live accounts stay behind `live_signed_off`. Option-price pairs on IB are for paper accounts only, by the switch 0020
  already has.

## The mockup's choices (owner, 2026-12-30)

Chosen in the mockup and accepted with it:
- **Take profit stands above stop loss,** as in the bracket ticket and Quick Trade.
- **Stock-price exits sell at market,** and what they watch comes from Settings → Trading, as in Quick Trade. The chart's
  bracket ticket has those two choices on it; this window doesn't.
- **No draft lines on the chart.** The prices are typed, and the lines appear once the orders are placed.
- **The tags show the gain or loss from the average cost, and no R.** A stop above the cost has no risk to measure R by.
- **The position's line reads "LONG 100 @ 102.40",** not "BOUGHT", because its price is the average cost and not a fill.

## Consequences

- The order path gains a fourth shape beside the three brackets. Code that reads a bracket's entry needs an answer for a
  pair; the plan's part 2 lists each place.
- `user_version` goes to 7 with no schema change, so that an older build refuses trading on a store that may hold pairs.
  Whichever of X2 and AB3 merges second takes 8.
- An option-price stop can't be changed anywhere in the app today, a Quick Trade bracket's included. X5 lets the order ticket
  change it.

## X2 as built

The order path and the demo broker; nothing in the app offers it yet.
- **A pair is found by its marks.** Both orders carry `exits_only`, share a `bracket_id`, and have no `parent_ref`. A group
  with no entry where either mark is missing is a bracket that lost an order: it can be cancelled but not changed.
- **The stop loss is sent first,** and the take profit never goes without it. If the broker takes only the stop, it stays
  working and the app says so. Nothing is cancelled for the owner.
- **The position is checked three times:** when the owner confirms, when it is sent, and when the router writes it.
- **On a live account the quote is checked again at the write,** for both orders of a new pair and for a stop whose price
  changes, a stop-limit's too. For stock-price exits that is the underlying's quote.
- **A change needs both orders confirmed by the broker.** If one was refused or never confirmed, the other can only be
  cancelled. After a partial fill the prices can still move; the quantity never can. A change sends the quantity again, so
  it is refused (`close.over`) when what the order has left is more than is held and free: the other exit has just filled in
  part and the app hasn't heard yet that the broker lowered this one, or the position was reduced elsewhere.
- **Cancelling asks the same question on every broker that ends both,** whether by a linked group or by its order class. The
  flag stays quiet about an exit the app was asked to cancel, after a restart too, but only if that cancel ended it: one that
  was refused or came to nothing no longer counts. An exit the owner marks resolved is flagged as gone.
- **An order the broker gave no answer for is never reported as not sent.** It is Unknown, and the owner is told to check.
- **One exit alone** is an ordinary order with `closes_only` on its request, saved with it, so a later change is held to the
  same rule, after a restart too. It is refused once the position is gone, turned round or
  smaller. A take profit the market has already reached is refused on the estimated price; with no quote on paper it isn't.
- **A stop loss the broker names only by its take profit** is matched to the pair (`match_exit`), ready for Alpaca in X4.
- **Covered calls:** a bracket's or a pair's two exits now count once against the shares short calls need. They counted twice
  before, for brackets as well, so a covered call could be warned about without cause.
- **Reviewed for trading safety** (2026-12-30): five findings, all fixed above. Two of them had an older counterpart outside
  add exits, fixed on 2026-12-31: a bracket's exit sent again at its full size after the other partly fills (0018, "As
  built, B2 to B8"), and an ordinary closing order changed into an opening one after its position has gone (0013, "Review
  fixes").
- `user_version` is 7. `position_info` is left for X5, where the window needs it.

## Still to be answered

By X1's paper spike, which needs the owner's go-ahead because it places orders. The answers go here, with no prices or ids.
The plan lists the questions. The ones that can change the design:
- whether IB takes and keeps a pair with no parent, on a stock and on an option, with and without conditions;
- whether cancelling one exit cancels both, on each broker;
- whether an Alpaca pair survives a changed price, and whether Alpaca takes one on a short stock;
- whether Alpaca takes a single option stop;
- what each broker does with the pair when the position is closed elsewhere;
- how often the previous day's exits still look open the next morning.
