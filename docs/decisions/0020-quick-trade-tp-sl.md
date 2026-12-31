# 0020: TP / SL on Quick Trade

Status: accepted (owner, 2026-12-21). The owner chose the design, then accepted the plan and its open questions T1 to
T8 as recommended, on 2026-12-21. Revised the same day after an outside review: see "Changed after review" below,
which corrects T4 and T5. The plan and its phases QB0 to QB6 are in [`docs/quick-trade-tpsl-plan.md`](../quick-trade-tpsl-plan.md). The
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
  bought, pinned Close, so 0017's "only sells what is held" stands. An entry is refused while the account holds the
  option short, for both bases.
- **Premium exits are a new, explicit kind.** `BracketDraft::exit_basis` is `Own`, `Underlying` or `Premium`, bound by
  the hash and journaled. A draft whose basis and exits disagree is refused, so an option bracket that lost its
  conditions can never pass as a premium bracket.
- **`BrokerCapabilities::option_bracket_modes`**, a set (`Underlying`, `Premium`, `PremiumAppTarget`), replaces AB3's
  planned single `option_bracket_mode`, because IB offers two modes. Whichever of QB2 and AB3 comes first adds it.
- **IB premium exits are IB's own bracket on the option**: a limit take profit and a stop or stop-limit stop loss,
  attached children in one OCA group, held by IB. QB1's paper spike must confirm IB takes them before QB2 starts.
- **Stock price needs no chart.** The chain already holds the underlying's quote; the panel resolves the
  underlying's IB contract itself, so B10's data rule and its conditions work with no chart open.
- **Defaults** (T1): +50% and −25% of the entry premium, in Settings → Trading.
- **Switching the basis converts the levels** (T2) through B10's estimate and its inverse
  (`market::underlying_for_price`, which AB5 needs too).
- **Premium brackets on the chart** (T7) come with AB5's ≈ lines. Until then they show in the Orders dock and the
  portfolio only.

## Consequences

- **The order path gains a third bracket kind.** It goes through the same `confirm_bracket` / `submit_bracket`, the same
  journal-before-dispatch rule and the same one apply rule. IB's `dispatch_bracket` takes an option bracket with
  conditions on both exits or on neither, matching the basis, and nothing in between.
- **The downgrade guard is bumped by QB2** (B10's `store.newer`). AB3 bumps it again: two builds at one version can't
  tell each other's payloads apart, so the two never share a bump.
- **Quick Trade reaches a bracket in fewer steps than the chart.** The three-row confirmation stays mandatory.
- **The Alpaca part waits on AB.** QB5 needs AB0 accepted, AB3, AB4, and from AB6 the Orders dock's rows and stages,
  Send exits again in the Orders dock and the quit prompt. It shares the app-target confirmation with AB5, and Alpaca's
  Option price is offered only under AB's own enablement gate.
- **Quick Trade is a second way into an option bracket.** 0018 and 0019 made the chart the only one; for option
  brackets that no longer holds.
- **TP / SL on a position already held** is [0024](0024-add-exits.md) (2026-12-29). It reuses this record's bases and its
  paper-only switch, and Quick Trade gets no link to it.

## Changed after review (2026-12-21)

An outside review, checked against the code, changed the plan before any work started. The decisions above are
unchanged except where this says so; the plan's "Changed after review" lists everything.

- **T4 and T5 rested on saved settings that don't exist.** There is no saved bracket stop type or exit type: the chart
  ticket's dropdowns start at Stop and Market. So the premium stop's type is a new Settings → Trading field,
  `quick_trade_stop_type` (Stop by default, only the types QB1 verifies), and stock-price exits are always Market.
- **The live stop's quote** must come from the account's own broker, streaming, and is checked again at the write by
  a group guard on the entry, since today's per-leg check exempts held exits.
- **The basis is stored on every leg of an option bracket**, with a fixed set of allowed shapes; a group that fits none
  is never amended or re-sent, and can always be cancelled. Amends are checked by the leg's basis.
- **QB1 must answer quantities**, not only acceptance, and brings back a fail-closed rule if IB leaves children larger
  than the fill.

## QB2 as built (2026-12-21)

The order path takes premium option brackets (the plan's QB2 "As built"). Built before QB1 ran, so IB's premium mode is
off (`IbOrderRouter::set_premium_option_brackets`) until QB1's answers are recorded below and the owner accepts them.
The demo broker offers it. The user store is at version 5.

Changed by QB2's code and trading-safety reviews:
- **A premium stop is kept below the option's bid whatever the entry**, refused otherwise, on paper as on live. B2's
  rule (carried by part 3) asked it only of an entry that trades at once, but an option's spread is wide: a buy limit
  resting inside it fills when the ask comes down, with the bid no higher than now, and a stop between the bid and the
  entry would then sell at once. The owner may relax it to a warning on paper.
- The live strict quote check (part 3) is two-sided and runs at confirmation, at submit and on a change of the entry or
  the stop; a live change of the entry or the held stop carries the group guard to the write, as the placement does.
- `bracket.option.short` also refuses while a sell of the option that could open a short is working, and a fill the
  broker's positions don't show yet refuses as `bracket.option.fill`.

## QB3 as built (2026-12-22)

Quick Trade places a bracket (the plan's QB3 "As built"). What it offers follows the account's broker: today the demo
broker offers Option price, IB offers Stock price (Option price waits on QB1), and Alpaca offers neither until QB5.
- T1: the levels start at Settings → Trading's percentages of the entry (the limit, or the ask for a market entry); for
  Stock price, at the underlying's levels whose estimated option price is those premiums.
- T2: the conversion reads one snapshot; when it can't convert, nothing changes and the line says why; back again with
  the same snapshot and nothing typed gives the levels exactly.
- T3: the switch and the basis are saved with the chain window; the levels are not.
- T6: the confirmation names the session's actual close and says when the option expires that day.

Changed by QB3's reviews: the estimate reads only live quotes (a stale or delayed one gives none, and Stock price's
following rows then have no level); Settings → Trading's stop type and trigger settings are read again at each press; a
failed lookup of the underlying is asked again on the owner's next choice or a new connection; BUY sends only what it
said.

IB's Option price is on in the app from 2026-12-22, at the owner's request, before QB1's answers: the owner runs QB1's
spike and checks Quick Trade's two bases in the same paper session. If QB1 finds IB doesn't take or hold a stop child on
an option, or leaves the children larger than the parent filled, the switch goes off again (or the fail-closed rule is
added) before anything else. Until then it is for paper accounts only (`BrokerCapabilities::premium_option_brackets_paper_only`,
from the trading-safety review): the order path refuses an Option price bracket on a live account (`bracket.options.paper`)
and Quick Trade shows "Option price · paper only for now". A live sign-off doesn't cover this unverified shape.

Seen in that session (decision 0018 has the details): on IB, cancelling a bracket's take profit after the entry filled
cancelled the stop too. QB1's question 4 ("the target cancelled: does the stop stay?") is answered no; the app now says
so before the cancel.

Also seen in that session, in Quick Trade with Stock price: the levels couldn't be typed, and BUY was off with "The bid
is older than 5 s". The level boxes showed a dash while they had no level, and a digit typed beside it was refused; they
are blank now. And Quick Trade asked IB for the option's bid and ask but never the underlying's, so the stock's quote went
stale while its bars moved; the panel now asks for both while TP / SL is on.

## QB1 closed (owner, 2026-12-24)

The owner has tested bracket orders on IB paper enough to sign off QB1 from use. No run of the scripted spike (the hidden
case in `test_ibproto.cpp`) is recorded, and it stays available. What that leaves:
- **Answered on paper:** with the target cancelled, the stop doesn't stay ("QB3 as built").
- **Not recorded:** what size IB leaves the exits at after a partial fill of the entry; what IB triggers an option stop
  on; whether it holds the stop natively; the stop-limit child; a reconnect while the exits work.
- **The code is unchanged by the sign-off:** IB's Option price stays on for paper accounts only
  (`premium_option_brackets_paper_only`). Offering it on a live account is a separate decision, and the partial-fill
  question should be answered first.

## QB4 as built (2026-12-24)

The window and font-size checks. The panel needed no change: with TP / SL on, in both bases, it is whole from the smallest
to the largest font the app offers (6 to 32 pt), when the font changes while it is open, and in a narrow, short window,
where it scrolls to BUY and SELL.

**The confirmations were cut at larger fonts, and now aren't.** A fixed minimum width (560 px for a bracket, 400 for a single
order) replaced the width the text needed, so with a larger font the exits' "When" and the loss and gain figures were cut.
Both dialogs (Quick Trade's, the ticket's and the chart's) are now as wide as their text, up to the screen; then the long
lines wrap, and the text scrolls between the account strip and the countdown with the buttons, which stay in view. What
they say, their default button and their expiry are unchanged.

The owner's checklist on IB paper (the plan, QB4), reported by the owner on 2026-12-24: all passed but the held line and
SELL's count with the exits working, which is still to run (planned for 2026-12-28).
