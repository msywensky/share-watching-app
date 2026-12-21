# Handoff: bracket orders (2026-12-21, after B10)

Where the bracket work stands, for whoever picks it up next. The plan is `docs/bracket-orders-plan.md` (phases B0 to
B10), and its decisions are in `docs/decisions/0018-*`. Each phase has an "As built" note in the plan. `docs/STATUS.md`
has one row per phase.

## State

| Phase | State | Branch / PR |
|---|---|---|
| B0 plan, B1 stop orders, B2 service and journal, B3 IB, B4 Alpaca, B5 order lines | Merged into `main` | #82, #83, #85, #87, #88, #90 |
| B6 placing a bracket on the chart, B7 working brackets | Merged into `main` | #92 (with #93) |
| B8 hardening and the owner's paper check | Merged into `main` | #94 |
| B9 IB order conditions (the paper spike, then the groundwork) | Merged into `main` | #96 |
| B10 option brackets on the chart (IB) | Built and reviewed (code and trading safety; findings fixed) | `feat/bracket-b10` |

On B10 (Windows MSVC): the full `swa_tests` and `ntf_tests` pass. Every phase of the plan is built; what is left is the
owner's paper checks.

## Waiting on the owner

- **B3 paper check (IB).** Run the `[.ib-live]` bracket case and the B3 checklist in the plan, and put the results in 0018.
- **B4 paper check (Alpaca):**
  - D8 (can a held leg be replaced?);
  - the REST group fields;
  - the stream's leg events;
  - cancelling one order cancels all;
  - partial fills.

  Put the results in 0018. `bracket_leg_modify` stays false on Alpaca until D8 is answered.
- **B6 on paper.** Place a bracket from the chart on each broker.
- **B7 on paper.**
  - Drag a stop and a target on IB, with the switch on and off.
  - Cancel exits and Flatten on each broker.
  - The close warning on a trading day.
  - A decision: should a dragged line on a LIVE account always ask, whatever the switch says? Today the switch applies to
    paper and live alike; the prompt shows the LIVE badge.
- **B8 paper session.** The checklist is in 0018, "B8 paper session". It covers both brokers: place, modify, one exit
  filling, cancel, Flatten, a partial sale with the warning and then the flag, an exit cancelled outside the app, and D8.
  It also asks for the gallery's screenshots (`SWA_BRACKET_GALLERY=<dir>`).
- **Older builds.** Don't run a build from before B9 on a data folder with option brackets open: it would amend an exit
  without its condition (0018, "Older builds"). From B10 on, a build refuses placing and changing orders on a store newer
  than it knows (`store.newer`).
- **B10 paper check**, in regular hours: the checklist is in 0018, "B10 paper check". It places orders that fill, so the
  assistant asks before running anything. The questions: does IB send an exit when SPY crosses its level, which price
  fires it, and does IB still report the condition after it fired.
- **B9: conditions without market data.** The spike couldn't answer what IB does with a price condition on a stock the
  account has no real-time data for: SPY and NSRGY both had it. If some underlying lacks a subscription, run the spike
  with `SWA_IB_SPIKE_NODATA=<symbol>` (0018, "B9 paper spike"). Until then an option bracket is refused unless the app
  sees its underlying live from IB (`bracket.option.data`).
- **The netting.** It is not relaxed: B8 waits for the B3 and B4 partial-fill checks. If both brokers shrink the exits to
  a partial fill, `bracket_exit_hold` could count the filled part only, with tests.

## Known, not fixed

- **A leg replaced on Alpaca's dashboard.** Alpaca's replace makes a new order, which the app doesn't link to the
  bracket: the leg drops out of the bracket's lines and card. This depends on D8, and is in the paper checklist.
- **The flag can flicker.** After a partial sale under working exits, the positions may arrive before the sale's
  execution. Until the fill is in, the flag reads "Position 10, exits for 14". This is display only.
- **The open-position line and the Trades layer** both draw an open line on the same account (0016 O8). Whether one
  gives way is the owner's question in the checklist.
- **The flag plate's contrast.** In the light theme the flag is white ink on amber, as the tags are (about 2.9:1). The
  owner decides from the gallery whether the plates, and the tags, take dark ink.
- **A market entry with both exits gone** has no line to carry the flag; the card shows it.
- **A leg the broker never had** (an Unknown leg no reconcile names) keeps Flatten refused until the owner closes the
  position from the order ticket after checking at the broker. Nothing moves such a leg out of Unknown once the entry
  has filled.
- **A fired option exit's condition.** Whether IB still reports a condition after the exit fired is B10's paper
  question. If IB drops it, the order service reads the exit as "conditions changed outside" (it is Filled by then, so
  nothing is refused that matters, but the Orders panel says so).
- **A report that changes the type and the conditions together** takes only the type (B9's review). Amends are refused
  either way.
- **The "≈" prices** use today's time to expiry and the IV now: decay and a changed IV aren't modelled. They are
  display only.
- **The option position line.** A working option bracket draws no open-position line on the underlying's chart (its
  price is the option's). The card shows what it bought.
- **The Orders panel doesn't show a condition** in its rows; its Modify confirmation does ("When SPY ≥ 585.50 · last
  trade · regular hours only").
- **A live option exit's modify at the write** now skips the option-quote check, as validation does (`transmit_check`).
  No test covers it: live accounts need the owner's sign-off, and the rigs run paper.
- **An indicative option quote counts as real-time** (found in the market-entry review, 2026-12-21; it predates it). On
  a live IB account whose option chain comes from Alpaca's Basic plan, the indicative quote (streamed, not marked
  delayed, not the NBBO) passes the strict check of a live option market order: a single one, and now an option
  bracket's market entry. IB fills at the real ask, which the app never saw. Alpaca's own router refuses such an order
  (`market_order_feed_ok`); IB's has no such check. The fix: mark an indicative tick as not the NBBO (`OptionTick`,
  `QuoteSnapshot`), set by `AlpacaOptions` when its feed is indicative, and have the strict check refuse it.
- **The mouse wheel changes an order-type box** (Limit/Market, the exit type, the method) without a click, as a
  QComboBox does; the ticket floats over the chart, where the wheel zooms. The confirmation names the type and cautions
  a market entry, so nothing goes out unseen.
- **Exits whose conditions were changed in TWS** to another contract leave the underlying's chart (the app can't say what
  they watch); the card stays there by the option's root and says "a condition set in TWS".

## After B10

B10 is the plan's last phase. What it left (0018, "B10 as built"):
- `OptionExits` on `BracketDraft`, the `bracket.option.*` rules and `watched_price` (the live-data rule);
- the ticket's option mode (`BracketTicket::set_option_mode`, its own `OptionChainService` and a second `OrderFormCore`);
- `ui::option_iv` and `option_estimate` for the "≈" prices, and `ChartOrdersEnv::option_estimate` for working lines;
- `LineMove::trigger` and `line_symbol`: a working exit's line is its level, on the chart of the stock it watches;
- `UserStore::opened_version()` and the `store.newer` refusal; the user store at version 4;
- `OrderService::place_refusal`, which Flatten asks before cancelling; `IbOrderRouter::wrong_underlying` (an option's
  `underConId` against its exits' conditions);
- `QuoteSnapshot::quote_provider` and `MarketQuote::feed`, which the live-data rule reads;
- `DemoBroker::Options::conditional_exits`, for tests only.

If the paper check finds IB drops a fired exit's condition, the "conditions changed outside" rule needs a carve-out for
a Filled exit. If it finds IB fires on another price than the method sent, the confirmation's text and the decision need
updating.

## Conventions that bit us

- PRs go to the fork only: `gh pr create --repo msywensky/share-watching-app --base <base> ...`.
- Commit messages use Conventional Commit prefixes and end with the Co-Authored-By line.
- Every phase updates, in the same change:
  - STATUS;
  - RUNTIME_MODEL (runtime state);
  - `orm.json` (Setting keys or store changes);
  - the traceability doc;
  - the plan's "As built";
  - CLAUDE.md's test list (new test files).
- Each phase runs the `code-reviewer` and `trading-safety-reviewer` agents, then mutation-checks the key fixes.
  - When mutation-checking by editing files in place, write the restored file fresh. A restored old timestamp makes
    ninja skip the rebuild, and the binary keeps the mutation.
  - Quote Catch2 test names that contain an apostrophe carefully in the shell.
- Chart order-line tests need prices inside the bars' range (9.5 to 10.5 in the rigs): the lines never change the price
  scale, so a line outside the range has no tag to hit.
- The demo broker's test switches are in `DemoBroker::Options` (not `Faults`); B6 added `no_stop_bracket_entry`, B10
  `conditional_exits` (the demo then holds an order's condition on another contract, judged on its mid).
  `Faults` has the per-call ones: `bracket_lose_leg` makes a persistent Unknown leg, `delay_dispatch_ms` past the ops'
  deadline makes a later refusal, `cancel_outside` a cancel in TWS.
- The chart ticket's quantity starts at 1: a test that wants 10 sets `quantity_box()`.
- An Alpaca test reading the recorder right after a reconcile callback must wait: the hub delivers its updates queued.
- Catch2 splits a test spec at a comma: name such a test by a wildcard prefix.
- IB names an attached child's OCA group itself (seen on paper in B9). A modify must carry the group TWS reports:
  re-sending the app's own name is refused with 10326, and the order is left as it was. The router does this through
  `legs_`; a hand-written live test must do it too.
- The B9 spike needs regular hours only for what fires. On a weekend IB holds every order with warning 399, which is
  enough for acceptance, the OCA group, the read-back and a modify.
- The offscreen platform has no fonts: render a picture test with `QT_QPA_FONTDIR=C:\Windows\Fonts` to read it.
- A ticket row shown or hidden needs the layout activated before `adjustSize()`, or the grid is squeezed into the old
  height (`BracketTicket::show_mode`).
