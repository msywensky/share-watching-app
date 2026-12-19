# 0018: Bracket orders on the chart

Status: proposed (2026-12-16). The owner answered the scoping questions on 2026-12-16; the plan and its open questions D1 to
D8 await review. The plan and its phases B0 to B10 are in [`docs/bracket-orders-plan.md`](../bracket-orders-plan.md). The
mockup is [`docs/mockups/bracket-orders.html`](../mockups/bracket-orders.html).

## Context

Orders are single-leg limit and market orders, Day only (IB plan, Phase 8). Stop, stop-limit and bracket orders were
left for a later phase (`docs/ib-alpaca-trading-plan.md`, "Future phases"). The owner asked how a bracket would be entered
on a chart. A mockup followed, then the question of option brackets.

What the brokers document (checked 2026-12-16):

- **Alpaca** documents bracket, OCO and OTO order classes for equities. Its options pages show single orders only
  (market, limit, stop, stop-limit; day or GTC) and say nothing of order classes for options.
- **IB** builds a bracket from a parent and two attached children, sent with the transmit flag, and lists options among
  the products bracket orders support. IB orders can also carry conditions, including a price condition on another
  contract, which lets an option's exits trigger on the underlying's price at IB.

## Decisions (owner, 2026-12-16)

- **Scope.** Stock brackets on IB and Alpaca first. Then option brackets on IB only, with exits that trigger on the
  underlying's price and are held by IB. Exits held by the app were considered and **ruled out**: they would not work
  with the app closed. So there are no option brackets on Alpaca.
- **Entry point.** On the chart only: the right-click menu and a Bracket tool. The order ticket and Quick Trade stay
  single-order forms.
- **Starting target and stop.** ATR based: the stop 1 × ATR(14) of the chart's interval from the entry, the target
  2 × ATR. The multiples are in Settings → Trading.
- **Dragging a working line.** A Settings → Trading switch, default: ask before sending the modify.
- **Time in force.** Day for all three orders. GTC was offered and declined; the app warns before the close instead.
- **Stop leg.** Stop or stop-limit. No trailing stop.
- **Entry.** Limit, stop or market.
- **Live accounts.** The same gate as any order: trading on for the account and `live_signed_off=true`.

## Consequences

- Stop and stop-limit become order types of the whole order path (B1), not only of brackets.
- A bracket is three ordinary orders that share a `bracket_id` in their payload. No new table, column or
  `user_version`. Its state is derived from the three orders' states (RUNTIME_MODEL 2.1).
- The three ops are committed to the journal in one transaction before anything is sent, and written to the broker as
  one unit: IB transmits nothing until the last of the three is written, and Alpaca takes them as one request.
- The two exits are one OCO pair on every broker (an explicit OCA group on IB).
- Safety rules added after the plan's review (2026-12-16): a bracket's exits net once, conservatively, against other sells
  of the same position. The app cancels exits whose entry ended with nothing filled. A position reduced under working
  exits is warned about before a sell from the ticket and flagged after.
- The chart gains an order overlay built in `swa_ui`, as the Trades layer is (0016).
- Option brackets depend on a paper check (B9): whether IB accepts price conditions on attached orders. If it doesn't, the
  plan comes back for review.

## B1 as built (2026-12-16)

- Stop and stop-limit are `OrderType::Stop` and `StopLimit` with `OrderRequest::stop_price`. A router lists them in
  `BrokerCapabilities::order_types`. There is no separate `stop_orders` flag: the type list already says what a router
  takes.
- A stop is never held to the regular session. Its side of the market is checked: a buy stop above the ask, a sell
  stop below the bid.
  - **Live:** the check uses a strict quote, fresh and real-time within the live market order's age limit, and is
    refused without one. The order is refused at the write if the quote went stale.
  - **Paper:** the check uses the estimate, and a missing quote is only a notice.
- The Alpaca router refuses a live stop without the SIP or OPRA feed, as it does a live market order. A stop-limit
  isn't held to that.
- The order ticket doesn't place or modify stop types. Brackets on the chart are their way in (B6, B7).

## B3 paper check (owner, to fill in)

Run in regular hours, on a paper account: `SWA_IB_LIVE_PORT=<port> swa_tests "*takes a bracket*"`, then the checklist
in the plan's B3 by hand. Record here:

- **An untransmitted order.** What status TWS reports for one, and whether `reqAllOpenOrders` lists it. This decides
  whether the reconcile rule for an absent stop loss can act after a restart.
- **The OCA group.** Whether TWS keeps the app's group (type 2) on attached children, and what a partial target fill
  does to the stop.
- **The held exits after the entry:** (a) expires unfilled at the close, (b) is rejected at placement, (c) is
  cancelled from TWS.
- **A partial entry fill, then the entry's cancel:** do the exits shrink, stay at full size, or get cancelled? (D3, D4;
  decides whether B8 may relax the netting.)
- **The app's cancel of orphan exits racing TWS's own** (error 161 or 10147). It should show only as a notice.
- **The stop loss's trigger method** as TWS shows it on the attached stop (B3 keeps IB's default; see the plan's B3 note).

## B4 paper check (owner, to fill in)

On an Alpaca paper account, in regular hours, through the app once B6 or B7 can place a bracket, or with a test like
B3's: one share, far from the market. Record:

- **D8.** Can a `held` leg's `stop_price` or `limit_price` be replaced (`PATCH`), and can a live one after the entry
  fills? This decides `bracket_leg_modify`.
- **The fields.** Do the REST order objects (the POST reply, `GET /v2/orders`, `GET /v2/orders/{id}`) carry
  `group_id` and `group_role` on the entry and on each leg?
- **The stream.** Does trade_updates send events for the legs themselves, with `group_id` and `group_role`, and in
  what order relative to the entry's?
- **Cancel one, cancel all.** Cancel the take profit after the entry fills. Is the stop loss cancelled too, as
  documented? The app asks first (`bracket.cancel_all`).
- **The legs after the entry:** (a) expires unfilled at the close, (b) is rejected at placement, (c) is cancelled from
  the dashboard.
- **A partial entry fill, then the entry's cancel:** do the legs shrink, stay or get cancelled? (D3, D4.)
- **OCO on a fill**, and what a partial take-profit fill does to the stop loss.

## As built, B2 to B8 (2026-12-19)

Each phase's "As built" in the plan has the detail. The choices made while building, beyond the plan:

- **B2.** The exits net once per bracket, at the larger remaining quantity of the two, from the moment they are sent.
  B8 didn't relax this, because the partial-fill checks below aren't recorded yet.
- **B5 to B7.** The chart's lines, the card and Flatten are built from `OrderService`'s orders only. Flatten never sends
  the close: it opens the order ticket.
- **B8.** The seams between phases were reviewed end to end:
  - × on one exit is refused on the chart while the entry may still fill, and asked once it is done;
  - an exit gone while the entry works is flagged;
  - Flatten checks that it can close before it cancels anything;
  - a resolved Unknown order still counts as possibly filling, for every bracket safeguard;
  - an entry amended into the market has its stop checked as a new bracket's is;
  - on a live account, whether an entry fills at once is decided on a strict quote, and a live bracket without one is
    refused;
  - the placement messages say what was sent.

  Stock brackets are done, apart from the owner's paper session.

## B8 paper session (owner, to fill in)

On a paper account on each broker, in regular hours, one share far from the market where possible. Record what
happened against what the app showed:

- **IB and Alpaca, from the chart:**
  - place a bracket;
  - move the stop and the target (IB; on Alpaca, after D8);
  - let one exit fill and watch the other end (OCO);
  - cancel with the entry's ×;
  - Flatten a filled bracket;
  - with older shares of the symbol held, sell part from the order ticket under working exits: the refusal beyond what
    is free, then the warning within it;
  - sell part in TWS or on the dashboard: the flag "Position N, exits for M".
- **B7's items:**
  - the drag with the switch on and off;
  - Cancel exits on each broker; on Alpaca one cancel takes the group;
  - the close warning on a trading day;
  - the owner's answer: should a LIVE account always ask, whatever the switch says?
- **An exit gone while the entry works.** Cancel the stop in TWS (on Alpaca, from the dashboard) while the entry
  works: the take profit's line shows "Stop loss cancelled: the entry would fill with no stop", and the app cancels
  nothing.
- **D8 (Alpaca).** Can a leg be replaced? Also: a leg replaced on the dashboard makes a new order that the app doesn't
  link to the bracket. Record what the chart and the Orders panel show then.
- **The open-position line and the Trades layer** (0016 O8). With the Trades layer on the same account, both draw an
  open line. Should one give way?
- **The gallery.** `SWA_BRACKET_GALLERY=<dir> swa_tests "[.screenshot][gallery]"` writes the bracket's states in both
  themes, for review.
