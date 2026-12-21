# Plan: TP / SL on Quick Trade

Status: **Accepted by the owner, 2026-12-21**: T1 to T8 stand as recommended. Written 2026-12-21, checked against `main` at `6bb4f09` (B10
merged). PR #99, still open then, adds the option bracket's market entry this plan reuses. Phases are numbered **QB0
to QB6**. Decisions go in [`decisions/0020-quick-trade-tp-sl.md`](decisions/0020-quick-trade-tp-sl.md), which amends the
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
  to the trigger grid. Levels follow the entry price until a level is typed or stepped.
- **Switching the basis** converts the levels through the same estimate (T2): 6.30 becomes ≈ AAA 102.70.
- **Buttons.**
  - BUY reads **BUY + TP/SL** while the switch is on.
  - SELL is off, with the tooltip "TP / SL is for buys. Turn it off to sell." A bracket buys to open (`bracket.option.side`).
- **Status line.**
  - Option price: "Risk $210 · Reward $420".
  - Stock price, or a market entry: "≈ Risk $260 · ≈ Reward $380".
  - Alpaca option price: the line adds "· TP watched by the app".
  - A refusal replaces it, in one line, and the box at fault turns red: "SL must be below the entry (4.20)".
  - The bracket's warnings have their own acknowledge boxes, as the buy's do. A tick for the plain buy never passes the
    bracket.
- **Held line.** Exits hold back what they will sell, so SELL's "available" drops to 0 once the entry fills. The held
  line says so: "2 contracts · 2 in TP/SL". To sell by hand, cancel the exits in the Orders dock.
- **What is kept** (T3).
  - The switch and the basis are kept across contracts and saved with the window, as the Trade button is.
  - A new contract resets the levels to the starting levels.
  - A new account keeps the switch only if the broker offers the basis; otherwise it falls back to the basis on offer, or
    off.
- **Data for Stock price.** B10's data rule (`bracket.option.data`) needs the underlying live from the broker that
  holds the conditions. With no chart open, nothing may be streaming it. So while Stock price is chosen, the panel holds
  the underlying's quote itself, as it holds the option's.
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

The panel never rebuilds the draft after the dialog. As for a single order, a change of account or contract while the
dialog is open closes it with nothing transmitted. The panel checks again after the dialog returns.

What the draft carries:
- **Stock price:** `BracketDraft::option` (`OptionExits`), built as the chart ticket builds it (`ui::bracket_draft`'s
  option part, moved into a helper the two forms share). The exit type, trigger method and regular-hours flag come from
  Settings → Trading's bracket defaults (T5).
- **Option price:** the new premium exits (part 3), with `target_price`, `stop_type`, `stop_price` and
  `stop_limit_price` on the option's ladder. The stop type is Settings → Trading's (T4).

### 3. Premium exits in the order path

Today an option entry must carry `OptionExits` (`bracket.option.exits`): an option bracket without its conditions is
refused at every step, because sent without them its exits would sell as soon as the entry fills. Premium exits add a
second, explicit kind.

- **`BracketDraft::exit_basis`.** `Own` (a stock's or an ETF's exits, today's), `Underlying` (B10) or `Premium` (new).
  - It is bound by the confirmation's hash and written in each leg's journal payload.
  - `Underlying` requires `option` and triggers on both exits; `Premium` requires neither. Any mismatch is refused
    (`bracket.option.exits`), so a draft that lost its conditions can never pass as premium.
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
  - The exits sell to close, pinned Close by rule, as every bracket's are.
  - The stop is a Stop or a StopLimit; the target is a Limit; both are on the option's tick ladder.
  - Price order, in premium: stop < entry < target. A market entry is checked at the ask (B10's estimate). The stop
    stays at least one tick above zero.
  - B2's side-of-market checks apply: a stop already through the bid would trigger as soon as the entry fills
    (`entry_fill_stop_issues`).
  - A live account: a stop on an option needs a fresh real-time quote at confirmation and at the write, as a market
    order does (the OPRA rule). A Stop sells at the market once triggered.
- **Warnings and notices** (each acknowledged where it is a warning):
  - `bracket.option.stop_quote`: "A stop on an option triggers on its quote: on a wide or thin quote it can trigger
    early and sell well below the stop." The wording is fixed once QB1 records what IB triggers on.
  - The existing `bracket.stoplimit` for a stop-limit.
  - A 0DTE notice (T6).
- **IB router.**
  - `dispatch_bracket` takes an option bracket whose exits all carry the underlying condition (B10) or none
    (`Premium`), matching the op's basis; any other shape is refused.
  - Children are LMT and STP / STP LMT on the option, attached to the parent with transmit on the last write, as B3's.
  - Reading back an IB option order with no condition as a bracket leg: as B3's stock legs.
  - The modify path is B7's, for a premium leg (the Orders dock's Modify).
- **Alpaca and the app-target path.** For a `PremiumAppTarget` router, `submit_bracket` journals the entry with its exit
  plan, and AB3's `ExitPlanEngine` does the rest. Quick Trade adds no rule of its own there.
- **Journal and stores.**
  - No new table or column. `order_op.payload_json` gains `exit_basis`; rows without it read as `Own` for a stock,
    `Underlying` for an option leg with a trigger.
  - `orm.json` records the key and the two new Settings.
  - The downgrade guard (B10's `store.newer`) is bumped once, through a no-schema migration in `src/store/stores.cpp`, so
    a build that doesn't know premium option brackets refuses trading on the store. AB3 shares the bump if it lands
    first.

### 4. Where a placed bracket shows

- **Orders dock:** the bracket's three rows, as any bracket. On Alpaca, AB6's app-exit rows ("Target · app").
- **The underlying's chart:**
  - Stock price: B10's lines are drawn as today, when a chart of the underlying is open.
  - Option price: lines at the ≈ underlying level, labelled with the premium, come with AB5, for both brokers (T7).
    Until then, premium brackets show in the Orders dock and the portfolio only.
- **Quick Trade** shows nothing about working brackets except the held line. Modify and cancel stay in the Orders dock
  (0017, "Not in this plan").

### 5. Settings → Trading

- New: **Quick Trade TP / SL**, two fields: take profit +50% and stop loss −25% of the entry price. Stored as `Setting`
  `quick_trade_tp_pct` and `quick_trade_sl_pct`; out-of-range values fall back to the defaults, as `BracketDefaults::load`
  does.
- Reused from the chart's bracket defaults: the stop type and stop-limit ticks, the trigger method and regular hours,
  and the exit type for stock-price exits.

## Open questions

Each had a recommendation. The owner accepted all eight as recommended on 2026-12-21.

- **T1. Starting levels.** +50% and −25% of the entry premium, set in Settings → Trading. Stock price starts at the
  matching underlying levels.
- **T2. Switching the basis.** Converts the current levels through the estimate, typed levels included. The
  alternative, resetting to the starting levels, loses what was typed.
- **T3. What is kept.** The switch and the basis are kept across contracts and restarts; the levels reset with a new
  contract.
- **T4. The premium stop's type.** Settings → Trading's bracket stop type (Stop today), with `bracket.option.stop_quote`.
  The panel has no stop-type control.
- **T5. Stock-price exits.** Market exits, the trigger method and regular hours from the chart ticket's defaults, as
  B10 places them.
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

Needs the owner's go-ahead: it places paper orders. Regular hours. It can share a session with B10's paper check, whose
item 6 (a market parent) it also answers.

- A hidden `[.ib-live]` case in `tests/app/test_ibproto.cpp`, beside B9's spike: "a real paper TWS takes an option bracket with exits on its own
  price".
  - A far limit parent that never fills, with an LMT child and a STP child on the same option: accepted, held, read
    back as sent? Modify the held stop child; cancel the parent, so the children go.
  - A cheap option with a market parent: the children activate on the fill, and cancelling one leaves the other.
- To record in 0020 (no prices or ids, per THIRD_PARTY_NOTICES "Market data"):
  - whether IB takes STP and STP LMT on the option as children;
  - what IB triggers an option stop on (its public order-type pages, and what TWS shows);
  - whether the stop is held natively or simulated by IB;
  - the regular-hours behaviour.
- If IB refuses a stop child on options, the phase stops and the plan comes back for review: the fallback is the
  app-watched stop of AB, for IB too.

### QB2. Premium exits in the order path (IB, demo)

No UI.

- `ExitBasis`, `exit_basis` on `BracketDraft` and in the hash, and `option_bracket_modes` in `src/market/broker.hpp`.
- `validate_bracket`: the basis checks and `premium_bracket_issues`. `submit_bracket` writes the basis into each leg's
  payload.
- `IbOrderRouter::dispatch_bracket` takes the premium shape (`src/ib/ib_orders.cpp`); the read-back of its legs.
- `DemoBroker` offers `Premium` and triggers the stop from the option's quotes (`src/demo/demo_broker.*`).
- The downgrade guard bump (`src/store/stores.cpp`). `orm.json`.
- Tests:
  - `[trading][bracket][options]` in `test_option_bracket.cpp`: each rule, a mismatched basis refused both ways, the
    live quote at confirmation and at the write, the market entry;
  - the IB fake (`test_ib_orders.cpp`): the three writes, transmit on the last, a mixed shape refused, the read-back;
  - a new section of `tests/app/broker_conformance.hpp`, "premium option bracket", over the demo broker and the IB
    fake.
- Mutation checks: the basis check, the price order, the router's shape rule.

### QB3. The panel on IB (and demo)

- The switch, the basis dropdown, the two rows, the starting levels, the conversion, the status line, BUY + TP/SL, SELL
  off, the held line, the underlying's quote hold. Files: `src/ui/quick_trade.{hpp,cpp}`.
- The shared draft helper moved out of `src/ui/chart_bracket.cpp`, which the chart ticket then uses unchanged.
- `market::underlying_for_price`, the inverse of the estimate, beside `implied_vol` in `src/market/black_scholes.*`
  (AB5 needs it too).
- Settings → Trading's two fields.
- The bracket's confirmation through `BracketConfirmDialog`, frozen at the press, with the abandon rule.
- Tests: a new `tests/app/test_quick_trade_tpsl.cpp` (`[quicktrade][tpsl]`).
  - Each basis builds the draft the rows show, and what reaches the router equals it.
  - The quote moves while the dialog is open: the router gets the confirmed levels.
  - The account or the underlying changes while the dialog is open: nothing is transmitted.
  - A level on the wrong side: BUY off, the reason, the red box.
  - An Alpaca account: Stock price disabled; with neither mode, the switch greyed.
  - The conversion both ways; levels following the entry until typed; a new contract resets them.
  - SELL off while on; the held line once the entry fills.
  - Keyboard: Enter in each new box sends nothing; the wheel without focus changes nothing.
- Dark and light screenshots.

### QB4. IB polish and the owner's paper check

- Narrow window and font scaling with the two extra rows. Decision 0020 "as built", RUNTIME_MODEL (the panel's new
  state), traceability, USER_JOURNEYS, STATUS.
- The owner's checklist on IB paper, recorded in 0020:
  - an option-price bracket: the entry fills, both exits held, the target fills and the stop cancels;
  - another, where the stop triggers: on what price;
  - a stock-price bracket from Quick Trade with no chart open;
  - the held line, and SELL's count with the exits working;
  - restart TWS while a bracket works.

### QB5. The panel on Alpaca

Waits on AB0 accepted, AB3, AB4, and AB6's Orders dock rows and quit prompt. AB5's chart ticket isn't needed.

- Option price enabled for `PremiumAppTarget`, with AB's warnings in the confirmation (`bracket.app_target`,
  `bracket.app_stop`, `bracket.entry_unwatched`) and "· TP watched by the app" on the status line. Stock price stays
  disabled.
- Tests over the demo broker's `PremiumAppTarget` (AB3) and the Alpaca fake (AB4), in `test_quick_trade_tpsl.cpp`.

### QB6. Alpaca owner's paper check

Folded into AB7's session where it can be. From Quick Trade:
- the stop appears at Alpaca on the fill;
- the target fires and sells;
- the app closed with a working entry that fills, so the stop goes out at reconnect;
- the close, and Send exits again the next day.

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

## Not in this plan

- TP / SL on a sell or a short option; TP / SL added to a position already held (OCO "Add exits").
- Stock price on Alpaca (an app-watched underlying level: AB's "Later").
- Trailing stops, GTC exits, one-click sending.
- Modifying or cancelling working exits from the panel.
- A stop-type control on the panel (T4).

## Verification

- **Build and tests (Windows MSVC):** `scripts\build-msvc.bat test`. **Linux:** `./buildlinux.sh test`, or
  `ctest --test-dir build --output-on-failure -LE perf`.
- **Tags per phase:** `swa_tests "[trading][bracket]"`, `"[option]"`, `"[conformance]"`, `"[ib][orders]"`,
  `"[quicktrade]"`, `"[quicktrade][tpsl]"`; `ntf_tests` unchanged.
- **Demo smoke:** `ShareWatchingApp --demo --option-chain --screenshot out.png --exit-after 10000`, with a contract loaded
  and TP / SL on, in each basis, dark and light.
- **Paper:** QB1 with the owner's go-ahead, in regular hours; QB4 and QB6, the owner's checklists.
- **Reviews:** `code-reviewer` on every phase; `trading-safety-reviewer` on QB2, QB3 and QB5.
