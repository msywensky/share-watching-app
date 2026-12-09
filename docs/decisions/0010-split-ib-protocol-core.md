# 0010: Split the IB protocol core from the IB adapters

Status: accepted (Phase 4 planning).

## Context

Phase 4 is a clean-room IB client. The question was whether it should be a separate project that can be
released independently. The adapters need SWA's `RequestScheduler`, `ReconnectPolicy`, `FeedThread`,
`BrokerContractCache` and `market::symbology`, so a separate project would copy them or depend on
`swa_market`. How much of the protocol we can implement from public documentation is not known until
Step 0, and Phases 5 to 8 are adapters on SWA's interfaces whatever happens to the client.

## Decision

- Two targets: `swa_ibproto` (`src/ibproto/`: framing, messages, error classes, a socket `Connection`) and
  `swa_ib` (`src/ib/`: `IbClient`, pacer, contract cache, providers, account, orders).
- `swa_ibproto` links Qt Core and Qt Network only. No `swa_base`, `swa_hub` or `swa_market` type crosses
  its API. It owns no threads, timers or reconnects. A CMake check enforces this.
- It stays in this repository. Revisit extraction after Step 0 and Phase 5, when the size and stability of
  the core are known. Before publishing it standalone, check IB's API licence terms: a public "IB client"
  invites more scrutiny of the clean-room claim than a module inside an app.

## Consequences

- Moving the core out later is a mechanical change.
- The core is tested alone against `FakeIbServer`.
- A little mapping code in `swa_ib` between `ibproto` structs and `swa_market` types.

## Step 0 provenance (filled in during the spike)

See "Phase 4 Step 0" in 0009.
