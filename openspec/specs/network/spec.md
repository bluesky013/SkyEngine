# network Specification

## Purpose

Define SkyEngine's network engine subsystem (`engine/network/{core,adaptor}`), consolidated transport plugin (`plugins/network/{udp,stream}`), and headless dedicated server (`tools/dedicated_server`): Core-only value-handle `ITransport`, `TransportRegistry`, and built-in `LoopbackTransport` with weak-net simulation (`Network`), multi-role `NetworkHost` threading/framing/security/lifecycle, delta-compressed `ReplicationHost` with spatial AoI and quantization, `PredictionHost` with lag compensation, World-integrated actor replication and Gameplay RPCs (`Network.World`), ENet UDP and optional Asio TLS/mTLS/WebSocket transports, and HTTP control-plane/cluster handover, governed by `SKY_BUILD_NETWORK`, `SKY_BUILD_NETWORK_PLUGIN`, and `SKY_BUILD_NETWORK_STREAM`.

## Requirements

### Requirement: Core-Only Value-Handle Transport Contract, Factory Registry & Loopback Simulator

`engine/network/core` (`Network`, STATIC, linking only `Core` and optional `3rdParty::lz4`) SHALL contain zero `Framework`, plugin, or render dependencies and SHALL define value-semantic generational `ConnectionId` handles, channel-based opaque-byte `ITransport` (never exposing raw sockets or raw connection/listener pointers across DLLs), explicit `DeliveryMode`s (`ReliableOrdered`, `ReliableUnordered`, `UnreliableSequenced`, `Unreliable` — unsupported modes fail explicitly without silent downgrade), capability descriptors (`NetworkCaps` including `maxPayload`, `unreliable`, `encryption`, `realSendSequence`, and `supportsPerLanePump`), single `Pump(sink, maxEvents, waitMs)` I/O advancement, mutex-protected `Singleton<TransportRegistry>` returning per-session owned `TransportPtr`s, and built-in `"loopback"` (`LoopbackTransport`) supporting programmable latency, jitter, loss, duplication, and reordering via `NetworkSimulatorConfig`.

#### Scenario: Concurrent PIE Worlds isolate transports and built-in loopback simulates weak networks

- **WHEN** two `NetworkWorldSession` instances run concurrently in one process (such as Listen Server and Client) or tests run with no external transport plugin loaded
- **THEN** each session acquires an independent `TransportPtr` from `TransportRegistry` without cross-session interference, stale `ConnectionId` generations are rejected, and `"loopback"` applies configured latency, loss, duplication, and reordering deterministically

### Requirement: NetworkHost Framing, Threading, Lifecycle & Fail-Closed Security

`NetworkHost` SHALL run headless across concurrent `NetworkRole`s (`Client`, `Server`, `Cluster`, `Control`), support `CallerPump` and `OwnedThread` (spawning per-lane `PumpLane`/`WakeupLane` workers with sharded `NetBufferPool` and per-lane FIFO queues while invoking user callbacks strictly on the caller thread in per-connection order), and drive timeouts, heartbeats, and bounded reconnect backoff from a monotonic clock independent of game time. Every packet SHALL carry a 2-byte `(logicalChannel, frameFlags)` header with `GetMaxUserPayload()` (`maxPayload - 2`) and `NetResult::PayloadTooLarge` enforcement, wire-decoded enums SHALL validate exclusive `Count` bounds without overwriting caller output, and `NetworkHost` SHALL default to a CSPRNG 256-bit `ResumeKeyRing` (supporting rotating `keyId`s, rejecting zero keys, expiry, replay, and `RevokeSession`), block channels `1..255` until `Hello`/`HelloAck` authentication, fail `Start()` when `requireEncryption == true` on plaintext transports, disconnect abusive peers with `DisconnectReason::Backpressure`, and expose `Accepting`/`Draining`/`Closed` lifecycle with `RedirectTo` handover and producer-first shutdown.

#### Scenario: OwnedThread multi-lane host enforces handshake gating, key rotation, drain redirect, and backpressure isolation

- **WHEN** an `OwnedThread` multi-lane host receives unauthenticated traffic on channels `1..255`, rotates `ResumeKeyRing` keys, isolates a rate-limit/queue-overflow peer, or enters `Draining` with `RedirectTo`
- **THEN** unauthenticated frames are dropped and counted before subsystem dispatch, rotated tokens validate once and reject replays/revocations, only the abusive peer disconnects with `Backpressure`, and `Draining` rejects new peers while redirecting active sessions until `Closed`

### Requirement: Authoritative Delta Replication, Spatial AoI, Quantization & Binary Replay

`ReplicationHost` and `SnapshotCodec` SHALL consume Framework-free `IReplicationSource` dense per-type field columns in deterministic order keyed by cross-module `ReplicationTypeId`, advance on a bounded monotonic fixed network tick, encode changed records once per tick into shared `TickSnapshotFrame` (`NetByteBlob`) deltas with per-field bitmasks, automatically fall back from `UnreliableSequenced` to `ReliableOrdered` when `!caps.unreliable`, check `Send()` before advancing baselines, track application-level ack baselines with full-snapshot repair and gapped-delta rejection (resetting client `lastApplied`/`ackBitfield` on reconnect), filter relevance via `ISpatialInterestIndex` (`UniformGridInterestIndex` enter/exit hysteresis, always-relevant overrides, and AoI-exit `Despawn`), enforce per-connection bandwidth budgets with anti-starvation priority boost and payload splitting, and provide `NetQuantize` codecs, `NetBitWriter`/`NetBitReader`, and deterministic `ReplayRecorder`/`ReplayPlayer`.

#### Scenario: Reliable-only fallback, AoI hysteresis, baseline repair, and binary replay converge cleanly

- **WHEN** a server replicates over a reliable-only transport (`!caps.unreliable`), drops/reorders snapshots across AoI enter/exit boundaries and client reconnects, and records frames into `ReplayRecorder`
- **THEN** state snapshots transmit over `ReliableOrdered`, sustained loss triggers full-snapshot repair while gapped deltas are ignored, reconnect converges without blackout, and `ReplayPlayer::SeekToTick`/`Step` reconstruct exact replica state while rejecting corrupt headers

### Requirement: Client-Side Prediction, Reconciliation & Server Lag Compensation

`PredictionHost` (in `engine/network/core`) SHALL sequence and redundantly bundle local player inputs, enforce a rolling token-bucket rate budget and bounded wrap-safe sequence lookahead on the server so input floods cannot accelerate simulation, apply immediate local prediction exclusively to locally controlled entities while remote entities interpolate via `AdaptiveInterpolationBuffer`, reconcile mispredictions via display-only `VisualErrorSmoother` blending, and evaluate rewound raycast and sphere-overlap queries in `LagCompensationSystem` over a strictly monotonic finite-timestamp `RewindHistoryBuffer`.

#### Scenario: Server rate-limits flooded inputs while client reconciles and lag compensation rewinds queries

- **WHEN** a client continuously floods multiple distinct inputs per server tick while another locally controlled entity mispredicts and the server executes a rewound hit query
- **THEN** the server caps sustained execution to the configured tick-rate budget, the client smoothly blends visual correction without snapping remote interpolated entities, and `LagCompensationSystem` evaluates against the rewound timestamp

### Requirement: World Replication, Gameplay RPCs & Simulation-Scoped Lifecycle

`engine/network/adaptor` (`Network.World.Static` / `Network.World`, gated by `SKY_BUILD_NETWORK`, with sole metadata owner `NetworkWorldModule` registering `NetworkWorldConfig` and `NetworkWorldSubSystem`) SHALL provide `ActorReplicationSource` (deterministic actor-UUID ordering, reflected field selection, per-field `QuantizedFieldSpec`, side-effect-free `OnRep` inside `ReplicationApplyScope`, and two-phase atomic `DynamicReplicatedComponent` supporting up to 64 self-describing typed slots), `NetworkWorldHost` / `NetworkWorldSession` (transmitting 128-bit actor UUIDs reliably, resolving structural spawns/despawns strictly during main-thread `PostTickApply()`, attaching `NetIdentityComponent` with `Authority`/`AutonomousProxy`/`SimulatedProxy` and `ownerSession`, late-join sync, and focal-actor `ViewerInterest`), and `NetworkRpcHost` (`CHANNEL_GAMEPLAY_RPC = 7`, exclusive `RpcKind::Count` bounds, owner-checked `Server`, targeted `Client`, and AoI-filtered `Multicast` RPCs). `NetworkWorldSubSystem` SHALL activate only when `World::IsSimulating()`, advance inbound networking and `PostTickApply()` in `PreTick()` and outbound sync in `Tick()`, and clear all cached `Actor*` tables on `OnWorldReset()` and `OnDetachFromWorld()`.

#### Scenario: PostTickApply spawns replicas, enforces Server RPC ownership, and clears caches on World reset

- **WHEN** a simulating client receives authoritative actor spawns and `DynamicReplicatedComponent` updates, a non-owner invokes an owner-required `Server` RPC, and `World::Reset()` subsequently runs
- **THEN** replicas appear only during `PostTickApply()` with exact 128-bit UUIDs and `AutonomousProxy`/`SimulatedProxy` roles triggering `OnRep`, non-owner `Server` RPCs are rejected, and `World::Reset()` clears all cached actor tables without use-after-free

### Requirement: Consolidated Transport Plugin & Headless Dedicated Server

`plugins/network` (`SKY_BUILD_NETWORK_PLUGIN`, omitted on mobile) SHALL host `Network.Transport.Udp.Static` / `Network.Transport.Udp` (`UdpTransport` registering `"udp"`/`"enet"`, Framework-free, refcounted `Singleton<EnetRuntime>`, honoring `maxConnections`, `maxPayload`, `ConnectionId` generation checks, `StopListen()`, live RTT, dual-stack IPv4/IPv6 macOS listen compatibility, and UDP control conformance) and optional `Network.Transport.Stream.Static` / `Network.Transport.Stream` (gated by explicit `SKY_BUILD_NETWORK_STREAM` and manifest `SKY_BUILD_NETWORK_STREAM_PLUGIN`, failing CMake with `FATAL_ERROR` when `asio` or `openssl` is absent; implementing `ASIO_NO_EXCEPTIONS` Framework-free `TcpTlsTransport` `"tcp"` with TLS 1.2+/mTLS hostname/IP verification and `WebSocketTransport` `"ws"` RFC 6455 `ws://`/`wss://`). `tools/dedicated_server` (`SkyDedicatedServer.Static` / `SkyDedicatedServer`, gated by `SKY_BUILD_NETWORK`, consuming `TransportRegistry` without linking transport plugins or Aurora/Sandbox) SHALL provide `ControlPlaneService` (`/healthz`, `/readyz`, `/metrics`, and fail-closed Bearer-authenticated `/admin/drain` & `/admin/redirect` with strict RFC 9112 framing), optional `AsioControlServer`, chunked `ClusterNode`, and `DedicatedServerHost` with acknowledged two-phase `EntityHandover`.

#### Scenario: Stream build enforces dependencies and dedicated servers execute fail-closed drain and EntityHandover

- **WHEN** `SKY_BUILD_NETWORK_STREAM=ON` configures without `asio`/`openssl`, or an orchestrator sends unauthenticated `/admin/*` requests and authorized drain/`HandoverActorToPeer` commands between two `SkyDedicatedServer` hosts
- **THEN** missing stream dependencies fail CMake immediately with `FATAL_ERROR`, unauthenticated `/admin/*` without a configured token returns `403 Forbidden`, and authorized handover restores state and ownership on the target server before despawning locally and redirecting the client preserving `SessionId`
