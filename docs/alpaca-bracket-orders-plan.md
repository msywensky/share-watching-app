# Plan: Alpaca bracket orders, stocks finished and options added

Status: **Draft for the owner's review, 2026-12-21.** Written 2026-12-21, checked against `main` at `ce8d615`. Phases are
numbered **AB0 to AB7**. Decisions go in [`decisions/0019-alpaca-option-brackets.md`](decisions/0019-alpaca-option-brackets.md),
which amends the scope of 0018 ([`decisions/0018-bracket-orders.md`](decisions/0018-bracket-orders.md)). It builds on the
stock bracket work in [`bracket-orders-plan.md`](bracket-orders-plan.md) (B0 to B10). When a phase starts, `STATUS.md`
changes in the same change.

## Why

- **Stocks.** Alpaca stock brackets are built and merged (B4 #88, chart B5 to B8 #90 to #94). Four gaps remain:
  - A leg can't be dragged: `bracket_leg_modify = false` on Alpaca until the owner's D8 paper check
    (`AlpacaOrderRouter::capabilities`, `src/alpaca/alpaca_trading.cpp`).
  - A stop entry is refused (`bracket_entry_types` = limit or market).
  - A leg replaced on Alpaca's dashboard drops out of the bracket (`handoff-bracket-orders.md`, "Known, not fixed").
  - Outside Alpaca brackets are netted at both exits (B4, "Not done").
  - None of the B4 or B8 paper checks has been run.
- **Options.** Decision 0018 (2026-12-16) ruled out option brackets on Alpaca. Alpaca's Create Order reference (checked
  2026-12-21; page dated 2026-12-07) still gives options only `order_class` simple or `mleg`. That means no bracket, OCO
  or OTO for options, and no price conditions. Single-leg options do take `stop` and `stop_limit`, with `day` or `gtc`.
- **The owner's request (2026-12-21).** Alpaca option brackets where:
  - **Alpaca holds the stop** and the **app watches the target**;
  - whether the stop is held at Alpaca is a choice in **Settings → Brokers → Alpaca**;
  - every order is **Day**: the app offers to send the exits again the next session and never re-sends on its own;
  - there is **no OCO "Add exits" action**.
- **Outcome:**
  - Alpaca stock brackets are complete: legs drag, a stop entry if Alpaca takes it, dashboard replaces stay linked.
  - Alpaca option brackets are placed from the underlying's chart.
  - The position is protected at Alpaca whenever the app is closed after the entry filled. The target fires only while
    the app runs, and the app says so wherever the bracket is shown.

## Decided (owner, 2026-12-21)

| | |
|---|---|
| Option design | The entry is one Alpaca option order. Once it fills, the app sends a sell-to-close **stop or stop-limit on the option's own price**, and Alpaca holds it. The **app watches the target**. When the target is reached, the app cancels the stop and then sends a limit sell at the target. |
| Stop setting | Alpaca broker field `option_bracket_stop`, stored as `broker_alpaca_option_bracket_stop`. Choices: `alpaca` (default; held by Alpaca, works with the app closed) or `app` (watched by the app like the target; nothing protects the position with the app closed, and the confirmation says so). It is read at confirmation and bound into the bracket, so a later change never alters a working bracket. |
| Time in force | Day for every order. At the close the stop expires at Alpaca and the app stops watching the target. The next session, the card and the Orders dock offer **Send exits again**, which opens a new confirmation. Nothing is re-sent without it. |
| Stock OCO | Not in this plan (moved to "Later"). |
| Unchanged from 0018 | Chart-only entry point (0020 adds Quick Trade for option brackets: QB5 in `quick-trade-tpsl-plan.md`); ATR-based starting exits; drag asks first (Settings switch); stop or stop-limit stop leg, no trailing stop; live accounts use the same gate as any order. |

## What Alpaca documents (checked 2026-12-21)

Documented (Create Order reference, Options trading, Orders at Alpaca):
- Options take the `simple` and `mleg` classes only. They take stop and stop-limit (single-leg only), `day` or `gtc`,
  and no extended hours.
- `group_id` is shared by a bracket's orders, "including its legs and any replacement orders". `group_role` is entry,
  take_profit or stop_loss.
- Bracket replacement "is supported to update limit_price and stop_price" (Orders at Alpaca). OTO replacement is "not
  supported yet".
- Stock brackets take no extended hours, use day or gtc, and need the stop at least $0.01 from the base price.

Not documented, so the AB1 spike checks them on paper:
- D8: whether a **held** leg can be replaced, and whether the PATCH goes to the leg's id.
- Whether a PATCH may set a leg's `client_order_id`.
- Whether a bracket takes a **stop entry**.
- Whether a **second sell-to-close beyond the position** is refused for options, as it is for stocks ("insufficient
  qty"), and with what code. The design assumes it is refused, so only one exit can wait at Alpaca at a time.
- Whether an option `stop` and `stop_limit` sell-to-close is accepted, and what Alpaca triggers it on: the last trade or
  the quote.
- What a PATCH of an option stop's quantity and stop price does.
- What happens to an option stop at the close (`alpaca-trading-plan.md`, Still open 11).

## Design

### 1. Stocks, finishing what B4 left

- **Leg modify (D8).** If AB1 confirms it:
  - Set `bracket_leg_modify = true` on Alpaca.
  - A leg amend is a PATCH by the leg's Alpaca id, carrying the app's new `client_order_id` (`amend_body`), so the
    replacement is recognisably the app's.
  - The replacement keeps `group_id` (documented). `annotate` / `groups_` map it by group and role to the amend's new
    exit ref, and `exit_refs_` follows it.
  - In `OrderService`:
    - `amend_draft` keeps `bracket_id`, `bracket_role` and `parent_ref` on the replacing op;
    - `bracket_leg` already follows a replace chain;
    - B8's "exit gone" flag and `bracket_exit_hold` must treat a Replaced exit that has a successor as live, not gone;
    - the orphan rule must not cancel on it.
  - B7's grips then appear by capability, with no UI change.
- **A leg replaced on the dashboard.**
  - The replacement carries the bracket's `group_id` and role but Alpaca's client id.
  - The router publishes it as the app's leg of that role: app-owned, with `replaces` set to the old leg.
  - The service takes it as the bracket's live leg, marked `changed_outside`: no amend from the app, but × works.
  - The leg stays on the chart and card instead of dropping out.
- **Stop entry.** Only if AB1 shows Alpaca takes it: add `Stop` (and `StopLimit` if accepted) to
  `bracket_entry_types`. B1's live SIP rule already covers a live stop entry.
- **Outside brackets net once.** `bracket_exit_hold`'s outside-order branch groups exits by `OrderDetails::group_id`
  and counts each group once, at the larger remaining quantity of the two (B4, "Not done").
- **The netting.** It stays as B2 made it until the owner records partial-fill behaviour (B4 paper check).

### 2. Alpaca option brackets ("app-target brackets")

**Shape.**
- Placed from the underlying's chart; charts never open an option (`ChartWindow::set_instrument`).
- A buy bracket buys to open a **call**, a sell bracket buys to open a **put**. These are long options only: an exit
  can never open a short.
- The entry is a limit or market order, whole contracts, Day, `position_intent` buy_to_open.
- Exits are always sell_to_close, priced in the option's premium on its tick ladder.
- Price rule: stop < entry < target, in premium. The stop stays at least one tick above zero.

**The exit plan, not three orders.** Exits held by the app aren't orders at Alpaca, so they aren't recorded as
`order_op` rows until they are sent:
- `submit_bracket` journals the entry op **only**. Its `payload_json` carries `exit_plan`: mode `app_target`; `stop_at`
  alpaca or app; the target limit; the stop's type, stop and limit; the plan's session date. The plan is bound by the
  confirmation's hash.
- Every exit the app later sends is an **ordinary Place op**: journaled before dispatch (the normal crash gate), with
  `bracket_id`, its role, `parent_ref`, `app_exit: true`, `plan_hash`, and a local `order_event` giving the reason (for
  example "entry filled 2", or "target reached at 3.42 bid").
- Each plan change is a local `order_event` on the entry with `raw_json.exit_plan` and its own confirmation hash: a
  dragged target, a stop not yet sent, disarm, Send exits again. This follows the precedent of B2's automatic cancel,
  which is journaled with no confirmation.
- No new table or column.

**Owner: `trading::ExitPlanEngine`** (new, `src/trading/exit_plans.{hpp,cpp}`, inside `swa_trading`, owned by
`OrderService`, GUI thread):
- It holds the plans (bracket id → plan), rebuilt from the journal at load: the entry's payload, then the latest plan
  event.
- The **stage is derived** from the bracket's orders, never stored:
  - waiting for the entry;
  - protected (stop at Alpaca, target watched);
  - target firing (the stop's cancel is out);
  - target working (limit sell sent);
  - done;
  - exits ended at the close;
  - hands off (changed outside).
- It acts only through `OrderService`'s internal place, cancel and amend path. The one apply rule is unchanged: the
  engine never writes order state.

**Safety invariants**, each a test and each in the trading-safety review:
1. A bracket has at most **one** exit open at the broker (stop or target). None is sent while another exit of the
   bracket is open, pending cancel or replace, or Unknown (resolved or not).
2. An exit's quantity is the smallest of:
   - what the bracket holds (entry fills − exit fills);
   - the broker's position in the contract, complete for this connection and as of the bracket's last fill
     (`positions_as_of`);
   - `available_without_exits` with this bracket excluded.

   If that is 0, nothing is sent.
3. Exits are Close (sell_to_close) by rule. `submit` refuses one whose effect would not pin Close. Alpaca's position
   check is the backstop.
4. At the write, every app exit passes the normal gates: trading on for the account, live signed off, the connection's
   generation, and the OPRA rule for a live market or stop order (`live_feed_problem`). The **confirmation's generation
   is not required**, because a stop may go out hours later or after a restart. The binding is instead account, paper
   flag, `plan_hash` and contract. 0019 records this exception, and it is the safety review's main item.
5. Hands off on any outside change. If the stop is cancelled or replaced on the dashboard, the position is sold
   elsewhere, or an outside order closes the contract:
   - the plan stops acting;
   - it is flagged ("Stop cancelled outside the app: the position has no stop. The app won't send it again.");
   - nothing is re-sent.
6. Turning trading off for the account disarms the target. A stop already at Alpaca stays.

**Triggers** (app-watched exits):
- **Target:** the option's **bid ≥ target** on a **strict** quote (fresh, real-time, within
  `market_quote_max_age_s`), held for 1 s.
- **App-held stop** (`stop_at = app`): the bid ≤ stop on the first strict quote. A Stop sends a market sell-to-close
  (live needs OPRA); a StopLimit sends a limit at its limit.
- Regular hours only.
- Without a strict quote nothing fires. The line, card and dock say "Target not watched: no real-time quote".
- **Market data.** The engine subscribes to the contract's `OptionTickTopic` with a new pinned hub demand
  (`hub::ExitWatchDemand`, quotes channel, `src/hub/hub.hpp`). It is the first demand not from a visible widget;
  RUNTIME_MODEL and 0019 record it. The quote may come from any live provider that streams the option in real time.
  Alpaca Basic's indicative feed doesn't count. So if Alpaca is moved to Basic (STATUS, Phase 9) and IB isn't the live
  provider for options, confirmation refuses an app-target bracket (`exit_watch.quote`).

**Target fire sequence:**
1. The condition holds. The engine journals "target reached" and cancels the stop: an ordinary cancel op, reason
   recorded.
2. It waits until the stop is final.
   - If the stop filled, the target is dropped.
   - If it partly filled, only the rest is sold.
3. It waits until the positions are as of the last fill, then sends a **limit sell at the target price** for what
   remains.
4. If that limit hasn't filled within 10 s and the bid is back below the target, the engine cancels it. Once the cancel
   is final, it sends the stop again at its level, returning to "protected".
5. The gap with no stop lasts from step 1 to step 3. The price is then at the target, far from the stop. Risks states
   this.

**Partial entry fills.** At the first fill the stop goes out for the filled quantity. Later fills resize it by replace
(PATCH qty), coalesced over 1 s. The old stop protects while it is pending replace. (Open question A1.)

**Restart.**
- After the first complete reconcile, and once positions are complete and as of the last fill, the engine re-derives
  each plan's stage.
- If the plan is for today, before the close, the bracket holds contracts and no exit is open, it sends the stop. This
  is the "entry filled while the app was closed" case.
- If the target condition holds at that moment, it runs the fire sequence instead.
- An app exit that died between journal and write comes back Unknown and is resolved by the normal lookup. Invariant 1
  stops a second send meanwhile.

**Day.**
- From 15 minutes before the calendar's close, B7's warning applies: "SPY 585C exits end at 16:00 ET: the stop expires
  at Alpaca and the app stops watching the target."
- At the close the plan is "ended".
- The next session, **Send exits again** on the card and in the Orders dock opens the confirmation. Levels are
  editable; the hash is new, as is the session date. Nothing is sent without it.
- Expiry day: 0DTE contracts are refused after 15:30 ET (Alpaca refuses opening them then) and get a warning before
  15:30. (Open question A3.)

**Confirmation warnings** (each acknowledged, `Issue::Warning`):
- `bracket.app_target`: "Alpaca holds only the stop. The app watches the target, which fires only while the app is
  running."
- `bracket.app_stop` (stop_at = app): "Nothing protects this position while the app is closed."
- `bracket.entry_unwatched`: for a resting entry, "If the entry fills while the app is closed, the stop goes out when
  the app next connects."
- The existing stop-limit gap warning.

**Quit prompt.** When the app closes with an armed app-target bracket, it asks first. For a resting entry with no stop
yet, it offers "Cancel the entry and quit", "Quit" and "Stay".

**Netting.** From submit, the plan counts once in `bracket_exit_hold` at the entry's quantity, then at what the bracket
holds, until it is done or hands off. This is the same conservative rule as B2.

### 3. The chart (shared with B10's option ticket)

- **Menu.** "Buy call bracket…" and "Buy put bracket…" on a stock chart, when the chip's router offers option brackets
  (new `BrokerCapabilities::option_bracket_mode`: `None`, `Conditions` (IB, B10) or `AppTarget` (Alpaca, demo)).
  `ChartWindow::bracket_allowed` gains the option path.
- **Ticket.**
  - Contract picker from `OptionChainService`: expiry, and the strike nearest the market.
  - Quantity in contracts.
  - Entry limit or market, in premium.
  - Target and stop in premium, each with **≈ the underlying level**.
  - Starting exits: B6's ATR levels on the underlying, converted to premium with Black-Scholes at the option's current
    implied vol. This needs a new `market::underlying_for_price` solver beside `implied_vol` and `price`
    (`src/market/black_scholes.hpp`).
- **Lines.** Drawn on the underlying chart at the ≈ level where the option would reach each premium, labelled with the
  premium (the real level): "TARGET 3.40 · ≈ 585.50 · app watches", "STOP 1.10 · ≈ 581.20 · Alpaca". They move as
  implied vol and time change, which the "≈" marks.
- **Drag.**
  - A stop working at Alpaca: an ordinary amend (replace) through B7's prompt.
  - The target, or an exit not yet sent: a plan change, confirmed through the same prompt.
- **Card, dock and portfolio.**
  - The card shows the stage, Cancel exits (disarm the target and cancel the stop), Flatten (D5: disarm, cancel, then
    open the ticket for the option) and Send exits again.
  - The Orders dock shows the app-watched exit as its own row kind ("Target · app" or "Stop · app"), with × to disarm
    (asked first) and no Modify.
  - The portfolio flag carries over.

## Store and runtime changes

- `orm.json`:
  - `order_op.payload_json` gains `exit_plan`, `app_exit` and `plan_hash`;
  - `order_event.raw_json` gains `exit_plan` and the app-exit reason;
  - Setting `broker_alpaca_option_bracket_stop`;
  - re-check the observations and note the commit.
- **Downgrade guard** (0018, "Older builds"; the B9 handoff): the first app-target bracket bumps the user store's
  `user_version`, through a no-schema migration in `src/store/stores.cpp`, its own bump even though QB2's (0020, version 5)
  and DE7's (0021, version 6) came first: it takes the next number. From AB3 on, a build refuses trading on a store newer than it knows.
- `RUNTIME_MODEL.md` rows:
  - `ExitPlanEngine` (plans, derived stages, watch subscriptions, timers);
  - the new demand priority;
  - the Alpaca router's replacement-leg mapping;
  - the chart's option-bracket ticket state.

## Open questions for review

Each has a recommendation. Say nothing and the recommendation is what gets built.

- **A1. Partial entry fill.** Stop at the first fill, resized by replace. (The alternative, Alpaca's own stock rule,
  sends exits only after the entry completes, leaving filled contracts unprotected meanwhile.)
- **A2. Trigger hold.** Target 1 s; app-held stop immediate.
- **A3. 0DTE.** Refused after 15:30 ET, a warning before.
- **A4. App-held stop's basis.** The option's bid, like the target. Watching the underlying's price instead is under
  "Later".
- **A5. Target limit not filling.** After 10 s with the bid back below the target, return to the stop.

## Phases

Each phase is one PR to the fork and passes `ctest -LE perf`. Each updates, in the same change: STATUS, RUNTIME_MODEL,
`orm.json`, traceability, the plan's "As built", and CLAUDE.md's test list. AB2, AB3, AB4 and AB6 also get the
`trading-safety-reviewer`. Work is split by agent: `infra-dev` AB2 to AB4, `ui-dev` AB5 and AB6, `qa` throughout.

### AB0. Documents

- This plan; decision 0019, with a pointer from 0018 "Decisions" and the bracket plan's "Later";
- STATUS rows AB0 to AB7; a CLAUDE.md line for the new plan;
- mockup screens in `docs/mockups/bracket-orders.html`: Alpaca option bracket placed, protected, target firing, ended /
  Send exits again. Replace the "ruled out" screen's label.
- Done when the owner accepts A1 to A5.

### AB1. Alpaca paper harness and spike

Needs the owner's go-ahead: it places paper orders.

- New `tests/app/test_alpaca_live.cpp`, hidden `[.alpaca-live]`. It uses the paper host only and refuses a live key or
  host. Keys come from `APCA_API_KEY_ID` / `APCA_API_SECRET_KEY`.
- It reuses `AlpacaOrderRouter` over a real `QtHttpTransport`, like the `[.ib-live]` cases in `test_ib.cpp`.
- Cases:
  - a stock bracket far from the market: the group fields on the REST reply and the stream; replace a held leg (D8: by
    leg id, with an app client id, keeps the group?); a stop entry; cancel one, all go;
  - in regular hours, a cheap far OTM option: buy 1, then sell-to-close stop and stop-limit; a second sell-to-close
    refused, with its code; PATCH of the stop's quantity and price; cancel and sell.
- Results go into 0019, with no prices or ids (THIRD_PARTY_NOTICES, "Market data").

### AB2. Alpaca stock brackets completed

Needs AB1's D8 answer.

- Files: `src/alpaca/alpaca_trading.{hpp,cpp}` (capabilities, the leg amend, replacement mapping in `annotate` /
  `groups_` / `exit_refs_`, dashboard replaces); `src/trading/order_service.cpp` (`amend_draft` keeps bracket fields,
  the replaced-exit chain in `bracket_flag`, `bracket_exit_hold`, `cancel_orphans`, the outside group netting).
- The fake order book gets a leg replace (held and working) that keeps the group.
- Tests in `test_alpaca.cpp`, `[trading][bracket]`, and the conformance bracket section (the leg amend now runs on
  Alpaca), plus `[chart][working]` drag on an Alpaca leg.

### AB3. Exit plans in the order path

Demo broker, no UI.

- `market::ExitPlan` and `BrokerCapabilities::option_bracket_mode` (a set, `option_bracket_modes`, per 0020) /
  `app_exit_stop_modes` in `src/market/broker.hpp`.
- `BracketDraft` gains the plan.
- `validate_bracket` lifts `bracket.options` for `AppTarget` routers, with the option rules: long only, whole
  contracts, premium ticks, price order, quote, 0DTE, warnings.
- `submit_bracket` journals the entry with its plan.
- `ExitPlanEngine` with the invariants, triggers, fire sequence, partial fills, restart, Day end and hands off. The
  `ExitWatchDemand` priority goes in `src/hub/hub.hpp`.
- Plan events in `src/trading/journal.cpp`. The downgrade guard in `src/store/stores.cpp`.
- `DemoBroker` (`src/demo/demo_broker.*`) offers `AppTarget` and refuses a second sell-to-close beyond the position, as
  Alpaca is assumed to.
- A new conformance section, "app-target option bracket", in `tests/app/broker_conformance.hpp`. New
  `tests/app/test_exit_plans.cpp` (`[trading][exitplan]`) covers each invariant, the fire and fallback, the races (stop
  fills during the cancel, a fill during a resize), a restart in every stage, the outside change, trading off, and Send
  exits again.
- The key fixes are mutation-checked.

### AB4. Alpaca option exits

Needs AB1's option answers.

- The router accepts a single option op carrying an app-target bracket's fields, as entry or app exit, in `place` /
  `amend` / `cancel`.
- `option_bracket_mode = AppTarget`.
- The `option_bracket_stop` field in `src/alpaca/alpaca_entry.cpp` (Choice alpaca/app, default alpaca), passed to the
  router and read at confirmation.
- Map the second-sell refusal code to a clear message.
- The fake order book triggers option stops and stop-limits from scripted quotes, and refuses an oversell.
- The conformance section runs on Alpaca.

### AB5. Option bracket ticket on the underlying's chart

Shared with B10: if B10 lands first, this shrinks to Alpaca's variations.

- The menu items, the contract picker, `market::underlying_for_price`, the premium fields with ≈ levels, the draft
  lines.
- The confirmation rows: "Stop · sent to Alpaca when the entry fills", "Target · watched by the app". The warnings with
  their boxes.
- Files: `src/ui/chart_bracket.{hpp,cpp}`, `src/ui/chart_window.cpp`, `src/ui/chart_orders.cpp`,
  `src/market/black_scholes.*`.
- Tests in `test_chart_bracket.cpp` (`[chart][bracket][options]`), and dark and light screenshots.

### AB6. Working option brackets

- Stage labels on the lines; drag of the stop (amend) and the target (plan change) through B7's prompt; the card's
  actions; Send exits again; the close warning with the target's end.
- The Orders dock's app-exit rows and banner; the quit prompt (`app/main.cpp` or the main window's close).
- Tests in `test_chart_working.cpp`, plus an orders-dock test.

### AB7. Hardening and the owner's paper session

- An end-to-end safety review of the app-exit path; traceability, USER_JOURNEYS, the gallery (`SWA_BRACKET_GALLERY`).
- The owner's checklist, recorded in 0019:
  - stocks: drag a leg; a dashboard replace stays linked; a stop entry;
  - options: the stop appears on the fill; the target fires and sells; the target doesn't fill, so the stop comes back;
    the app closed with a working entry that then fills, so the stop goes out at reconnect; the close warning, the
    expiry and Send exits again the next day; `stop_at = app`; trading off disarms.

## Risks

- **The target fires only while the app runs.** The position has no stop from the moment the target's cancel goes out
  until the target sells.
- **An entry that fills with the app closed** has no stop until the app reconnects (warned at confirmation, and at
  quit).
- **A Day stop** leaves the position unprotected overnight until Send exits again.
- **Option stops on wide or illiquid quotes** may trigger early or fill badly (AB1 records Alpaca's trigger).
- **The generation binding is relaxed** for app exits (invariant 4).
- **A Basic Alpaca plan without IB option data** means the target can't be watched, so the bracket is refused.

## Later (not in this plan)

- OCO "Add exits" for held stock: now planned in [`add-exits-plan.md`](add-exits-plan.md) (decision 0024). Its X9 uses this
  plan's app-watched target (AB3, AB4) for pairs on Alpaca options.
- GTC exits.
- An app-held stop on the underlying's price.
- Trailing stops.
- Stop entries for option brackets.

## Verification

- **Build and tests (Linux):**
  - `./buildlinux.sh test`, or `cmake --preset default && cmake --build build`;
  - `ctest --test-dir build --output-on-failure -LE perf`.
- **Tags per phase:**
  - `build/bin/swa_tests "[alpaca]"`, `"[trading][bracket]"`, `"[conformance]"`, `"[trading][exitplan]"`,
    `"[chart][bracket]"`, `"[chart][working]"`;
  - `ntf_tests` unchanged.
- **Demo smoke:** `build/bin/ShareWatchingApp --demo --symbol DEMO1 --screenshot out.png --exit-after 10000`, with an
  option bracket placed on the demo broker for AB5 and AB6. Dark and light screenshots.
- **Paper:**
  - AB1: `swa_tests "[.alpaca-live]"` with paper keys in the environment, with the owner's go-ahead, in regular hours
    for the option cases.
  - AB7: the owner's checklist on the Alpaca paper account.
- **Reviews:** `code-reviewer` on every phase, `trading-safety-reviewer` on AB2, AB3, AB4 and AB6, and the key fixes
  mutation-checked.

## Sources (public documentation, 2026-12-21)

- Alpaca, Create an Order: <https://docs.alpaca.markets/reference/postorder>
- Alpaca, Options trading: <https://docs.alpaca.markets/docs/options-trading>
- Alpaca, Orders at Alpaca: <https://docs.alpaca.markets/docs/orders-at-alpaca>
