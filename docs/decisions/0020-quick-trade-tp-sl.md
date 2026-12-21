# 0020: TP / SL on Quick Trade

Status: accepted (owner, 2026-12-21). The owner chose the design, then accepted the plan and its open questions T1 to
T8 as recommended, on 2026-12-21. The plan and its phases QB0 to QB6 are in [`docs/quick-trade-tpsl-plan.md`](../quick-trade-tpsl-plan.md). The
mockup is [`docs/mockups/quicktrade-tpsl.html`](../mockups/quicktrade-tpsl.html). It amends the scope of
[0017](0017-quick-trade.md), whose plan left multi-leg orders out of Quick Trade, and it touches
[0018](0018-bracket-orders.md) and [0019](0019-alpaca-option-brackets.md) where noted.

## Context

Quick Trade (0017) buys and sells one option at a time from the option chain. A bracket on an option can only be placed
from the underlying's chart today (B10, IB only), with exits that wait for the underlying's price. The owner asked for
TP / SL straight from Quick Trade, with little text on the panel. Of three mockups, the owner chose C: a TP / SL switch
with a dropdown beside it, **Option price** or **Stock price**.

What exists:
- **Stock price on IB** is B10's option bracket: IB holds the exits under price conditions on the underlying. Built.
- **Option price on IB** isn't built. IB builds a bracket from a parent and attached children on one contract, which B3
  does for stocks. The same shape on an option gives exits on the option's own premium. Whether IB takes a stop child on
  an option, and what it triggers on, has not been checked.
- **Option price on Alpaca** is AB's app-target bracket (0019): a stop held by Alpaca, the target watched by the app. A
  draft, not started.
- **Stock price on Alpaca** isn't possible: Alpaca has no price conditions (0019).

## Decisions (owner, 2026-12-21)

- **The panel.** Mockup C: under Type, the TP / SL switch and, to its right, a dropdown **Option price / Stock price**.
  While on, two rows hold the levels, and the status line shows the risk and the reward. With the switch off, the panel
  is unchanged.
- **Both brokers.** IB offers both bases. Alpaca offers Option price only, through AB's app-target bracket, and the
  dropdown greys Stock price with "IB only".
- **Little text.** The levels, the move from the entry or the "≈" option price, and one status line. The detail is in
  the confirmation, which every bracket goes through.

## Accepted with the plan (owner, 2026-12-21)

- **A bracket buys to open.** TP / SL is for BUY; SELL is off while the switch is on. The exits sell what the bracket
  bought, pinned Close, so 0017's "only sells what is held" stands.
- **Premium exits are a new, explicit kind.** `BracketDraft::exit_basis` is `Own`, `Underlying` or `Premium`, bound by
  the hash and journaled. A draft whose basis and exits disagree is refused, so an option bracket that lost its
  conditions can never pass as a premium bracket.
- **`BrokerCapabilities::option_bracket_modes`**, a set (`Underlying`, `Premium`, `PremiumAppTarget`), replaces AB3's
  planned single `option_bracket_mode`, because IB offers two modes. Whichever of QB2 and AB3 comes first adds it.
- **IB premium exits are IB's own bracket on the option**: a limit take profit and a stop or stop-limit stop loss,
  attached children in one OCA group, held by IB. QB1's paper spike must confirm IB takes them before QB2 starts.
- **The panel holds the underlying's quote** while Stock price is chosen, so B10's data rule can pass with no chart
  open.
- **Defaults** (T1): +50% and −25% of the entry premium, in Settings → Trading.
- **Switching the basis converts the levels** (T2) through B10's estimate and its inverse
  (`market::underlying_for_price`, which AB5 needs too).
- **Premium brackets on the chart** (T7) come with AB5's ≈ lines. Until then they show in the Orders dock and the
  portfolio only.

## Consequences

- **The order path gains a third bracket kind.** It goes through the same `confirm_bracket` / `submit_bracket`, the same
  journal-before-dispatch rule and the same one apply rule. IB's `dispatch_bracket` takes an option bracket with
  conditions on both exits or on neither, matching the basis, and nothing in between.
- **The downgrade guard is bumped once** (B10's `store.newer`), shared with AB3 if it lands first.
- **Quick Trade reaches a bracket in fewer steps than the chart.** The three-row confirmation stays mandatory.
- **The Alpaca part waits on AB.** QB5 needs AB0 accepted, AB3, AB4, and AB6's Orders dock rows and quit prompt.

## QB1 paper spike (to fill in)

The questions are in the plan, QB1. Record the answers here, with no prices, contracts or ids (THIRD_PARTY_NOTICES,
"Market data").
