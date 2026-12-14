---
title: "Network Module"
description: "Cloud-native backend-swappable multiplayer transport, security/sessions, orchestrator control & cluster planes, shared-gather replication, Actor/World integration, and deterministic lockstep."
module: "network"
updated: "2026-12-13"
---

## Overview

`engine/network` is a backend-swappable multiplayer networking stack. It is split into layered targets so the
transport contract, the replication algorithm, and the simulation-model adapters can change independently.
The module follows the repository rule **interfaces and data live in `engine/`, implementations live in
`plugins/`**: `engine/network` holds the contract and backend-agnostic logic, and concrete transports are
plugins (for example [ENet Network Backend](../plugins/network-enet.md)).

| Target | Directory | Links | Contents |
|---|---|---|---|
| `Network` | `engine/network` | `Core` | transport contract, logical-channel framing, multiplexed dispatch, tiered `NetBufferPool`, multi-lane `PumpLane`/`WakeupLane`, 256-bit `ResumeKeyRing`, rate limits, lifecycle, stats |
| `NetworkControl` | `engine/network/control` | `Network` | framework-free orchestrator HTTP control plane (`/healthz`, `/readyz`, `/metrics`, `/admin/drain`, `/admin/redirect`) |
| `NetworkCluster` | `engine/network/cluster` | `Network` | framework-free async cluster RPC framing, timeouts, key-ring push & session revocation |
| `NetworkReplication` | `engine/network/replication` | `Network` | two-stage shared gather, `UniformGridInterestIndex`, starvation-boosted budget, ack-driven baseline (`baseSequence` + `ackBitfield`), `NetQuantize` (bounded float/Vec3, float16, octahedral normal32, quat48) |
| `NetworkPrediction` | `engine/network/prediction` | `NetworkReplication` | redundant client input stream, server ordered/validated deduplication, reset-and-replay reconciliation, visual error smoothing, adaptive remote interpolation, `LagCompensationSystem` (rewound raycast/sphere overlap) |
| `NetworkEcs` | `engine/network/ecs` | `NetworkReplication`, `Core` | data-oriented `core/ecs` source adapter |
| `NetworkWorld` / `Network.World` | `engine/network/world` | `NetworkReplication`, `Framework` | `ActorReplicationSource` (revision, spatial sync, per-field `QuantizedFieldSpec`), `NetworkWorldHost` (post-tick 128-bit UUID spawn/despawn), `NetworkWorldSession`, `NetworkWorldSubSystem`, `NetworkWorldModule` |
| `NetworkLockstep` | `engine/network/lockstep` | `NetworkReplication`, `Network` | deterministic lockstep, input frames, rollback CPU budget guard (`LockstepStats`), chunked desync recovery, `DeterministicTraceRecorder` |
| `Network.Editor` | `engine/network/editor` | `Network*`, `Framework`, `EditorCore` | toolkit-independent `NetworkDiagnosticsModel`, reflected `NetworkDiagnosticsConfig`, `NetworkEditorExtension` (`EditorActionRegistry`) |
| `SkyDedicatedServer` | `tools/dedicated_server` | `Core`, `Framework`, `Network*`, `EnetNetwork.Static`, `AsioNetwork.Static`, `GnsNetwork.Static` | render-free headless dedicated server executable & cloud-native handover host (`--backend enet\|gns --require-encryption`) |

```mermaid
graph LR
    Core["Core"] --> Network["Network"]
    Network --> NetworkControl["NetworkControl"]
    Network --> NetworkCluster["NetworkCluster"]
    Network --> NetworkReplication["NetworkReplication"]
    NetworkReplication --> NetworkPrediction["NetworkPrediction"]
    NetworkReplication --> NetworkEcs["NetworkEcs (+ Core)"]
    NetworkReplication --> NetworkWorld["NetworkWorld (+ Framework)"]
    NetworkReplication --> NetworkLockstep["NetworkLockstep"]
    Network --> EnetBackend["plugins/network-enet"]
    Network --> GnsBackend["plugins/network-gns"]
    NetworkControl --> AsioBackend["plugins/network-asio"]
```

`Network` and `NetworkReplication` contain no `Framework`, plugin, or render dependency, so a dedicated server
can run them from a plain module loop without the world or the render stack.

## Transport contract

| Type | Description |
|---|---|
| `NetworkAddress` | host/port endpoint with IPv4/IPv6 parsing |
| `ConnectionId` | opaque `{index, generation}` handle; a default handle never resolves |
| `DeliveryMode` | `ReliableOrdered`, `ReliableUnordered`, `UnreliableSequenced`, `Unreliable` |
| `NetworkBackendCaps` | backend self-description (delivery/ordering/encryption/topology/threading/`realSendSequence`, channel and payload limits) |
| `INetBackend` / `INetConnection` / `INetListener` | the backend contract |
| `NetworkBackendRegistry` | role-keyed registry (`Client`/`Server`/reserved `Cluster`/`Control`) |
| `NetworkHost` | host-agnostic driver: composes one backend per role, drains events, owns threading/timing |

Backends implement `Pump(sink, maxEvents, waitMs)` and optionally `PumpLane(laneIndex, ...)` /
`WakeupLane(laneIndex)` when advertising `threading.supportsPerLanePump = true`. The host selects the threading
policy: `CallerPump` (reference path, deterministic, wasm-safe) or `OwnedThread` (host-owned I/O thread, or
per-lane I/O worker threads when `supportsPerLanePump` and `laneCount > 1`). Inbound and outbound frames are
recycled through a fixed-tier `NetBufferPool` (128 / 512 / 1536 / 4096 B), and user callbacks always run on the
caller thread.

`NetworkHost` wraps every outbound packet with a 2-byte host frame header (`logicalChannel`, `frameFlags`),
decoupling logical channels (`0..255`) from backend physical channel limits and exposing the usable payload limit
via `GetMaxUserPayload()`. Subsystems register distinct logical channels via `RegisterChannelHandler` and share
connection/lifecycle events via multi-observer hooks; unregistered user channels fall back to `SetMessageHandler`.

| Logical channel | Constant | Owner |
|---|---|---|
| `0` | `CONTROL_CHANNEL` | `NetworkHost` (Hello / HelloAck / Heartbeat / Redirect) |
| `1` | `REPLICATION_STATE_CHANNEL` | `ReplicationHost` (`UnreliableSequenced` snapshots) |
| `2` | `REPLICATION_EVENT_CHANNEL` | `ReplicationHost` (`ReliableOrdered` spawn / despawn / ack) |
| `3` | `PREDICTION_INPUT_CHANNEL` | `PredictionHost` (`UnreliableSequenced` redundant inputs / auth states) |
| `4` | `LOCKSTEP_CHANNEL` | `LockstepHost` (`ReliableOrdered` inputs / frames / hash / resync) |
| `5` | `CHANNEL_WORLD_LIFECYCLE` | `NetworkWorldHost` (`ReliableOrdered` 128-bit UUID actor spawn / despawn) |
| `6` | `CHANNEL_CLUSTER_RPC` | `ClusterNode` (`ReliableOrdered` async request / response / push events) |
| `7..15` | (reserved) | Reserved for future engine network subsystems |
| `16..255` | `CHANNEL_USER_BASE+` | Application / custom RPC channels |

## Sessions, security, and lifecycle

`SessionId` is independent of the physical `ConnectionId`, so a session survives a reconnect or a redirect.
`ResumeToken` v2 (69 bytes) is signed by a multi-version 256-bit `ResumeKeyRing` (`keyId`, HMAC-SHA256,
constant-time verification) enabling zero-downtime key rotation across dedicated servers. `NetworkHost` enforces
nonce replay protection, active `RevokeSession`, optional `requireEncryption` startup gating, per-connection
inbound queue isolation (`perConnectionQueueCapacity`), token-bucket rate limits (`maxPacketsPerSec` /
`maxBytesPerSec`), optional `handshakeTimeoutMs`, and `INetBackend::Wakeup()` in `OwnedThread` mode.
The host exposes an `Accepting -> Draining -> Closed` state machine with `DrainToClosed(timeoutMs)` and
`RedirectTo(address)`. All wire protocol enums define an exclusive `Count` sentinel and validate bounds before casting.

## Cloud control & cluster planes

- **`NetworkControl`** (`ControlPlaneService`): exposes `/healthz` (main-loop heartbeat watchdog), `/readyz`
  (tracks `Accepting` lifecycle), `/metrics` (Prometheus text exposition), `/admin/drain`, and `/admin/redirect`.
- **`NetworkCluster`** (`ClusterNode`): length-delimited async Request/Response/Event RPC over `CHANNEL_CLUSTER_RPC`
  with explicit `ClusterStatus` timeouts and built-in `BindKeyRingSync` / `BindSessionRevocation`.
- Both protocol layers are zero-third-party-dependency engine libraries driven by [Asio Network Backend](../plugins/network-asio.md)
  over Standalone Asio + OpenSSL 3.0.18 (mTLS + HTTP/1.1).

## Replication

`NetworkReplication` is a data-oriented, authoritative replication layer built on the transport:

- **Source seam** (`IReplicationSource`): batched dense iteration over replicated records keyed by a stable
  `ReplicationTypeId`, with opaque byte encoding, optional per-field hooks, and per-connection interest/priority.
- **Two-stage shared gather** (`SnapshotCodec::GatherFrame` + `BuildStateMessagesFromFrame`): gathers and encodes
  changed records once per tick into a shared `TickSnapshotFrame` across all connections, then filters per connection
  with anti-starvation priority boost (`starvationBoostPerTick`).
- **Spatial AoI & quantization**: `UniformGridInterestIndex` provides 3D grid culling with enter/exit radius
  hysteresis and `AlwaysRelevant` overrides; `NetQuantize` provides bounded float/Vec3 and 48-bit smallest-three
  quaternion compression.
- **Ack-driven baseline & selective ack** (`SnapshotCodec`): snapshots carry `sequence` and `baseSequence` keyed by
  full 64-bit `(ReplicatedEntityId, ReplicationTypeId)`; dormant ticks emit no snapshot and do not advance `lastSent`.
  Clients report `(lastApplied, 32-bit ackBitfield)` and accept `full || (seq > lastApplied && baseSeq <= lastApplied)`
  so dropped packets roll back immediately and self-heal on the next tick while maintaining full pipeline throughput.
- **Encode cache** (`EncodedRecordCache`): one encode per record per revision, reused across all connections.
- **Fixed tick & interpolation**: `ReplicationTick` (bounded accumulator) and `SnapshotInterpolationBuffer`.
- **Transport binding** (`ReplicationHost`): runs shared per-tick gather, defers snapshots whose replica actors are
  pending `PostTickApply()`, and respects `NetworkHost::GetMaxUserPayload()`.

`NetworkEcs` adapts a `core/ecs` `EntityRegistry` to the source seam. `NetworkWorld` provides
`ActorReplicationSource` (reflection `SET_REPLICATED()`, `Revision()` dirty tracking, `TransformComponent` spatial
sync, `ReplicationApplyScope`), `NetworkWorldHost` (128-bit UUID actor spawn/despawn strictly applied in
`PostTickApply()`), and `NetworkWorldSubSystem` (reflected `NetworkWorldConfig` registered in `WorldSubSystemRegistry`).

## Client-side prediction and reconciliation

`NetworkPrediction` layers opt-in local prediction on top of `NetworkReplication` without altering `engine/network`
core or `SnapshotCodec`:

- **Opt-in contract** (`IPredictedEntity`): `CapturePredictedState`, `RestorePredictedState`, `SimulateInput`,
  `ValidateInput` (server-side validation/clamping), and `GetLogicalPosition`.
- **Redundant input stream** (`PredictionHost`, logical channel 3 `UnreliableSequenced`): clients simulate local
  inputs immediately, buffer unacknowledged history, and repeat the most recent `N` inputs per packet so isolated
  packet loss recovers without retransmission stalls. Servers apply inputs strictly in ascending order, deduplicate
  repeats, enforce `maxInputsPerTick` against speed hacks, and record poses in `RewindHistoryBuffer`.
- **Reconciliation & display smoothing** (`PredictedReplicationRecord`, `VisualErrorSmoother`,
  `AdaptiveInterpolationBuffer`): authoritative replication snapshots embed `lastProcessedInputSeq`; locally
  controlled entities bypass interpolation and run bounded reset-and-replay (falling back to full reset when pending
  inputs exceed `maxReplayInputs`) with exponential visual-only error smoothing, while remote entities feed
  jitter-adaptive interpolation.

## Lockstep and rollback

`NetworkLockstep` is a host-authoritative deterministic lockstep layer for RTS and rollback netcode:

- **Simulation seam** (`ILockstepSimulation`): advance one fixed tick, capture/restore deterministic state, and
  produce a state hash. Determinism (fixed step, deterministic iteration order, deterministic RNG, deterministic
  math mode) is the implementer's contract.
- **`LockstepHost`**: exchanges input frames on logical channel 4 (`ReliableOrdered`), blocks a tick until all
  players' inputs arrive, applies a configurable input delay, predicts remote inputs with rollback reconciliation,
  and detects divergence via periodic state hashes with authoritative-state resynchronization (automatically chunked
  via `ResyncChunk` when state exceeds `GetMaxUserPayload()`).
- **Determinism guard**: `LockstepConfig` requires `DeterministicMathMode::Exact`; a non-deterministic math mode
  is rejected and rollback is unavailable. `DeterministicRng` provides a tick-seeded RNG.

Rollback is bounded (`rollbackMaxFrames`); exceeding the bound requests a resync instead. Deterministic physics
(`PhysicsMathMode::Exact`) remains unshipped. The Jolt backend currently advertises Fast with
`deterministic=false`; its snapshots do not provide exact solver rollback.

## Usage

```cpp
sky::net::NetworkHostConfig config;
config.role = sky::net::NetworkRole::Server;

sky::net::NetworkHost host(config);
host.AttachBackend(sky::net::NetworkRole::Server, backend);   // backend owned by a registry/plugin
host.Listen(sky::net::NetworkAddress::Parse("0.0.0.0:7777"));
host.Update();                                               // CallerPump; or Start() for OwnedThread
```

## Configuration

| Switch | Source | Default |
|---|---|---|
| `SKY_BUILD_NETWORK_ENET` | `plugins/plugins.json` | `ON` |
| `SKY_BUILD_NETWORK_ASIO` | `plugins/plugins.json` | `ON` |
| `SKY_BUILD_NETWORK_GNS` | `plugins/plugins.json` | `ON` |
| `SKY_NETWORK_OPENSSL` (compile define) | set when `SKY_BUILD_OPENSSL` and `3rdParty::openssl` exist | off |

## Tests and benchmarks

| Target | Purpose |
|---|---|
| `NetworkTest` | transport contract, framing, multiplexing, `NetBufferPool`, multi-lane `PumpLane`, 256-bit `ResumeKeyRing`, replay/revocation, encryption gate, per-connection backpressure & rate limit, wakeup, lifecycle, enum bounds, crypto vectors |
| `NetworkControlTest` | `/healthz`, `/readyz`, `/metrics` Prometheus exposition, `/admin/drain`, `/admin/redirect`, HTTP wire codec |
| `NetworkClusterTest` | async RPC request/response/timeout, enum bounds, `KeyRingPush` & `SessionRevoke` sync |
| `NetworkReplicationTest` | shared gather, `UniformGridInterestIndex` hysteresis, starvation boost, selective-ack 1-tick recovery, A->B->A oscillation, `NetQuantize` (Vec3, Quat48, Float16, Octahedral32), 64-bit keys, dormancy, split, interpolation, loopback end-to-end |
| `NetworkPredictionTest` | input codec enum bounds, redundancy loss recovery, immediate local prediction, reconciliation replay, replay-cap reset, visual smoothing isolation, predicted-vs-remote interpolation separation, anti-speed-hack, `LagCompensationSystem` rewound raycast & sphere overlap, 90ms RTT + jitter + 20% loss matrix |
| `NetworkEcsTest` | ECS adapter, field delta, scale, reliability (loss/soak), per-connection AoI |
| `NetworkWorldTest` | `ActorReplicationSource` reflection/revision/spatial sync/quantized fields, `NetworkWorldHost` post-tick actor spawn/despawn, `NetworkWorldSubSystem` |
| `NetworkLockstepTest` | determinism config/RNG, blocking, input delay, rollback, bounded rollback, rollback CPU budget & telemetry, desync recovery, chunked large-state resync, `DeterministicTraceRecorder` diffing |
| `NetworkEditorTest` | `NetworkDiagnosticsModel` live sampling & health alerts, reflected `NetworkDiagnosticsConfig`, `NetworkEditorExtension` via `EditorActionRegistry` / `EditorExtensionRegistry` |
| `EnetNetworkTest` | shared conformance suite (delivery modes, session handshake, redirect, heartbeat, `maxConnections`) over real UDP |
| `AsioNetworkTest` | TCP conformance, real OpenSSL 3.0.18 mTLS conformance & Cluster RPC, 4-lane `OwnedThread` sharding, live HTTP/1.1 control server, RFC 6455 `ws://` and encrypted `wss://` WebSocket conformance |
| `GnsNetworkTest` | IPv4/IPv6 conformance over encrypted UDP (X25519 + AES-256-GCM), `requireEncryption` gate, live encryption verification, `maxConnections`, heartbeats |
| `DedicatedServerTest` | two-instance headless dedicated-server graceful drain & redirect handover over ENet UDP and encrypted GNS UDP + HTTP control |
| `NetworkBenchmark` | scale, field delta, dormancy, split, AoI, multi-connection shared gather, resume token |

Baseline numbers are recorded in `engine/network/replication/bench/BASELINE.md`.

## Known limitations

- Lockstep deterministic physics (`PhysicsMathMode::Exact`) remains gated on enabling `CROSS_PLATFORM_DETERMINISTIC`
  in `plugins/jolt`; `NetworkLockstep` validates the contract via `DeterministicTraceRecorder` and a simplified
  deterministic simulation.
- Prediction currently ships opt-in kinematic/movement interfaces; automatic gameplay-specific input bit-packing
  and non-movement component prediction remain game-layer choices.
- `Network.Editor` currently ships the toolkit-independent `EditorCore` diagnostics model, reflected config, and
  actions; custom `EditorUi` chart widgets can bind directly to `NetworkDiagnosticsModel` when `SKY_BUILD_SANDBOX`
  is enabled.

## Dependencies

- Depends on: `Core` (`Framework` only in `NetworkWorld` / `Network.Editor` / `DedicatedServer`; `EditorCore` only in `Network.Editor`).
- Depended on by: `plugins/network-enet`, `plugins/network-asio`, `plugins/network-gns`, `tools/dedicated_server`.

