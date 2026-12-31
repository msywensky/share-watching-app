# 0018: Bracket orders on the chart

Status: accepted (2026-12-16, with the plan's merge in #82: D1 to D8 stand as recommended). B1 to B10 are built and merged
(#83 to #98, 2026-12-17 to 2026-12-21); the owner's paper checks are open (`docs/STATUS.md`). Proposed 2026-12-16, after the
owner answered the scoping questions that day. The plan and its phases B0 to B10 are in [`docs/bracket-orders-plan.md`](../bracket-orders-plan.md). The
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
  with the app closed. So there are no option brackets on Alpaca. *Amended 2026-12-21 by
  [0019](0019-alpaca-option-brackets.md): the owner asked for Alpaca option brackets with the stop held by Alpaca and
  the target watched by the app.*
- **Entry point.** On the chart only: the right-click menu and a Bracket tool. The order ticket and Quick Trade stay
  single-order forms.
- **Starting target and stop.** ATR based: the stop 1 × ATR(14) of the chart's interval from the entry, the target
  2 × ATR. The multiples are in Settings → Trading.
- **Dragging a working line.** A Settings → Trading switch, default: ask before sending the modify.
- **Time in force.** Day for all three orders. GTC was offered and declined; the app warns before the close instead.
  *[0024](0024-add-exits.md) (2026-12-29) plans adding exits to a position already held, so also the next day.*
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
  plan comes back for review. It does: see "B9 paper spike" below.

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

**Seen on IB paper, 2026-12-22 (the owner's QB3 session):** cancelling one exit cancels the other. An option bracket
(market entry of 10, filled; a limit take profit and a stop on the option's own price) had its take profit cancelled
from the Orders dock: the app sent one cancel, and TWS reported the stop Cancelled 0.06 s later, then the take profit.
The exits are one OCA group and the entry isn't in it, so B8's assumption that one cancel takes one order on IB was
wrong. The IB router now says `exit_cancel_cancels_other`: the dock's and the chart's notice says both exits go and the
entry stays. Flatten needed no change: TWS's answer to a cancel of an order it already cancelled (161 or 10148) comes
back as a refused change (`on_warning`), not a refused send, and Flatten already waits through that for each leg to end;
a cancel that really doesn't go out still stops it. Whether TWS also cancels the other exit while the entry is still
working is for QB1's spike and the B3 checklist; the notice says it is expected, and the conformance fake doesn't assume it.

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
- **Fixed 2026-12-31: an exit changed after the other has filled in part.** A change sends the quantity again, and the
  broker's report that it lowered this exit may not have arrived, so the change could put it back to its full size. It is
  now refused (`close.over`) while the exit has more left than the bracket still has to close: what the entry bought or may
  still buy, less what both exits sold. That uses the bracket's own fills, not the positions, which lag and include other
  orders. If the broker never lowers the exit, it can only be cancelled. Stock and option brackets.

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

## B9 paper spike (2026-12-19)

Run by the assistant at the owner's go-ahead, on the owner's IB Gateway (paper, a DU account, port 4002, server version 178),
with `SWA_IB_LIVE_PORT=4002 swa_tests "a real paper TWS takes an option bracket whose exits wait for the underlying's price"`.
It was a Saturday: IB held every order, with warning 399 ("will not be placed at the exchange until 2026-12-21 09:30:00
US/Eastern"). Each bracket:
- **Entry:** a limit buy of one deep in-the-money SPY call (the highest strike at most 90% of the last close, the first
  expiry a week or more out) at $0.05, sent untransmitted.
- **Exits:** two option orders, each with one price condition on SPY, at +50% and -50% of the close. Both were attached
  to the entry, in one OCA group (type 2), and the stop's write transmitted the bracket.
- **Ending:** the entry's cancel.

Every bracket the spike placed ended with all three legs Cancelled. (The repo records no prices, contracts or ids from
the runs: THIRD_PARTY_NOTICES, "Market data".)

| Question | On paper |
|---|---|
| Does IB take a price condition on an attached child? | **Yes.** Both exits were PreSubmitted under the entry. The only message was 399 (market closed) |
| Do the children stay one OCA group? | **Yes.** IB put both in one group, but named it itself (a nine-digit number), replacing the name sent |
| Are the conditions read back as sent? | **Yes:** the conjunction (`a`), above or below, the price, the underlying's conId, `SMART`, the trigger method, `conditionsIgnoreRth` and `conditionsCancelOrder`. The connection read every openOrder frame (it closes on one it can't read), which confirms `ib_async` 2.1.0's layout for price conditions |
| Are completed orders read too? | **Yes.** After the runs, `[.ib-live]` "a real paper TWS previews an order and answers the order queries" asked for the completed orders (a what-if preview, no order). It read the spike's 18 cancelled exits through their price conditions to the end of each frame, with no unread conditions, and the connection stayed open |
| Exit types and trigger methods | Accepted: a market exit and a limit exit; methods 0 (IB's default), 2 (last) and 8 (midpoint); conditions also judged outside regular hours |
| Can a held exit's condition be moved? | **Yes,** when the modify carries the parent and the OCA group TWS reports. The router has done that since B3 (`legs_`, from openOrder). Re-sent with the app's own group name, the modify was refused with 10326 "OCA group revision is not allowed", and the order kept its condition |
| Does the entry's cancel take the exits? | Yes, all three |
| What happens without real-time data for the watched stock? | **Not answered:** SPY and NSRGY (OTC) both had real-time data on this account (reqMktData, real-time only, no error). IB took NSRGY's conditions as it took SPY's |

Not answered on a weekend:
- whether and when an exit fires;
- which price (last or midpoint) IB uses then;
- what it does without data.

Those are B10's paper check, in regular hours.

**The caveat, and the rule it sets for B10.** IB evaluates a price condition on its own servers. The spike could not show
what IB does when the account has no real-time data for the watched contract. So B10 takes the plan's cautious branch:
it refuses an option bracket whose underlying the app can't see live from IB (a real-time stream, not delayed), so a
bracket that can't fire never looks healthy. If the owner's account lacks a subscription for some underlying, a paper
run with `SWA_IB_SPIKE_NODATA=<that symbol>` answers the question.

**The OCA group's name.** IB names an attached child's OCA group itself. Nothing in the app finds a bracket's legs by the
group's name, and a modify carries what TWS reports. Whether IB renames a **stock** bracket's group too was not checked:
B3's paper test now prints which name TWS reports.

## B9 as built (2026-12-19)

- **The wire.** `ibproto::PriceCondition`. `encode_place_order` writes the conditions after `randomizePrice`: the count,
  then each condition, then `conditionsIgnoreRth` and `conditionsCancelOrder` (the last two only when there are any).
  `decode_open_order` and `decode_completed_order` read price conditions in full and keep reading the frame after them.
  A condition of any other kind (time, margin, ...) still skips the rest of the frame, as every condition did before
  (`conditions_unread`), because only the price layout is confirmed on paper.
- **The model.** `market::PriceTrigger` holds the watched contract (its broker ref), at-or-above or at-or-below, the
  price, the method (`Last` or `Midpoint`) and regular hours only. It is on `OrderRequest::trigger` and, as the broker
  reports it, on `OrderDetails::trigger`. `OrderDetails::conditions_unread` marks conditions the app can't represent.
  `BrokerCapabilities::conditional_exits` is true on IB only.
- **The routers.** `op_problem`, the check every router makes at the front and at the write, refuses a place or amend
  that carries a trigger unless the router passes `conditional_exits`. It also refuses an incomplete trigger, with no
  contract or no price. Alpaca and the demo broker refuse triggers without a change of their own, and so will a new
  router. IB:
  - writes the trigger as one price condition: on `SMART`, method 2 or 8, `conditionsIgnoreRth` from the regular-hours
    flag;
  - re-sends it with every modify (a modify without it would drop it);
  - refuses an order whose trigger has no IB conId, a bracket with such a leg whole, and its preview.

  Read back, one price condition on `SMART` by method 2 or 8 that sends the order is the app's kind of condition. Anything
  else is "Has conditions the app doesn't read".
- **The order service.**
  - A trigger is taken only on an option bracket's exit, on a broker with `conditional_exits` (`trigger.broker`,
    `trigger.where`, `trigger.incomplete`). Option brackets are still refused (`bracket.options`), so no order carries
    one before B10.
  - An amend may move the trigger's level and nothing else of it (`amend.trigger`), and a moved level is a change (no
    `amend.nochange`).
  - An app order whose conditions differ in shape at the broker is changed outside the app, and the app no longer
    amends it (`TrackedOrder::conditions_outside`): a trigger added, removed or redirected in TWS, or conditions the app
    can't read. Live, after a restart (from the journal) and from a reconcile alike. A cancel still works. Before B9, an
    amend from the app would have re-sent such an order without its conditions.
  - A level alone that differs is taken from the broker, as a limit price is.
- **The journal.** The request's `trigger` is in `order_op.payload_json` only when present, so every other payload and
  its hash are unchanged. It is bound by the confirmation's hash. A trigger that can't be read in full is kept present
  but incomplete, so nothing sends the order without it. A status event's `raw_json` records the reported `trigger`, or
  `conditions: "unread"`. No schema change.
- **After the reviews.** The code review and the trading-safety review found one bug that matters:
  - **The bug:** a report that changed only an order's conditions was dropped as a repeat (`is_echo`) once the order
    was Working. A condition changed in TWS was missed until a restart, and the next drag from the app would have
    re-sent the old one.
  - **Now:** `is_echo` compares the trigger, and conditions it can't read count until the order is marked. The order
    key (`order_key`, which the write's still-valid check reads) holds the trigger and both outside flags.
  - **A second gate in IB's router:** it keeps each own order's conditions as TWS last reported them (`conditions_`),
    and at the write it refuses a modify whose conditions differ in shape from them. That covers a change in TWS
    between the order service's check and the write.
  - **Other hardening:**
    - `params_for` returns nothing when it can't write a trigger, and every caller refuses then, so nothing can drop one.
    - A watched contract's ref must be IB's conId exactly as IB writes it back.
    - A condition at a level of 0 or below isn't the app's.
    - Taking the broker's conditions keeps the app's names for the watched contract.
- **A B3 bug found by B9's tests.**
  - **The race:** the order service took a reconcile's answer as soon as the router gave it. The router's reports
    reach the service through the hub, one queued step later, so the answer could overtake reports TWS had sent before
    it.
  - **The effect:** an orphan check (B3) that ran in that gap took an exit TWS had listed for one that never reached
    it, and cancelled the bracket. That could happen after a restart, with a working stock bracket whose exits are
    held under their entry.
  - **The fix:** the answer is now applied one queued turn later (`OrderService::reconciled`), after every report
    published before it.
- **Older builds.** A build from before B9 doesn't read the request's `trigger`, and has no "conditions changed outside"
  rule. On a data folder where B10 placed option brackets, such a build could amend an exit without its condition, and
  IB would then send it as soon as its entry fills. The journal's `user_version` doesn't protect against this: B9 changed
  no schema, and the stores open a newer version anyway. The rule: **don't run a build from before B9 on a data folder
  with option brackets open.** B10 should make a build refuse trading on an orders store newer than it knows.
- **Not in B9: the settings.** The plan put "the trigger method and regular-hours setting" in B9. They are fields of the
  trigger, bound by the confirmation, and their Settings → Trading fields come with B10's ticket, the first thing that
  fills them in. Proposed defaults: the last price (what the chart draws) and regular hours only.

## B10 as built (2026-12-21)

- **What an option bracket is.** A buy-to-open of one option at a limit or at the market, with two exits on the same
  contract. The chart's direction picks the right: a buy bracket buys a call (it gains as the underlying rises), a sell
  bracket buys a put. The menu and the ticket say Call and Put for that, never Sell, which with options reads as writing
  one (since 2026-12-21). A short option bracket isn't offered (`bracket.option.side`), and the entry is a limit or a
  market order (`bracket.option.entry`; a stop entry is refused). So the exits sell what the entry bought, and are
  pinned Close.
- **A market entry** (since 2026-12-21; until then the entry was always a limit, and the owner asked for Market too):
  - it has a market order's own checks: `market.session` (the regular session only), and on a live account
    `market.quote` and the transmit check (a fresh real-time quote on the option, at confirmation and again when the
    router writes it);
  - an option with no ask is a highlighted notice (`bracket.option.ask`): on paper the estimate falls back to the mid or
    the last, so nothing else would say it;
  - the ticket reckons it at the option's ask now ("≈ Cost"; the entry's box, greyed, shows the ask, or "—" with none),
    and the confirmation cautions that it buys at the ask when it arrives, whatever it is then;
  - IB's report of a working MKT order reads no limit from its `lmtPrice` (TWS can send 0 there), so a card or an
    exit's P&L never starts from 0.
- **The exits.** `orders::OptionExits` on `BracketDraft` holds:
  - the underlying and its broker identity (IB's conId);
  - the method (`Last`, the default, or `Midpoint`) and regular hours only (default on);
  - the target's and the stop's levels;
  - the exit type (`Market`, the default, or `Limit`) and each limit.

  `BracketDraft::legs()` clears any trigger on the entry and gives each exit its own. The target waits for at-or-above
  on a call and at-or-below on a put, and the stop the other way.
- **Levels on a grid.** A level is the underlying's price on the US stock grid (`market::trigger_increment`: a cent from
  $1, a hundredth of a cent below). The ticket and a dragged line snap to it (`snap_trigger`), and the service refuses a
  level off it (`*.trigger.tick`). So IB never rounds a level, and an amend lands on the level sent.
- **The data rule** (the spike's caveat). The order service refuses an option bracket unless it sees the underlying live
  from the broker that watches it (`bracket.option.data`, `OrderService::watched_price`). That means all of:
  - the bid and ask come from the router's broker (`"ib"` for both), and for the last-trade method the last trade does
    too: `QuoteSnapshot` keeps each source (`quote_provider`, `provider`);
  - it isn't delayed, and the broker's feed status for the symbol, when it published one, is streaming (not offline after
    a lost connection, off or a snapshot);
  - it has a strict two-sided quote from the stream, no older than the live-order limit (Settings → Trading, 1 to 15 s,
    default 5), never the portfolio's display freshness (up to 10 minutes).

  The same rule applies to a moved level and to an entry amended before it fills (`trigger.data`).
- **Not already reached.** A level the underlying has reached would fire the exit as soon as the entry fills. Each level
  is judged against the watched price, the last trade and the mid alike, whichever is worse, and for the last-trade
  method against the bid and the ask too, since the next print can be at either (`bracket.option.target`/`stop`,
  `trigger.side` on a move). An entry amended before it fills is checked against its
  exits' levels again (`take_profit.trigger.*`, `stop_loss.trigger.*`).
- **Warnings and notices.**
  - Limit exits are a warning (`bracket.option.limit`): the option may trade below the limit, and the position then has
    no exit.
  - Exits judged outside regular hours are a notice (`bracket.option.hours`).
  - A market exit's risk (it sells at the bid, whatever it is) is a caution in the confirmation.
- **The "≈" prices** are display only. Black-Scholes is run at the option's implied volatility from its mid now, with
  the underlying at each level and at today's time to expiry (`ui::option_iv`, `option_estimate`). They feed the ticket
  (beside each level, and its summary), a held exit's tag and the confirmation's loss and gain, marked "≈" and
  "estimated". A draft's lines have no tags since 2026-12-21 (the plan's B6 As built). Nothing on the order path reads
  them. A limit exit's limit starts at its estimate in the ticket; the owner sees it, can type another, and confirms it.
- **Market exits with a trigger** skip the market-order session and quote checks, at validation and at the write
  (`transmit_check`): they become market orders only when the level is reached, at a time the app doesn't know.
- **The live-data check is broker-neutral.** It compares the quote's provider with the router's id. A future broker with
  `conditional_exits` would need its live data to carry the same id.
- **ETFs.** `validate_bracket` and IB's `dispatch_bracket` refused anything but `InstrumentKind::Stock`, and the Nasdaq
  Trader files mark SPY as an ETF. So a stock bracket on SPY was refused from B2 to B9. Both now take Stock and ETF (and
  options with their exits' triggers).
- **The store's version.**
  - The user store goes to version 4: an empty migration that marks a store B10 has opened.
  - `UserStore` keeps the version it opened (`opened_version()`). The order service refuses placing and amending orders
    when that version is newer than the build knows (`store.newer`). Cancelling still works.
  - Builds from B10 on therefore won't amend an option exit they can't read. Builds from B9 back don't have the guard:
    the rule "don't run a build from before B9 on a data folder with option brackets open" stands for them.
- **The journal** is unchanged. An option bracket's exits carry their trigger in `order_op.payload_json`, as B9 made
  them. `OrderService::current_request` now remaps the trigger's instrument id by symbol, as it does the order's.
- **The demo broker** holds conditions only under a test switch (`DemoBroker::Options::conditional_exits`). It judges the
  condition on the underlying's mid, re-sends it with a modify, and reports it back. The demo in the app keeps it off:
  option brackets stay an IB feature.
- **From the reviews** (code and trading safety, 2026-12-21):
  - IB's router refuses an option order whose condition watches another conId than the option's own underlying, as IB
    names it (`underConId` from the contract details; `IbOrderRouter::wrong_underlying`), at a bracket's send and at a
    modify. Unknown underlying: refused too.
  - Flatten refuses before cancelling anything when the close couldn't be placed (`OrderService::place_refusal`: trading
    off, `store.newer`, live not signed off). Cancelling the exits first would leave the position with none.
  - The single-order confirmation (a modify from the Orders panel) shows an order's condition: "When SPY ≥ 585.50 · last
    trade · regular hours only".
  - An order whose condition the app can't name (changed in TWS to another contract, an outside order's) is drawn at its
    own price on its own chart, as before B10. An option bracket's card stays on its underlying's chart by the option's
    root, its exit rows saying "a condition set in TWS".
  - The ticket: a quote tick no longer writes into a box being typed in; a typed level updates its "≈" price at once;
    each limit exit's limit is chosen on its own; the contract stays as confirmed while the dialog is open (the chain is
    read again after it); the ticket's own chain follows the app's when Settings → Brokers changes the chain provider, so
    it never holds a provider that was destroyed.
  - A level is written with as many places as the grid has (four below $1), so no text rounds what is sent.
  - The store's opened version is the one `migrate()` read, so the guard and the migrations can't see different values.

## B10 paper check (owner, to fill in)

**Seen on IB paper, 2026-12-22 (the owner's QB3 session, option brackets on SPCX placed from Quick Trade on Stock
price):** item 1 holds: one bracket's take profit fired when SPCX reached its level and TWS cancelled the stop; another's
stop fired and TWS cancelled the take profit. Item 4 found a bug: a drag of the stop was refused ("older than 5 s")
while the chart's bars moved. The chart's live demand asked for trades only, so once Quick Trade moved on nothing asked
IB for SPCX's bid and ask, and the order service's strict quote went stale. The chart now asks for them while it draws
the app's orders or a bracket draft (`ChartWindow::orders_need_quotes_`). The option chain's demand for the underlying is
trades only too; Quick Trade asks for the underlying's quotes itself while it shows a contract.

**Seen on IB paper, 2026-12-24 (the owner, an option bracket on QQQ placed from Quick Trade):** with the entry filled and
the exits working, IB rejected each further buy of the same option (error 201, "Cannot have open orders on both sides of
the same US Option contract"), exits on the underlying's price included. So a position with a bracket can't be added to on
the same contract while its exits are open. Quick Trade had said only "Order sent", and the Orders window listed the order
as Cancelled. Now:
- The order service warns before such an order is sent (`option.one_side`, where the broker has
  `BrokerCapabilities::option_one_side`: IB). It is a warning, to be acknowledged, not a refusal: the rule is IB's and may
  change. Exits still held for an unfilled entry don't count, since IB takes them beside that entry. Alpaca isn't marked:
  whether it refuses the same hasn't been seen.
- A completed order IB reports as "Rejected by System" is Rejected, with IB's reason, not Cancelled. So an exit rejected
  while its entry works now also cancels the rest of the bracket (the rule for a rejected exit, B2). Orders already in the
  journal as Cancelled stay so.
- The form the order was sent from (Quick Trade, the ticket, the chart for its bracket) says the rejection and the reason.
- The Orders window shows an order's status and reason in every column's tooltip, not only Status.

In regular hours, on IB paper (the assistant asks before placing anything):
1. An option bracket on SPY from its chart (IB live data for SPY), with the levels a few cents either side of SPY. Does IB
   send an exit when SPY crosses its level, and does the other exit cancel?
2. Which price fires it: compare the method sent (last or midpoint) with SPY's prints at the time.
3. After an exit fired, does IB still report its condition on the order? If not, every fired exit reads as "conditions
   changed outside", and that needs a rule.
4. Drag a level on the chart while the entry is held, and after it fills; the modify lands on the level sent.
5. If some underlying lacks a real-time subscription: what IB does with a condition on it (B9's open question,
   `SWA_IB_SPIKE_NODATA`).
6. A bracket with a **market** entry (added 2026-12-21): does IB take the market parent with its two conditional
   children, fill the entry, and hold the exits as with a limit entry? B9's spike used a limit parent that never filled,
   so neither a MKT parent nor children activating on the parent's fill has been seen on IB. Note what TWS reports as the
   MKT parent's `lmtPrice`.
