## Why

SkyEngine has no authoritative weather state or consistent pre-actor publication boundary. The agreed engine-owned weather design needs a tested CPU/World foundation before sky, atmosphere, fog and cloud rendering can consume it.

## What Changes

- Add `engine/weather/{core,assets,adaptor}` with separate CPU, metadata and World targets. No plugin registration or renderer dependency enters the CPU/World foundation.
- Implement validated global weather state, bounded fixed-step updates, smooth interruptible transitions, immutable snapshots, control commands, diagnostics and checkpoint persistence.
- Give shared snapshot/validation helpers an independent contract library, expose a read-only snapshot header and isolate the concrete simulation host header from contract/assets/public World consumers.
- Add reflected Weather World configuration and metadata ownership, module/session lifetime and typed World session lookup.
- Add a default-empty `IWorldSubSystem::PreTick` pass after streaming and before actors; Weather publishes here and never advances in ordinary Tick.
- Add a default-empty `IWorldSubSystem::OnWorldReset` notification to revoke retained session handles before Reset returns.
- Deliver W1 first. The existing design retains E1/W2 and later rendering/volumes/network stages with their concrete prerequisites; this change does not claim those effects are implemented.

## Capabilities

### New Capabilities

- `weather`: Engine-owned weather state, queries, transitions, persistence and World integration. This is a distinct domain because authoritative environment state is usable without renderer or Particle implementations.

### Modified Capabilities

- `world`: Add pre-actor subsystem publication and reset notification while retaining existing Tick/PostTick order and default behavior.

## Impact

New Weather targets and engine build option, module manifests, Framework World dispatch, tests and documentation. Existing directories are retained. W1 has no GPU, editor shell or builder implementation dependency. Commit and archive still require user confirmation.
