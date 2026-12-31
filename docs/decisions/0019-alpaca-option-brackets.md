# 0019: Alpaca brackets, stocks finished and options added

Status: proposed (2026-12-21). The owner answered the scoping questions on 2026-12-21. The plan and its open questions A1
to A5 await review. [0020](0020-quick-trade-tp-sl.md) (accepted) puts `BrokerCapabilities::option_bracket_modes`, a set, in place
of the plan's single `option_bracket_mode`, since IB offers two modes. The plan and its phases AB0 to AB7 are in
[`docs/alpaca-bracket-orders-plan.md`](../alpaca-bracket-orders-plan.md). It amends the scope of
[0018](0018-bracket-orders.md), which ruled out option brackets on Alpaca.

## Context

Alpaca stock brackets were built in B4 and on the chart in B5 to B8 (0018). Three gaps are left:
- a leg can't be modified, pending D8;
- a stop entry is refused;
- a leg replaced on Alpaca's dashboard drops out of its bracket.

0018 ruled out option brackets on Alpaca, because Alpaca holds no bracket for options and exits held by the app would not
work with the app closed.

What Alpaca documents (checked 2026-12-21; the Create Order reference is dated 2026-12-07):

- **Order classes.** Options take only `simple` and `mleg`; stocks take `simple`, `oco`, `oto` and `bracket`. Options
  get no bracket, OCO or OTO, and Alpaca has no price conditions.
- **Single-leg options** take market, limit, stop and stop-limit orders, `day` or `gtc`, with no extended hours.
- **`group_id`** is shared by a bracket's orders, "including its legs and any replacement orders". A bracket's
  `limit_price` and `stop_price` can be replaced.

## Decisions (owner, 2026-12-21)

- **Option brackets on Alpaca, with the stop held by Alpaca and the target watched by the app.**
  - The entry is one option order. Once it fills, the app sends a sell-to-close stop or stop-limit on the option's own
    price, and Alpaca holds it from then on.
  - The app watches the target. When it is reached, the app cancels the stop and then sends a limit sell at the
    target.
  - With the app closed, the stop protects the position and the target doesn't fire.
  - This replaces 0018's "no option brackets on Alpaca" for Alpaca only.
- **Where the stop is held is a broker setting.** It is the Alpaca field `option_bracket_stop` in Settings → Brokers:
  - `alpaca`, the default: held by Alpaca;
  - `app`: watched by the app like the target, and nothing protects the position with the app closed.

  The choice is bound into each bracket at confirmation.
- **Day for every order.** At the close the stop expires and the app stops watching the target. The next session the
  app offers Send exits again, which opens a new confirmation. It never re-sends on its own.
- **No OCO "Add exits"** for held stock in this plan. *It has its own since 2026-12-29: [0024](0024-add-exits.md).*
- **Unchanged from 0018:**
  - the chart is the only entry point (for option brackets, [0020](0020-quick-trade-tp-sl.md) adds Quick Trade, with no
    chart open: the confirmation, the Orders dock and Send exits again must work without one);
  - the starting exits come from the ATR;
  - a drag asks first;
  - the stop leg is a stop or stop-limit, with no trailing stop;
  - a live account goes through the same gate as any order.

## Consequences

- **Exits held by the app are new on the order path.** They aren't `order_op` rows until sent.
  - The entry's payload carries an `exit_plan`, bound by the confirmation's hash.
  - Each exit the app sends is an ordinary op, journaled before dispatch, with its reason in a local `order_event`.
  - A plan change is a local `order_event` on the entry. There is no new table or column.
- **A new owner, `trading::ExitPlanEngine`, inside `OrderService`.** It holds the plans and derives each bracket's stage
  from its orders. It acts only through the order service's own place, cancel and amend path.
- **App exits aren't bound to the confirmation's connection generation.** A stop may go out hours after the
  confirmation, or after a restart. The binding is instead the account, the paper flag, the plan's hash and the
  contract, and every write gate still applies. The trading-safety review must accept this exception.
- **A new non-widget live demand.** The engine holds a real-time quote stream for each watched option. Without a strict
  real-time quote the target doesn't fire, and a bracket that couldn't be watched is refused at confirmation.
- **The safety invariants are in the plan:**
  - at most one exit at the broker per bracket;
  - quantities capped by what the bracket and the account hold;
  - exits close only;
  - hands off after any outside change.

## AB1 paper spike (to fill in)

The questions are in the plan, AB1. Record the answers here, with no prices, contracts or ids (THIRD_PARTY_NOTICES,
"Market data").
