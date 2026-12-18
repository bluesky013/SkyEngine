---
title: "Network Module"
description: "Consolidated 2-layer engine networking subsystem: value-handle ITransport, factory TransportRegistry, built-in LoopbackTransport with impairment simulator, NetworkHost, Replication, Prediction/LagCompensation, and World integration."
module: "network"
updated: "2026-12-18"
---

## Overview

`engine/network` is an engine subsystem following SkyEngine's `core` + `adaptor` layout (matching `engine/audio` and
`engine/animation`). Concrete OS/socket transports live in the single consolidated plugin
[Network Transports Plugin](../plugins/network.md), and cloud orchestrator control/cluster tooling lives in
`tools/dedicated_server`.

| Target | Directory | Links | Contents |
|---|---|---|---|
| `Network` | `engine/network/core` | `Core` (+ optional `3rdParty::lz4`) | pure value-handle `ITransport`, cross-DLL factory `TransportRegistry`, built-in `LoopbackTransport` + `NetworkSimulatorConfig`, `NetworkHost`, `NetBufferPool`, CSPRNG 256-bit `ResumeKeyRing`, `SnapshotCodec` / `ReplicationHost` / `UniformGridInterestIndex` / `NetQuantize` / `NetBitStream` / `NetworkReplay`, `PredictionHost` / `AdaptiveInterpolationBuffer` / `LagCompensationSystem` |
| `Network.World.Static` / `Network.World` | `engine/network/adaptor` | `Network`, `Framework` | `ActorReplicationSource` (`SET_REPLICATED`, `ReplicationCondition`, `OnRep`, quantization, `Capture/RestoreActorState`), `NetIdentityComponent`, `DynamicReplicatedComponent` (self-describing v2 wire format), `NetworkWorldHost` (auth-gated paced late-join sync), `NetworkRpcHost` (owner + AoI-filtered RPCs), `NetworkWorldSession`, `NetworkWorldSubSystem` (`StartSimulation`/`StopSimulation`/`PreTick`/`Tick`/`OnWorldReset`), `NetworkWorldModule` (unique metadata owner) |
| `Network.Transport.Udp.Static` / `Network.Transport.Udp` | `plugins/network/udp` | `Network`, `3rdParty::enet` | ENet UDP transport registering `"udp"` / `"enet"` factories in `TransportRegistry` |
| `Network.Transport.Stream.Static` / `Network.Transport.Stream` | `plugins/network/stream` | `Network`, `3rdParty::asio`, `3rdParty::openssl` | Optional (`SKY_BUILD_NETWORK_STREAM=ON`) TCP/mTLS (`"tcp"`) and RFC 6455 WebSocket (`"ws"`) transports with `ASIO_NO_EXCEPTIONS` |
| `SkyDedicatedServer.Static` / `SkyDedicatedServer` | `tools/dedicated_server` | `Core`, `Framework`, `Network`, `Network.World.Static` | Headless dedicated server, fail-closed `ControlPlaneService` (+ optional `AsioControlServer`), chunked `ClusterNode`, bidirectional cluster mesh, and two-phase `EntityHandover` |

```mermaid
graph LR
    Core["Core"] --> Network["Network (engine/network/core)"]
    Network --> NetworkWorld["Network.World (engine/network/adaptor + Framework)"]
    Network --> UdpPlugin["Network.Transport.Udp (plugins/network/udp)"]
    Network --> StreamPlugin["Network.Transport.Stream (plugins/network/stream, optional)"]
    NetworkWorld --> DedicatedServer["SkyDedicatedServer (tools/dedicated_server)"]
```

## Transport Contract & Registry

- **`ITransport`**: pure value-handle contract (`ConnectionId`, `Listen`/`StopListen`/`GetListenAddress`, `Connect`, `Pump`/`PumpLane`, `Wakeup`/`WakeupLane`, `Send`, `Close`, `GetRttMs`). No raw `INetConnection*` or `INetListener*` pointers cross DLL boundaries.
- **`TransportRegistry`**: cross-DLL `Singleton<TransportRegistry>` protected by mutex, storing factory descriptors (`TransportFactoryDescriptor`) that create independent per-session `TransportPtr` instances with DLL-safe deleters. Always includes built-in `"loopback"`.
- **`LoopbackTransport` & `LoopbackHub`**: built-in zero-socket transport supporting single-process PIE multi-world testing and deterministic impairment simulation (`NetworkSimulatorConfig`: latency, jitter, packet loss, duplication, reordering).

## Logical Channel Map

| Logical channel | Constant | Owner |
|---|---|---|
| `0` | `CONTROL_CHANNEL` | `NetworkHost` (`Hello` / `HelloAck` / `Heartbeat` / `Redirect`) |
| `1` | `REPLICATION_STATE_CHANNEL` | `ReplicationHost` (snapshots; auto-falls back to `ReliableOrdered` on reliable-only transports) |
| `2` | `REPLICATION_EVENT_CHANNEL` | `ReplicationHost` (`ReliableOrdered` spawn / despawn / selective ack) |
| `3` | `PREDICTION_INPUT_CHANNEL` | `PredictionHost` (redundant inputs / authoritative state) |
| `4` | (reserved) | Reserved |
| `5` | `CHANNEL_WORLD_LIFECYCLE` | `NetworkWorldHost` (`ReliableOrdered` 128-bit UUID actor spawn / despawn) |
| `6` | `CHANNEL_CLUSTER_RPC` | `ClusterNode` (`tools/dedicated_server`, chunked async RPC / events) |
| `7` | `CHANNEL_GAMEPLAY_RPC` | `NetworkRpcHost` (`Server` / `Client` / `Multicast` authority-checked Actor RPCs) |
| `8..15` | (reserved) | Reserved for future engine network subsystems |
| `16..255` | `CHANNEL_USER_BASE+` | Application / custom channels |

## World Integration

- `NetworkWorldSession` composes per-world `ITransport` (via `TransportRegistry::Create`), optional `UniformGridInterestIndex` (active when `aoiEnterRadius > 0`), `NetworkHost`, `ActorReplicationSource`, `ReplicationHost`, `NetworkWorldHost`, and `NetworkRpcHost`.
- Auto-registers `TransformComponent` (`translation`/`rotation`/`scale`), `NetIdentityComponent`, and `DynamicReplicatedComponent` on `Start()`.
- `NetworkWorldSubSystem` activates its session strictly during `StartSimulation()` / `StopSimulation()` (never opening sockets in edit mode), automatically runs `PreTick()` / `Tick()`, and clears tracked actors cleanly on `OnWorldReset()`.
- `Network.World` is listed in `configs/modules_game.json`, `configs/modules_editor.json`, `configs/modules_asset_tool.json`, and `engine/templates/game/configs/modules_game.json` with `buildOption: "SKY_BUILD_NETWORK"` and optional transport dependencies `["Network.Transport.Udp", "Network.Transport.Stream"]`.

## Configuration Switches

| Switch | Source | Default | Meaning |
|---|---|---|---|
| `SKY_BUILD_NETWORK` | `cmake/options.cmake` | `ON` | Enables `Network.World.Static` / `Network.World` and desktop `SkyDedicatedServer` (`Network` core always builds) |
| `SKY_BUILD_NETWORK_PLUGIN` | `plugins/plugins.json` | `ON` | Enables `plugins/network` (`Network.Transport.Udp`, skipped on mobile) |
| `SKY_BUILD_NETWORK_STREAM` | `cmake/options.cmake` | `OFF` | Explicitly enables `plugins/network/stream` (`tcp`/`ws`) and `AsioControlServer`; fails with `FATAL_ERROR` if `asio` or `openssl` is missing |

## Tests and Benchmarks

- `NetworkTest`: transport contract, `TransportRegistry`, `LoopbackTransport` simulator, `NetworkHost` security/framing/lanes/lifecycle/auth gate, CSPRNG `ResumeKeyRing`, `SnapshotCodec` atomic apply & selective ack, `ReplicationHost` reliable fallback & AoI despawn, `PredictionHost` token-bucket anti-speed-hack & `LagCompensationSystem`.
- `NetworkWorldTest`: reflection replication, `ReplicationCondition::OwnerOnly`, `DynamicReplicatedComponent` self-describing v2 sync, single-process PIE 1-server + 2-client test, paced late-join sync, `NetworkRpcHost`, `NetworkWorldSubSystem` simulation lifecycle & `World::Reset()`.
- `NetworkUdpTransportTest`: real IPv4/IPv6 UDP conformance, ephemeral ports, keep-alive, idempotent refcounted `Shutdown()`.
- `NetworkStreamTransportTest` (when `SKY_BUILD_NETWORK_STREAM=ON`): TCP, OpenSSL mTLS + hostname verification, 4-lane `OwnedThread`, RFC 6455 `ws://` and `wss://` conformance.
- `DedicatedServerTest`: fail-closed `ControlPlaneService`, chunked `ClusterNode`, bidirectional cluster mesh, graceful drain/redirect, two-phase `EntityHandover`, and optional live `AsioControlServer` + WebSocket transport.
- `NetworkBenchmark`: replication encode/delta/AoI/LZ4/multi-connection throughput benchmark (`engine/network/core/bench/BASELINE.md`).
