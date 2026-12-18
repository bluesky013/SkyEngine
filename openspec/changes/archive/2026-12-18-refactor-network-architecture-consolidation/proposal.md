## Why

SkyEngine's networking stack accumulated 18 CMake targets across 9 `engine/network` subdirectories and 3 competing transport plugins (`network-enet`, `network-asio`, `network-gns`), while leaving critical runtime, security, and CI gaps:

- `network-enet` and `network-gns` compete for the same `Client`/`Server` UDP roles in a single-instance `NetworkBackendRegistry`, causing pointer eviction/UAF hazards and blocking multi-World PIE.
- `network-gns` pulls in legacy pre-Abseil `protobuf v21.12` + `protoc` + a duplicate static OpenSSL 3.0.18 with `ENABLE_ICE=OFF` and 0% CI coverage.
- `engine/network` includes unwired/non-gameplay modules (`NetworkEcs`, `NetworkLockstep`, orphan `Network.Editor`, `NetworkScriptFacade`) and server-only cloud planes (`NetworkControl`, `NetworkCluster`) compiled into every client/mobile target.
- All network modules are absent from `configs/modules_{game,editor}.json`, and the stack has P0 defects across transport lifecycle, handshake/token security, replication reconnect/ack/compression, prediction rate limiting, World reset/PIE, and DedicatedServer startup/handover.

## What Changes

- Consolidate `engine/network` into a two-layer engine subsystem controlled by `SKY_BUILD_NETWORK`:
  - `engine/network/core` (`Network`, Core-only + explicit optional `3rdParty::lz4`): value-handle `ITransport`, mutex-protected factory `TransportRegistry`, built-in `LoopbackTransport` + `NetworkSimulator`, hardened `NetworkHost`, `Replication` (two-stage shared gather, AoI, ack-delta, quantization, replay), and `Prediction` + `LagCompensation`.
  - `engine/network/adaptor` (`Network.World.Static` / `Network.World`): `NetworkWorldSubSystem` hooked into `World::PreTick`/`Tick`/`StartSimulation`/`StopSimulation`/`OnWorldReset`, `ActorReplicationSource` (cross-DLL `Singleton` apply guard, replication conditions, `TransformComponent` + `NetIdentityComponent` native replication, self-describing `DynamicReplicatedComponent`), `NetworkWorldHost` (paced late-join sync + archetype whitelist), and `NetworkRpcHost`.
- Remove unwired sprawl from `engine/network`: delete `NetworkEcs`, `NetworkLockstep`, orphan `Network.Editor`, and `NetworkScriptFacade`; move `ControlPlaneService` and `ClusterNode` into `tools/dedicated_server`.
- Consolidate 3 network plugins into a single `plugins/network` domain (`SKY_BUILD_NETWORK_PLUGIN`):
  - Delete `plugins/network-gns` (eliminating `protobuf v21.12` and duplicate OpenSSL).
  - Move and harden ENet UDP transport into `plugins/network/udp` (`Network.Transport.Udp.Static` / `Network.Transport.Udp`).
  - Move and harden Asio TCP/mTLS + WebSocket transport into `plugins/network/stream` (`Network.Transport.Stream.Static` / `Network.Transport.Stream`, explicit `SKY_BUILD_NETWORK_STREAM`, `ASIO_NO_EXCEPTIONS`, zero silent skips).
- Decouple `tools/dedicated_server` from concrete plugin headers via `TransportRegistry`, enable it unconditionally on desktop CI, register World metadata & simulation startup, enforce fail-closed admin/cluster controls, and implement two-phase `EntityHandover`.
- Wire `Network.World` and `Network.Transport.Udp` into runtime manifests (`configs/modules_{game,editor}.json`), update `AGENTS.md`, docs, and add focused build/conformance/multi-world PIE tests.

## Capabilities

### New Capabilities

- `network-transport-factory`: Thread-safe named factory `TransportRegistry`, pure value-handle `ITransport`, built-in `LoopbackTransport` with programmable `NetworkSimulator`, and single-process multi-World PIE support.

### Modified Capabilities

- `network`: Consolidated `engine/network/{core,adaptor}` engine subsystem, single `plugins/network` plugin domain, dedicated-server-owned `Control` & `Cluster` planes, hardened session/replication/prediction/world contracts, and runtime manifest wiring.

## Impact

- Replaces `plugins/network-enet`, `plugins/network-asio`, `plugins/network-gns` with `plugins/network/{udp,stream}` (`SKY_BUILD_NETWORK_PLUGIN` + `SKY_BUILD_NETWORK_STREAM`).
- Consolidates `Network`, `NetworkReplication`, `NetworkPrediction` into `engine/network/core` (`Network`) and `NetworkWorld` into `engine/network/adaptor` (`Network.World.Static` / `Network.World`).
- Moves `NetworkControl` and `NetworkCluster` into `tools/dedicated_server`.
- Removes `NetworkEcs`, `NetworkLockstep`, `Network.Editor` (deferred to Stage 3 Sandbox integration), and `NetworkScriptFacade`.
- Updates `cmake/`, `plugins/plugins.json`, `configs/modules_*.json`, `CMakePresets.json`, `export_presets.json`, CI workflows, `AGENTS.md`, and `docs/`.
