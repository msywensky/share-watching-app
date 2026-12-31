# Plan: TP / SL on Quick Trade

Status: **Accepted by the owner, 2026-12-21**: T1 to T8 stand as recommended. Written 2026-12-21, checked against `main` at `6bb4f09` (B10
merged). **Revised the same day after an outside review** (see "Changed after review", at the end); T4 and T5 rested on
saved settings that don't exist and are corrected there. PR #99, merged 2026-12-21, adds the option bracket's market
entry this plan reuses. Phases are numbered **QB0 to QB6**. Decisions go in [`decisions/0020-quick-trade-tp-sl.md`](decisions/0020-quick-trade-tp-sl.md), which amends the
scope of 0017 (Quick Trade). It builds on:
- [`quick-trade-plan.md`](quick-trade-plan.md): the panel, Q0 to Q4, built;
- [`bracket-orders-plan.md`](bracket-orders-plan.md): brackets, and B10's IB option brackets, built;
- [`alpaca-bracket-orders-plan.md`](alpaca-bracket-orders-plan.md): Alpaca option brackets, AB0 to AB7, a draft, not
  started.

When a phase starts, `STATUS.md` changes in the same change.

Mockup: [`mockups/quicktrade-tpsl.html`](mockups/quicktrade-tpsl.html), design C.

## What it is

The Quick Trade panel on the option chain can buy an option with a take profit and a stop loss attached, as one bracket.
A switch turns TP / SL on. A dropdown beside it says what the two levels are:
- **Option price.** The levels are the option's own premium: sell at 6.30, stop at 3.15.
- **Stock price.** The levels are the underlying's price, as B10's option bracket does it: sell when AAA ≥ 102.50, stop
  when AAA ≤ 98.00. Each level shows "≈" the option's estimated price there.

The panel stays short, with no paragraphs of explanation. The detail is in the confirmation dialog, which every order
already goes through.

## Decided (owner, 2026-12-21)

| | |
|---|---|
| Design | Mockup C: the switch, then a dropdown **Option price / Stock price** to its right. With the switch off, the panel is as it is today. |
| Brokers | Both IB and Alpaca. |
| Text | Minimal: two rows for the levels, and one status line with risk and reward. No notes on the panel. |

## What each case sends

| Levels in | IB | Alpaca |
|---|---|---|
| **Stock price** | B10's option bracket: the entry buys the option; each exit sells it when the underlying's price meets a condition held at IB. **Built**; the panel only has to build the draft. | **Not offered.** Alpaca has no price conditions (0019). The dropdown item is greyed: "IB only". |
| **Option price** | **New:** an IB bracket on the option itself, like B3's stock brackets. The parent buys; the take profit is a limit sell at the target premium; the stop loss is a stop (or stop-limit) sell at the stop premium. Both children are attached to the parent in one OCA group. IB holds all three. | **AB's app-target bracket** (0019): the entry; once it fills, a stop at Alpaca; the target watched by the app. Needs AB3, AB4 and parts of AB6. |

## Design

### 1. The panel

- **The switch row**, under Type: "TP / SL", the switch, and the basis dropdown. The dropdown is hidden while the switch
  is off.
  - Each dropdown item is enabled only when the account's broker offers it (`option_bracket_modes`, part 3). A
    disabled item says why in a few words ("IB only").
  - With neither on offer, the switch is greyed and its tooltip says why.
- **Two rows while on: TP and SL.**
  - *Option price:* a premium box on the option's tick ladder, with − and + (`LadderSpinBox`, like Price), and the move
    from the entry beside it ("+50%", "−25%").
  - *Stock price:* "AAA ≥" or "AAA ≤" (a put swaps them), a level box on the trigger grid, and "≈ 6.10", B10's estimate
    (`ui::option_iv`, `ui::option_estimate`).
- **Starting levels** (T1). Option price: +50% and −25% of the entry price, snapped to the option's ticks. They come from
  Settings → Trading. Stock price: the underlying's levels at which the option's ≈ price equals those premiums, snapped
  to the trigger grid.
- **Following, per row.** Each row follows the entry price (and, for Stock price, the estimate) until that row is typed
  or stepped; the other row keeps following. A new contract or a new account makes both rows follow again.
- **Switching the basis** converts the levels through the same estimate (T2): 6.30 becomes ≈ AAA 102.70.
  - One snapshot converts both rows: the underlying's mid, the option's mid and the IV from them, taken at the switch.
  - Each converted level is snapped to the destination grid, then the rules are checked again; a level that fails shows
    as a refusal, as a typed one does. A premium stop never snaps to zero or below: one tick above it.
  - If either conversion fails (no IV, no estimate, a premium outside what the inverse can reach, as a put's can be),
    the basis stays as it was, both levels stay as typed, and the status line says why ("No estimate for AAA: no option
    quote"). Nothing is invented, swapped or reset.
  - Switching back with nothing typed and the same snapshot restores the levels exactly as they were: the panel keeps
    each basis's last levels until an edit or a new snapshot, so a round trip never drifts by rounding.
  - The ≈ estimate is display only. Stock-price levels can be typed with the estimate unavailable ("≈ —"): B10's rules
    and its broker-data check still decide, and the exits are Market (T5).
- **Buttons.**
  - BUY reads **BUY + TP/SL** while the switch is on.
  - SELL is off, with the tooltip "TP / SL is for buys. Turn it off to sell." A bracket buys to open (`bracket.option.side`).
- **Status line.**
  - Option price: "Risk $210 · Reward $420".
  - Stock price, or a market entry: "≈ Risk $260 · ≈ Reward $380".
  - Alpaca option price: the line adds "· TP watched by the app" ("· TP and SL watched by the app" with Alpaca's
    `stop_at = app`).
  - The figures are quantity × the contract's multiplier × the move from the entry reference: the Limit price, or for a
    market entry the current ask. A figure that can't be computed shows "—". "Risk" is the loss if the stop fills at its
    price; a stop can fill worse, or not at all, and the premium paid can be lost. The confirmation says so.
  - A refusal replaces it, in one line, and the box at fault turns red: "SL must be below the entry (4.20)".
  - The bracket's warnings have their own acknowledge boxes, as the buy's do. A tick for the plain buy never passes the
    bracket. An acknowledgement belongs to the account, the contract and the basis it was given for: a change of any of
    them clears it, so a warning ticked for IB-held exits never passes app-held ones.
- **Held line.** "2 contracts · 2 in TP/SL": the TP/SL part is the service's bracket hold (`bracket_exit_hold`, each
  bracket counted once, at its larger exit), never `position − available_to_close`, which also holds other sells and
  fills the positions haven't caught up with. Other working sells keep today's "· 1 in other sells". SELL's "available"
  falls by the exits' hold (to 0 only when they hold the whole position). To sell by hand, cancel the exits in the
  Orders dock; the contracts come back to "available" by the existing netting rule (once the cancels are confirmed and
  the positions are current), not when Cancel is pressed.
- **What is kept** (T3).
  - The switch and the basis are kept across contracts and saved with the window, as the Trade button is.
  - A new contract resets the levels to the starting levels.
  - A new account keeps the switch only if the broker offers the basis; otherwise it falls back to the basis on offer, or
    off.
- **Data for Stock price.** B10 needs two things a chart gives it, and the panel must get them with no chart open.
  - *The underlying live from the broker that holds the conditions* (`bracket.option.data`, `watched_price`). The chain
    already holds the underlying's quote (`OptionChainPanel::follow`), so no new hold is needed. If that quote comes
    from another provider, the refusal says to choose IB for live data in Settings → Brokers ("Use for"), not to open a
    chart; QB3 rewords `watched_price`'s "open the chart" text, which is wrong for both callers.
  - *The underlying's contract at IB*, which each exit's condition names (`bracket_draft` takes it). The panel resolves
    it as the chart ticket does, with a second `OrderFormCore` for the underlying beside the option's. It starts when
    Stock price is chosen on an IB account, restarts on a new account or underlying, and drops an answer for an older
    pair. Until it is in, BUY + TP/SL is off and the status line reads "Looking up AAA at IB…".
- **Keyboard and accidental sends.** Q2's rules carry over to the new boxes:
  - focus by click or Tab only, and the wheel ignored without focus;
  - Enter sends nothing;
  - BUY + TP/SL is never a default button.
- **Tab order.** Account, quantity, price, price mode, Limit, Market, switch, basis, TP, SL, BUY, SELL.

### 2. Sending

The rule is Q2's "Freezing the order", for a bracket:
1. When BUY + TP/SL is pressed, the panel builds **one** `orders::BracketDraft`: the entry from the panel as Q2 builds
   it, and the exits from the two rows.
2. `confirm_bracket` binds it.
3. `BracketConfirmDialog` shows the three rows, the cost, the loss at the stop, the gain at the target, and the
   cautions.
4. `submit_bracket` is given that confirmation.

The panel never rebuilds the draft after the dialog. As for a single order, a change of account or contract (another
strike or expiry of the same underlying included) while the dialog is open closes it with nothing transmitted. The panel
checks again after the dialog returns.

Frozen prices are not permission to send. The confirmed levels are what is sent, whatever the quote does meanwhile, but
`submit_bracket` validates again: a quote move that makes a confirmed level invalid (the stop now through the bid), an
expired confirmation, or a reconnect sends nothing, and the panel says why.

What the draft carries:
- **Stock price:** `BracketDraft::option` (`OptionExits`), built as the chart ticket builds it (`ui::bracket_draft`'s
  option part, moved into a helper the two forms share). The exits are Market (T5); the trigger method and the
  regular-hours flag come from Settings → Trading's saved bracket defaults.
- **Option price:** the new premium exits (part 3), with `target_price`, `stop_type`, `stop_price` and
  `stop_limit_price` on the option's ladder. The stop type is the new Settings → Trading field (T4, part 5).

### 3. Premium exits in the order path

Today an option entry must carry `OptionExits` (`bracket.option.exits`): an option bracket without its conditions is
refused at every step, because sent without them its exits would sell as soon as the entry fills. Premium exits add a
second, explicit kind.

- **`BracketDraft::exit_basis`.** `Own` (a stock's or an ETF's exits, today's), `Underlying` (B10) or `Premium` (new).
  - **Where it lives.** `BracketDraft::legs()` copies it into `market::OrderRequest::exit_basis` on all three legs of an
    option bracket. `request_to_json` writes it only on such a leg, as it does the trigger, so it is in each leg's hash
    (the confirmation binds it), in each leg's journal payload, and in the request restored from the journal. Stock legs
    don't carry it, and their payloads and hashes are as before.
  - `Underlying` requires `option` and triggers on both exits; `Premium` requires neither. Any mismatch is refused
    (`bracket.option.exits`), so a draft that lost its conditions can never pass as premium.
  - **Allowed shapes.** Anything else is refused at confirmation and at the router, and a group restored in any other
    shape is *inconsistent* (below).

    | Instrument | Basis | Broker mode | Entry | Take profit | Stop loss | Triggers | Exit plan |
    |---|---|---|---|---|---|---|---|
    | Stock | `Own` (no key) | — | B2's | Limit | Stop / StopLimit | none | none |
    | Option | `Underlying` | `Underlying` | buy, Limit / Market | Market / Limit | Market / Limit | both exits, not the entry | none |
    | Option | `Premium` | `Premium` | buy, Limit / Market | Limit | Stop / StopLimit | none | none |
    | Option | `Premium` | `PremiumAppTarget` | buy, Limit / Market | app-held | AB's stop | none | AB's `exit_plan` |

  - **Rows from before QB2.** An option bracket leg with no `exit_basis` key was written when only B10 could write one,
    so it reads as `Underlying`, and its group must then have triggers on both exits and none on the entry. The basis is
    never guessed from a trigger alone: a missing trigger never makes a leg `Premium`.
  - **Inconsistent groups** (unknown basis, legs that disagree, two exits without their triggers, a group with a leg
    missing): nothing is amended or re-sent, and the Orders dock says why. Cancel stays available on every leg.
  - **Amends dispatch on the stored basis.** Today's rule checks an option bracket's level order only when both exits
    have triggers (`OrderService`'s amend rule, B10), so a premium leg would skip it. QB2 makes it: `Underlying`, B10's
    checks as today; `Premium`, the premium price order (stop < entry < target, the filled rule as for stocks) and
    `entry_fill_stop_issues` for an entry still to fill; inconsistent, refused (`bracket.amend.shape`). If these aren't
    ready in QB2, Modify stays off for premium legs.
- **`BrokerCapabilities::option_bracket_modes`.** A set: `Underlying`, `Premium` (the broker holds both exits) and
  `PremiumAppTarget` (AB's app-held target). This replaces AB3's planned single `option_bracket_mode`, because IB offers
  two modes. Whichever of QB2 and AB3 lands first adds the set, and 0019 is pointed here.

  | Router | Modes |
  |---|---|
  | IB | `Underlying`, and `Premium` once QB1 confirms it |
  | Alpaca | `PremiumAppTarget` from AB4 |
  | Demo | `Premium` by default, so `--demo` shows the feature; the other two under test switches, as B10 does |

- **Rules for premium exits** (`OrderService::premium_bracket_issues`):
  - The entry is a buy to open, a limit or market order, in whole contracts.
  - The entry is refused while the account holds the option short, in any quantity (`bracket.option.short`). Today's
    "the entry must open" check uses `position_effect`, which calls a buy larger than the short Open: short 1, buy 2
    passes, and the exits, pinned Close, would then sell 2 and leave a new short. The rule applies to `Underlying`
    brackets too, which have the same gap.
  - The exits sell to close, pinned Close by rule, as every bracket's are.
  - The stop is a Stop or a StopLimit; the target is a Limit; both are on the option's tick ladder.
  - Price order, in premium: stop < entry < target. A market entry is checked at the ask (B10's estimate). The stop
    stays at least one tick above zero.
  - B2's side-of-market checks apply: a stop already through the bid would trigger as soon as the entry fills
    (`entry_fill_stop_issues`).
  - **A live account: the stop's quote.** A Stop sells at the market once triggered, so the check above needs the
    option's quote to the strict rule (`Strictness::Strict`: streaming, fresh within the market order's age limit,
    two-sided, not crossed) **and from the account's own broker, streaming now** (`quote_provider` is the broker and the
    feed status is live, as B10's `watched_price` asks of the underlying; an Alpaca indicative quote never counts for
    IB). Without it the bracket is refused. It runs at confirmation and again in `submit_bracket`.
  - **A live account: the write.** Between `submit_bracket` and the router's write, today's per-leg `transmit_check`
    exempts held exits, so a Limit entry with a held premium stop would be written on a quote that expired meanwhile.
    QB2 adds a group guard on the entry's check: the bid (and, for a market entry, the ask), copied at submit, must
    still be within the age limit when the entry is written, or none of the three legs is written. It checks the copy
    (the router never reads GUI-owned state, RUNTIME_MODEL) and never re-reads a newer quote; the side-of-market
    question was answered at submit. A lost broker connection changes the connection generation, which already refuses
    the write. A feed that stops while the connection stays (an IB data farm break) is treated as for a live market
    order today: the copy passes until it is older than the age limit, and no longer.
- **Warnings and notices** (each acknowledged where it is a warning):
  - `bracket.option.stop_quote`: "A stop on an option triggers on its quote: on a wide or thin quote it can trigger
    early and sell well below the stop." The wording is fixed once QB1 records what IB triggers on.
  - The existing `bracket.stoplimit` for a stop-limit.
  - A 0DTE notice (T6).
  - The confirmation of an option bracket (either basis) labels the stop's row **"Loss if filled at stop"**, not "Max
    loss at stop": the stop can fill worse or not at all. Its close caution gives the session's actual close from the
    calendar, an early close included, never a fixed 16:00.
- **IB router.**
  - `dispatch_bracket` takes an option bracket whose exits all carry the underlying condition (B10) or none
    (`Premium`), matching the op's basis; any other shape is refused.
  - Children are LMT and STP / STP LMT on the option, attached to the parent with transmit on the last write, as B3's.
    If the entry's check refuses at the write, none of the three is written.
  - Reading back an IB option order with no condition as a bracket leg: as B3's stock legs.
  - The modify path is B7's, for a premium leg (the Orders dock's Modify), under the amend rule above.
  - The app pins the exits Close, but the IB encoder writes its default `openClose` for every order: the app's flag is
    no proof that IB would refuse an exit that opens a short. The app's own rules (the short entry refused, the exits'
    hold) are what prevent it; QB1 records what IB does.
- **Alpaca and the app-target path.** For a `PremiumAppTarget` router, `submit_bracket` journals the entry with its exit
  plan, and AB3's `ExitPlanEngine` does the rest. Quick Trade adds no rule of its own there.
- **Journal and stores.**
  - No new table or column. `order_op.payload_json` gains `exit_basis` on option bracket legs; rows without it read as
    above (`Own` for a stock, `Underlying` for an option bracket leg from before QB2, if its group is consistent).
  - `orm.json` records the key and the three new Settings.
  - The downgrade guard (B10's `store.newer`) is bumped by QB2, through a no-schema migration in `src/store/stores.cpp`,
    so a build that doesn't know premium option brackets refuses trading on the store. **QB2 and AB3 never share a
    bump:** the guard compares only the version, and two builds at one version can't tell each other's payloads apart.
    Whichever lands second bumps again. Each bump extends the downgrade regression in `test_option_bracket.cpp`.

### 4. Where a placed bracket shows

- **Orders dock:** the bracket's three rows, as any bracket. On Alpaca, AB6's app-exit rows ("Target · app").
- **The underlying's chart:**
  - Stock price: B10's lines are drawn as today, when a chart of the underlying is open.
  - Option price: lines at the ≈ underlying level, labelled with the premium, come with AB5, for both brokers (T7).
    Until then, premium brackets show in the Orders dock and the portfolio only.
- **Quick Trade** shows nothing about working brackets except the held line. Modify and cancel stay in the Orders dock
  (0017, "Not in this plan").

### 5. Settings → Trading

- New: **Quick Trade TP / SL**, three fields, stored as `Setting`s. A missing, unreadable or out-of-range value falls
  back to its default, as `BracketDefaults::load` does.
  - Take profit: `quick_trade_tp_pct`, a whole percent of the entry price above it, 1 to 500, default 50.
  - Stop loss: `quick_trade_sl_pct`, a whole percent of the entry price below it, 1 to 95, default 25 (stored positive,
    shown as −25%).
  - Stop type: `quick_trade_stop_type`, `stop` (default) or `stop_limit`. Only the types QB1 verified on IB are offered;
    an unverified saved value falls back to one that is.
- Reused from the chart's saved bracket defaults: the stop-limit ticks (`bracket_stop_limit_ticks`), the trigger method
  and regular hours. There is no saved exit type or stop type today (the chart ticket's own dropdowns start at Market
  and Stop), so neither is reused.

## Open questions

Each had a recommendation. The owner accepted all eight as recommended on 2026-12-21.

- **T1. Starting levels.** +50% and −25% of the entry premium, set in Settings → Trading. Stock price starts at the
  matching underlying levels.
- **T2. Switching the basis.** Converts the current levels through the estimate, typed levels included. The
  alternative, resetting to the starting levels, loses what was typed.
- **T3. What is kept.** The switch and the basis are kept across contracts and restarts; the levels reset with a new
  contract.
- **T4. The premium stop's type.** Settings → Trading's bracket stop type (Stop today), with `bracket.option.stop_quote`.
  The panel has no stop-type control. *Corrected after review:* no saved stop type exists, so the field is new,
  `quick_trade_stop_type`, default Stop (part 5).
- **T5. Stock-price exits.** Market exits, the trigger method and regular hours from the chart ticket's defaults, as
  B10 places them. *Corrected after review:* no saved exit type exists; the exits are always Market, and the chart
  ticket's Limit exit isn't offered on the panel.
- **T6. 0DTE.** IB: allowed, with a notice that the exits end with the option at the close. Alpaca: AB's A3 (refused
  after 15:30 ET, a warning before).
- **T7. Premium brackets on the chart.** Orders dock only until AB5 draws premium exits on the underlying's chart.
- **T8. Order of work.** IB first (QB1 to QB4). Alpaca after AB3, AB4 and AB6's Orders dock rows and quit prompt (QB5
  and QB6).

## Phases

Each phase is one PR to the fork and passes `ctest -LE perf`. Each updates, in the same change: STATUS,
RUNTIME_MODEL, `orm.json`, traceability, the plan's "As built", and CLAUDE.md's test list. QB2, QB3 and QB5 also get
the `trading-safety-reviewer`, and their key fixes are mutation-checked. Work is split by agent: `infra-dev` QB2,
`ui-dev` QB3 and QB5's panel part, `qa` throughout.

### QB0. Documents

- This plan; decision 0020, with a pointer from 0017 and from 0019 (`option_bracket_modes`).
- The mockup, `docs/mockups/quicktrade-tpsl.html`.
- STATUS rows QB0 to QB6; a CLAUDE.md line for the plan.
- Done when the owner accepts T1 to T8: accepted 2026-12-21.

### QB1. IB paper spike: premium exits

**Closed 2026-12-24:** signed off by the owner from use; what stays unanswered is in 0020, "QB1 closed".

Needs the owner's go-ahead: it places paper orders. Regular hours. It can share a session with B10's paper check, whose
item 6 (a market parent) it also answers.

- A hidden `[.ib-live]` case in `tests/app/test_ibproto.cpp`, beside B9's spike: "a real paper TWS takes an option bracket with exits on its own
  price". It is run by its name only, never the whole hidden tag, and only against a paper port.
  - A far limit parent that never fills, with an LMT child and a **STP** child on the same option: accepted, held, read
    back as sent? Modify the held stop child; cancel the parent, so the children go.
  - The same with a **STP LMT** child. Each stop type is checked on its own for acceptance, activation and amend; a type
    not verified is not offered (`quick_trade_stop_type`), never swapped for the other silently.
  - A cheap option with a market parent: the children activate on the fill, and cancelling one leaves the other.
  - **Cleanup.** The case ends by cancelling every working order it placed and selling any position it bought
    (cancelling the children doesn't close a filled market parent), then checks that neither is left. If it can't, it
    fails loudly and says what is left.
- To record in 0020 (no prices or ids, per THIRD_PARTY_NOTICES "Market data"):
  - whether IB takes STP and STP LMT on the option as children;
  - what IB triggers an option stop on (its public order-type pages, and what TWS shows), and its default trigger method
    and session as TWS shows them on the child;
  - whether the stop is held natively or simulated by IB;
  - the regular-hours behaviour;
  - whether IB refuses an exit that would open a short, given the `openClose` the encoder writes;
  - **quantities**, as IB reports the children's state and remaining quantity after: a partial parent fill; a cancel of
    the parent's remainder; a partial exit fill; a full target fill and a full stop fill; a reconnect while they work.
    0018's B3 questions on partial fills are still open for stocks too. A partial fill can't be forced on paper; a case
    that didn't happen stays open, and a fake is never taken as IB's answer.
- If IB refuses a stop child on options, the phase stops and the plan comes back for review: the fallback is the
  app-watched stop of AB, for IB too.
- **If IB leaves the children larger than what the parent filled** (or QB1 can't tell), the plan comes back with a
  fail-closed rule for the owner to decide before QB2. The proposal: when an option bracket's entry ends partly filled,
  the app amends both exits down to the filled quantity, through the apply rule and journaled, as B2 cancels orphan
  exits; until it is confirmed, the Orders dock flags the bracket. The exits' hold already stops another app sell from
  overselling, but it can't shrink a child at IB.

### QB2. Premium exits in the order path (IB, demo)

No UI.

- `ExitBasis`, `exit_basis` on `BracketDraft` and on `OrderRequest` (its legs), in the payload and the hash, and
  `option_bracket_modes` in `src/market/broker.hpp`.
- `validate_bracket`: the basis checks, the allowed shapes and `premium_bracket_issues`, the short entry refused
  (`bracket.option.short`, both bases), the stop quote from the account's own broker.
- The group guard at the write; the amend rule dispatched on the stored basis; inconsistent groups found at replay.
- `IbOrderRouter::dispatch_bracket` takes the premium shape (`src/ib/ib_orders.cpp`); the read-back of its legs.
- `DemoBroker` offers `Premium` and triggers the stop from the option's quotes (`src/demo/demo_broker.*`).
- The downgrade guard bump (`src/store/stores.cpp`). `orm.json`.
- If QB1 found oversized children: the fail-closed rule the owner chose.
- Tests:
  - `[trading][bracket][option]` in `test_option_bracket.cpp`: each rule, a mismatched basis refused both ways, a basis
    changed after confirmation refused by the hash, the market entry, the short entry (short 1, buy 2) refused for both
    bases;
  - the stop's quote: refused at confirmation and at submit without a strict quote from the broker, or with one from
    another provider, or with the feed not streaming;
  - the group guard, over a fake router that holds the write: only the bid expires before the entry's write, and
    nothing is written; for Stop and StopLimit, a Limit and a Market entry; a reconnect while it waits writes nothing;
  - replay: a whole premium group and a whole B10 group from before QB2 come back with their basis; malformed groups
    (two exits without triggers, a trigger on one exit only, mixed bases, a leg missing) come back inconsistent, with
    Modify refused and Cancel allowed;
  - amends: the held stop, the entry still to fill, an active exit after a fill, each checked by its basis;
  - the downgrade regression for this bump, as `test_option_bracket.cpp`'s;
  - the IB fake (`test_ib_orders.cpp`): the three writes, transmit on the last, a mixed shape refused, nothing written
    when the entry's check refuses, the read-back;
  - a new section of `tests/app/broker_conformance.hpp`, "premium option bracket", over the demo broker and the IB
    fake.
- Mutation checks: the basis check, the price order, the router's shape rule, the group guard, the amend dispatch, the
  short entry rule.

As built (2026-12-21, `feat/quick-trade-tpsl-qb2`):

- Built before QB1 ran. IB's premium mode is behind `IbOrderRouter::set_premium_option_brackets`, off by default: until
  QB1 confirms IB takes and holds a stop child on an option, IB offers only `Underlying` and its router refuses a
  premium group. Tests turn it on. If QB1 finds oversized children, the fail-closed rule is added then.
- The demo broker offers `Premium` by default (`DemoBroker::Options::premium_option_brackets`), so `--demo` can show
  QB3's panel, and `Underlying` only under its B10 test switch.
- One shape rule, `market::bracket_shape_problem(entry, take_profit, stop_loss)`, is used by `validate_bracket` (a
  backstop, `bracket.shape`, said only when no other rule refused), by both routers' `dispatch_bracket`, by the amend
  rule and by `OrderService::bracket_problem`.
- The codes:
  - `bracket.option.exits`: the basis and the exits disagree, or nothing was said;
  - `bracket.options`: the broker doesn't offer that mode;
  - `bracket.option.short`: the account is short the option, or a sell of it that could open a short is working (not
    pinned Close, or from outside the app);
  - `bracket.option.fill`: a fill on the option the broker's positions don't show yet;
  - `bracket.option.quote`: live, the option's quote isn't the broker's own, streaming, and two-sided and fresh by the
    strict rule (`premium_quote_problem`), at confirmation, at submit, and on a change of the entry or the stop;
  - `bracket.option.stop_quote`: a warning on every premium bracket;
  - `bracket.stop.type`, `bracket.amend.shape` and `amend.basis`.

  The premium prices reuse the stock bracket's `bracket_price_issues` and its codes.
- **Changed by QB2's reviews: the stop is kept below the bid whatever the entry** (`premium_stop_bid_issues`,
  `stop_loss.stop.side`), at placement and on a change of the entry or the held stop. B2's rule asked it only of an
  entry that trades at once. An option entry resting inside the spread (a buy at 9.90 against 9.80 × 10.00) fills when
  the ask comes down to it, and the bid is then no higher than now unless the spread narrows: a stop between the bid and
  the entry would trigger as soon as it fills. Live on the strict bid, paper on the estimate. Once the entry has filled,
  an active stop's change has its own side-of-market check.
- The group guard is `OrderService::premium_write_check`, wrapped into the entry's `still_valid` on a live account. It
  reads only a copy of the option's quote taken at the submit: the bid, and the ask too for a market entry. A live
  change of the entry or the held stop while the entry hasn't filled carries the same guard (`OrderService::send`).
- A group that doesn't fit the shape rule is never changed, whatever the instrument (`bracket.amend.shape`).
- `BracketDraft::exit_basis` is said by the caller. The chart ticket's option mode says `Underlying`
  (`ui::bracket_draft`).
- The journal writes `exit_basis` only when it isn't `Own`, so stock payloads and their hashes are unchanged. An option
  bracket leg with no key reads as `Underlying`. A value this build doesn't know reads as `Unknown`, which is never
  sent and never changed.
- Left for QB3: the Orders dock's text for a group that doesn't fit together (`bracket_problem` is ready), the 0DTE
  notice, and a public accessor for `bracket_exit_hold` (the held line).
- Before IB's switch is turned on: QB1's answers recorded in 0020 and accepted, and the fail-closed rule if IB leaves
  the children larger than what the parent filled.

### QB3. The panel on IB (and demo)

- The switch, the basis dropdown, the two rows, the starting levels, following per row, the conversion, the status
  line, BUY + TP/SL, SELL off, the held line, the underlying's IB contract lookup. Files:
  `src/ui/quick_trade.{hpp,cpp}`.
- The shared draft helper moved out of `src/ui/chart_bracket.cpp`, which the chart ticket then uses unchanged.
- `market::underlying_for_price`, the inverse of the estimate, beside `implied_vol` in `src/market/black_scholes.*`
  (AB5 needs it too). It says when there is no answer rather than returning one out of range.
- `OrderService::watched_price`'s refusal text: how to choose the broker for live data, not "open the chart".
- Settings → Trading's three fields.
- The bracket's confirmation through `BracketConfirmDialog`, frozen at the press, with the abandon rule; "Loss if
  filled at stop" and the session's actual close for option brackets.
- Tests: a new `tests/app/test_quick_trade_tpsl.cpp` (`[quicktrade][tpsl]`).
  - Each basis, with a Limit and a Market entry, builds the draft the rows show, and what reaches the router equals it.
  - A benign quote move while the dialog is open: the router gets the confirmed levels. A move that makes a level
    invalid, or a reconnect: nothing is sent, and the reason shows.
  - The account, the underlying, or the strike or expiry of the same underlying changes while the dialog is open:
    nothing is transmitted.
  - A level on the wrong side: BUY off, the reason, the red box.
  - An Alpaca account: Stock price disabled; with neither mode, the switch greyed.
  - The conversion both ways, for a call and a put; no IV, a stale or missing quote, a premium the inverse can't reach:
    the basis and both levels stay, with the reason; a round trip with the same snapshot restores the levels exactly;
    tier boundaries on both grids; a premium stop that would snap to zero stays one tick above it; the quote moving
    while a level is typed.
  - Following: each row follows until typed, independently; a new contract resets both.
  - Stock price with no chart open: the lookup loading (BUY off), resolved, the quote from another provider (the
    refusal names the setting), a stale quote, and the account or underlying changing while the lookup is out (the old
    answer dropped).
  - Acknowledgements: a warning ticked, then the account, contract or basis changed: the tick is gone.
  - SELL off while on. The held line: one bracket partly filled, an unrelated working sell and free contracts in one
    position; "available" falls by the exits' hold, not to 0.
  - Risk and reward: the multiplier, a market entry at the ask, "—" when a figure can't be computed.
  - The confirmation: a 0DTE option and an early close.
  - Keyboard: Enter in each new box sends nothing; the wheel without focus changes nothing.
- Dark and light screenshots from a hidden `[.screenshot]` case, as B10's: a demo contract loaded, TP / SL on, Option
  price, then Stock price with the demo broker's `Underlying` test switch on.

As built (2026-12-22, `feat/quick-trade-tpsl-qb3`):

- **What each broker offers today.** The demo broker offers Option price (and Stock price only under its B10 test
  switch). IB offers both: the owner turned `set_premium_option_brackets` on in the app (`src/ib/ib_entry.cpp`,
  2026-12-22) before QB1's answers, to run QB1's spike and check Quick Trade's two bases in one paper session. The class
  default stays off, so the tests still check both states. Paper accounts only until QB1's answers are accepted
  (`set_premium_option_brackets_paper_only`; `bracket.options.paper` refuses it on a live account). Alpaca offers
  neither until QB5: the switch is greyed and says why.
- **The panel's state** (`src/ui/quick_trade.{hpp,cpp}`): what the owner chose (`tpsl_wanted_`, `basis_wanted_`, saved
  with the chain window as `tpsl: {on, basis}`) and what is on show (`basis_`, falling back to the other basis where the
  account's broker doesn't offer the chosen one). Each row is a value and whether it was typed; a row not typed follows
  the entry. The round trip keeps the last conversion (`kept_`: the levels before and after and the snapshot's two
  mids), and goes back to the levels as they were only when nothing was typed since and the mids are the same.
- **The conversion** reads one snapshot: the underlying's and the option's mids from the order service's quotes, the
  years to expiry from the calendar, the risk-free rate, and the IV from the option's mid. A row converted to Stock
  price is snapped to the trigger grid; to Option price, to the option's ladder and at least one tick. When it can't
  convert (a quote missing, no time to expiry, no IV, a premium no level gives), the basis and both levels stay and the
  status line says why. With nothing typed there is nothing to convert: the basis changes whatever the quotes, and
  following Stock price rows have no level (BUY off, the line saying why) until the quotes are live.
- **Stock price** uses B10's draft (`ui::option_bracket_draft` with `UnderlyingExits`), Market exits, and Settings →
  Trading's trigger method and regular-hours choice. The underlying's contract comes from a second `OrderFormCore`
  (`und_form_`), looked up once per broker and underlying; until it answers, BUY is off and the line says "Looking up
  AAA at …".
- **Option price** uses `PremiumExits`: a Limit take profit and a stop of Settings → Trading's type
  (`quick_trade_stop_type`); a stop-limit's limit is `bracket_stop_limit_ticks` below the stop.
- **The status line:** a ticked bracket warning gives way to "Risk · Reward" (its box stays, to be unticked); an
  outcome ("Bracket sent", "Bracket not sent: …") shows above it until a field changes. When the order service refuses
  at submit, the line names the rule that refused (a quote that moved through a level, positions not loaded on a new
  connection), not only "a check failed".
- **Acknowledgements** for the bracket are a set of their own (`acks_bracket_`), cleared when the switch, the basis,
  the contract or the account changes.
- **The held line** reads "N contracts · M in TP/SL · K in other sells" through `OrderService::bracket_exits_holding`,
  and SELL's "available" falls by the exits' hold.
- **The Orders dock:** a working leg of a group whose orders don't fit together (`bracket_problem`) reads "… · cancel
  only", with why in its tooltip, and Modify is off for it.
- **The confirmation** (`BracketConfirmDialog`): the premium how-text, "Loss if filled at stop" for every option
  bracket, and a close caution: for an option expiring that day, that it and its exits end at the close; otherwise that
  the three are Day orders ending at today's close; both with the session's actual close ("13:00 ET" on an early close)
  from `calendar_close`. The chart ticket's option brackets show the same.
- **Settings → Trading:** "Quick Trade TP starts at" (+1 to +500 %), "Quick Trade SL starts at" (−1 to −95 %) and
  "Quick Trade SL type" (Stop, Stop limit). A stored value out of range reads as the default.
- **`watched_price`'s refusal** now says to choose the broker for "Live stocks" in Settings → Brokers ("Use for").
- **Stop limit is offered before QB1 confirms it** (part 5 asks for only the types QB1 verifies). If QB1 finds IB
  doesn't hold a STP LMT child on an option, `QuickTradeTpslDefaults::stop_types` drops it.
- Changed by QB3's code and trading-safety reviews:
  - **Settings are read at a new contract and again at each press**, never on a refresh (each read is a query on the
    user store, behind the journal's writes). A stop type or trigger setting changed with a contract loaded is what the
    press uses, and a new warning it brings is acknowledged before anything is confirmed; the starting percentages wait
    for the next contract. The SL row's tooltip names the stop's type.
  - **The estimate reads live quotes only**, by the price-following rule (two-sided, streaming, not delayed, fresh). A
    stale or delayed quote gives no estimate: a conversion stays with the reason, Stock price's following rows have no
    level (BUY off), and the "≈" figures show "—".
  - **A failed lookup of the underlying is asked again** on the owner's next choice (a contract loaded, the switch
    turned on, the basis chosen) or on a new connection, never on a refresh.
  - **The status line:** a basis change that couldn't convert says why at once, below a refusal, until its cause clears
    (the quotes live again) or a field changes. The bracket's warning boxes show whenever there are warnings, under any
    message.
  - **BUY sends what it said:** a click when TP / SL's availability changed since the button was drawn sends nothing.
  - Turning TP / SL on or off clears the plain buy's and sell's acknowledgements too.
  - The dialog's countdown ends with the service's confirmation, on its clock (the chart ticket and the order ticket
    still count 30 s from the dialog, and the service refuses an expired one).
  - The Day-order caution outside a session says the exits end at the close of the session they work in.
  - In Stock price the "≈" notes are muted, as design C shows them.
- Changed after the owner's paper session (2026-12-22):
  - **The panel asks for the underlying's bid and ask** (`sync_underlying_quote`: `und_form_` holds the stock's
    `SnapshotTopic` with trades and quotes, as the option's own) while it is shown with a contract and TP / SL on. Nothing
    else on the chain asked for them (its underlying row takes trades only), so on IB the stock's bid went stale within
    seconds, and Stock price's check (`watched_price`, strict and fresh) turned BUY off with "The bid is older than 5 s".
  - **A row with no level is blank**, not a dash (`LadderSpinBox::set_blank_at_minimum`). Typed beside the dash, no
    digit made a number, so a click into the box couldn't type a level at all.

### QB4. IB polish and the owner's paper check

**Window and font checks done 2026-12-24** (0020, "QB4 as built"); the owner's checklist passed but for the held line and
SELL's count, still to run.

- Narrow window and font scaling with the two extra rows. Decision 0020 "as built", RUNTIME_MODEL (the panel's new
  state), traceability, USER_JOURNEYS, STATUS.
- The owner's checklist on IB paper, recorded in 0020:
  - an option-price bracket: the entry fills, both exits held, the target fills and the stop cancels;
  - another, where the stop triggers: on what price;
  - a stock-price bracket from Quick Trade with no chart open;
  - the held line, and SELL's count with the exits working;
  - restart TWS while a bracket works.

### QB5. The panel on Alpaca

Waits on AB0 accepted, AB3, AB4, and from AB6 the Orders dock's app-exit rows and stages, **Send exits again in the
Orders dock**, and the quit prompt: everything a bracket needs with no chart open. AB5's chart ticket isn't needed, but
its confirmation rows are (below).

- **The confirmation.** Today's `BracketConfirmDialog` says both exits go to the broker with the entry, and its button
  reads "Place 3 orders": false for an app-target bracket. Its app-target form (AB5's rows) is shared: whichever of AB5
  and QB5 comes first builds it, and Quick Trade never shows the IB wording for Alpaca. For both of Alpaca's stop
  settings (`stop_at = alpaca` and `app`) it says:
  - who holds or watches each exit, and when the stop can first exist (after the entry fills);
  - when the position has no protection (before the stop is acknowledged at Alpaca, with the app closed for an
    app-watched exit, after the close);
  - that protection resumes on its own only in the same session, after reconciliation and the normal write checks;
    the next session needs Send exits again and a new confirmation;
  - the button names what is placed now: "Place 1 order".
- **Status, not reassurance.** "TP watched by the app" is never shown as the position being protected: whether the stop
  is acknowledged at Alpaca is shown by the Orders dock's stages (AB6).
- Option price enabled for `PremiumAppTarget`, with AB's warnings in the confirmation (`bracket.app_target`,
  `bracket.app_stop`, `bracket.entry_unwatched`) and "· TP watched by the app" on the status line. Stock price stays
  disabled.
- **One exit owner.** The panel only builds and confirms the draft; AB3's `ExitPlanEngine` does everything after, with
  its own invariants. Closing the panel or the chain changes nothing for a working bracket.
- **Enablement** follows AB's own gate, not this phase's merge: Option price is offered on Alpaca only where AB offers
  `PremiumAppTarget` to the chart, and on the same conditions (AB7's safety and paper criteria).
- Tests over the demo broker's `PremiumAppTarget` (AB3) and the Alpaca fake (AB4), in `test_quick_trade_tpsl.cpp`: the
  confirmation's rows and button for both stop settings; no IB wording on Alpaca; the panel closed while the entry
  works, then the fill: the stop still goes out.

### QB6. Alpaca owner's paper check

Folded into AB7's session where it can be. From Quick Trade, with no chart of the underlying open:
- the stop appears at Alpaca on the fill;
- the target fires and sells: the stop is cancelled first, then the target placed, and the Orders dock shows each step;
- Quick Trade (and the chain) closed while the bracket works: the exits carry on;
- the real-time option feed lost while the target is watched: what the Orders dock says, and that nothing is sent on a
  stale quote;
- the app closed with a working entry that fills, so the stop goes out at reconnect;
- the close, and Send exits again from the Orders dock the next day, through a new confirmation.

## Risks

- **Day exits.** Every leg is Day, as for every bracket (0018). A position bought at 15:59 has no exits overnight. The
  confirmation's close caution and B7's warning apply.
- **Option stops on wide quotes** may trigger early and sell badly, worst with a Stop (market) on a thin contract.
  Warned at confirmation; QB1 records IB's trigger.
- **"≈" is an estimate.** With Stock price, the option can be worth less at the level than shown (time, implied
  volatility). The dialog and the status line mark it.
- **A faster way to a bracket.** Quick Trade reaches a three-order bracket in fewer steps than the chart. The
  confirmation stays mandatory, and the panel shows less than the chart's ticket, so the dialog carries the detail.
- **Alpaca:** AB's risks hold. The target fires only while the app runs, and an entry that fills with the app closed has
  no stop until it reconnects.
- **Partial fills at IB.** Until QB1 records what IB does with the children of a partly filled parent, a child may
  stay larger than the position; if it triggers, it can sell into a short. QB1's quantities and the fail-closed rule
  above answer it.

## Not in this plan

- TP / SL on a sell or a short option; TP / SL added to a position already held (OCO "Add exits"):
  the second is planned in [`add-exits-plan.md`](add-exits-plan.md) (decision 0024), with no link in Quick Trade.
- Stock price on Alpaca (an app-watched underlying level: AB's "Later").
- Trailing stops, GTC exits, one-click sending.
- Modifying or cancelling working exits from the panel.
- A stop-type control on the panel (T4).

## Verification

- **Build and tests (Windows MSVC):** `scripts\build-msvc.bat test`. **Linux:** `./buildlinux.sh test`, or
  `ctest --test-dir build --output-on-failure -LE perf`.
- **Tags per phase:** `swa_tests "[trading][bracket]"`, `"[option]"`, `"[conformance]"`, `"[ib][orders]"`,
  `"[quicktrade]"`, `"[quicktrade][tpsl]"`; `ntf_tests` unchanged.
- **Demo smoke:** `ShareWatchingApp --demo --option-chain --screenshot out.png --exit-after 10000` shows the chain only
  (no command line loads a contract into Quick Trade). The panel with TP / SL on, in each basis, dark and light, comes
  from QB3's hidden `[.screenshot]` case: `swa_tests "[.screenshot][quicktrade][tpsl]"`.
- **Paper:** QB1 with the owner's go-ahead, in regular hours; QB4 and QB6, the owner's checklists.
- **Reviews:** `code-reviewer` on every phase; `trading-safety-reviewer` on QB2, QB3 and QB5.

## Changed after review (2026-12-21)

An outside review of this plan, checked against the code, led to these changes. All are in the sections above.

- **The stop's quote at the write** (part 3): the per-leg check exempts held exits, so QB2 adds a group guard on the
  entry's write, and the stop's quote must come from the account's own broker, streaming.
- **The basis through replay and amends** (part 3): where `exit_basis` lives, a table of allowed shapes, rows from
  before QB2, inconsistent groups, and an amend rule that dispatches on the basis.
- **A short option position** (part 3): an entry against one is refused, for both bases; B10 had the same gap.
- **The downgrade guard**: QB2 and AB3 bump the version separately, never sharing one.
- **QB1** checks STP and STP LMT separately, records quantities after partial and full fills, `openClose`, and the
  default trigger; cleans up its position; and brings back a fail-closed rule if IB leaves children oversized.
- **T4 and T5** assumed saved stop and exit types that don't exist: a new `quick_trade_stop_type` field, and Market
  stock-price exits always. The percentage fields have units and ranges.
- **The panel**: the conversion's failures and rounding, following per row, the underlying's IB contract lookup (the
  chain already holds its quote), risk figures and "Loss if filled at stop", the held line from the service's bracket
  hold, acknowledgements scoped to the account, contract and basis, and sends refused after a confirmed level became
  invalid.
- **QB5** needs the app-target confirmation (shared with AB5), Send exits again in the Orders dock, and AB's enablement
  gate; QB6 adds the no-chart cases.
- PR #99 is merged, so the market entry is on `main`; the `[option]` tag; the screenshots come from a hidden test case.

Not taken: the review asked whether the write should re-read a newer quote. It doesn't: the router works on the copy
made at submit (RUNTIME_MODEL), and the side-of-market check ran at submit on the latest quote.
