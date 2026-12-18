## ADDED Requirements

### Requirement: Factory-Based Transport Registry and Value-Handle Transport Contract
`engine/network/core` SHALL define a value-handle `ITransport` interface (operating exclusively via `ConnectionId` without exposing raw connection or listener pointers) and a mutex-protected cross-DLL `Singleton<TransportRegistry>` storing named transport factories returning owned `TransportPtr` instances with factory-owned deleters.

#### Scenario: Concurrent multi-World PIE isolation
- **WHEN** two `NetworkWorldSession` instances run concurrently in the same process (e.g., Listen Server World and Client World)
- **THEN** each session acquires its own independent `ITransport` instance from `TransportRegistry` without overwriting or destroying the other's transport state.

#### Scenario: Built-in loopback transport with network simulation
- **WHEN** no external transport plugin is loaded (including mobile builds or unit tests)
- **THEN** `TransportRegistry::Create("loopback", config)` succeeds and supports programmable latency, jitter, packet loss, duplication, and reordering via `NetworkSimulatorConfig`.

### Requirement: Single Plugin Domain and Explicit Build Contracts
Network transport plugins SHALL reside under a single `plugins/network` domain (`SKY_BUILD_NETWORK_PLUGIN`), with optional stream transport gated by explicit `SKY_BUILD_NETWORK_STREAM` and runtime manifest switch `SKY_BUILD_NETWORK_STREAM_PLUGIN`.

#### Scenario: No silent skips on enabled desktop backends
- **WHEN** `SKY_BUILD_NETWORK_STREAM=ON` is configured without `asio` or `openssl` in `3RD_PATH`
- **THEN** CMake configuration fails immediately with a descriptive `FATAL_ERROR` instead of silently skipping targets.

### Requirement: Fail-Closed Security and Handshake Gating
`NetworkHost` SHALL generate a CSPRNG 256-bit default `ResumeKeyRing` when none is supplied, reject all zero keys, include a per-host instance identifier in token nonces, count malformed frames against rate limits prior to dropping, maintain a single FIFO event queue per lane preserving wire ordering, and block inbound messages on channels `1..255` until the connection completes authentication (`Hello`/`HelloAck`).

#### Scenario: Unauthenticated channel message rejected
- **WHEN** a connected peer sends a message on `REPLICATION_STATE_CHANNEL`, `CHANNEL_WORLD_LIFECYCLE`, or `CHANNEL_GAMEPLAY_RPC` before completing `Hello`/`HelloAck`
- **THEN** `NetworkHost` drops the frame, increments protocol error counters, and never invokes subsystem handlers.

### Requirement: Simulation-Scoped World Lifecycle and Reset Safety
`NetworkWorldSubSystem` SHALL activate its `NetworkWorldSession` only when `World::IsSimulating()` is true, advance inbound networking and `PostTickApply()` in `PreTick()`, advance outbound synchronization in `Tick()`, copy all configuration fields including AoI radii, and clear all cached `Actor*` references on `OnWorldReset()` and `OnDetachFromWorld()`.

#### Scenario: World reset clears cached pointers cleanly
- **WHEN** `World::Reset()` is invoked while `NetworkWorldSubSystem` is attached
- **THEN** all cached actor tables in `ActorReplicationSource`, `NetworkWorldHost`, and `NetworkRpcHost` are cleared without use-after-free on subsequent ticks.

## MODIFIED Requirements

### Requirement: Host composes one backend per role
The host SHALL support concurrent `ITransport` instances addressed by `NetworkRole` (`Client`, `Server`, `Cluster`, `Control`), created per session through `TransportRegistry` factories rather than process-global backend singletons.

#### Scenario: Server hosts two roles concurrently
- **WHEN** a host is configured with a transport for `Server` and a transport for `Cluster`
- **THEN** both transports SHALL be active simultaneously and addressable by their role

### Requirement: Transport seam is expressed as connections and channels
The `ITransport` contract SHALL operate exclusively through value-semantic `ConnectionId` handles with channel-based sending. It SHALL NOT expose raw sockets, datagrams, `INetConnection*`, or `INetListener*` pointers across DLL boundaries. Payloads SHALL be opaque byte spans, and the transport layer SHALL NOT depend on any serialization format.

#### Scenario: Consumer sends bytes without serialization knowledge
- **WHEN** a consumer sends a payload on a channel
- **THEN** the transport SHALL treat the payload as opaque bytes and SHALL NOT interpret or serialize it

### Requirement: Backend registration is by role
Transports SHALL register named factories (`"loopback"`, `"udp"`, `"enet"`, `"tcp"`, `"ws"`) in `TransportRegistry`, and consumers SHALL instantiate per-session transports through `TransportRegistry::Create()` without referencing concrete plugin types.

#### Scenario: Transport resolved through the factory registry
- **WHEN** a session requests a transport by name or capability via `TransportRegistry`
- **THEN** it SHALL receive an owned `TransportPtr` without naming a concrete transport class

### Requirement: Snapshots are delta-compressed against a per-connection baseline
`SnapshotCodec` and `ReplicationHost` SHALL gather and encode changed records once per tick into a shared `TickSnapshotFrame` backed by immutable shared byte blobs (`NetByteBlob`) keyed by full 64-bit `(ReplicatedEntityId, ReplicationTypeId)`, automatically fall back from `UnreliableSequenced` to `ReliableOrdered` when `!caps.unreliable`, check `Send()` results before advancing baseline state, reset client `lastApplied` and `ackBitfield` on disconnect/reconnect, validate server ack bounds against `lastSent`, roll back baseline state on pending-window eviction, apply snapshots atomically in two phases, cap deferred snapshot retries, and send `Despawn` while clearing per-connection caches on AoI exit.

#### Scenario: Reliable-only transport replicates actors end-to-end
- **WHEN** a server uses a transport with `caps.unreliable == false` (such as WebSocket or TCP)
- **THEN** `ReplicationHost` SHALL transmit state snapshots over `ReliableOrdered` and clients SHALL converge to authoritative state

#### Scenario: Client reconnect converges immediately
- **WHEN** a client disconnects after applying sequence `N` and reconnects to a fresh server session starting at sequence `1`
- **THEN** `lastApplied` and `ackBitfield` SHALL reset on disconnect so subsequent deltas apply without blackouts

### Requirement: Client-side prediction, authoritative reconciliation, and server lag compensation
`PredictionHost` (in `engine/network/core`) SHALL sequence and redundantly bundle local player inputs, enforce a rolling token-bucket rate budget and bounded wrap-safe sequence lookahead on the server, apply immediate local prediction only for locally controlled entities while remotely replicated entities interpolate via `AdaptiveInterpolationBuffer`, reconcile mispredictions with display-only `VisualErrorSmoother` blending, and evaluate rewound raycast and sphere-overlap queries (`LagCompensationSystem`) over a strictly monotonic finite-timestamp `RewindHistoryBuffer`.

#### Scenario: Sustained multi-input flood cannot accelerate server simulation
- **WHEN** a client sends multiple distinct inputs on every server tick continuously
- **THEN** `PredictionHost` SHALL cap sustained execution to the configured tick rate budget rather than accelerating simulation

### Requirement: ENet backend honors configured limits, handle generations, RTT, and control conformance
`plugins/network/udp` (`UdpTransport`) SHALL honor `ListenDesc::maxConnections`, validate both `index` and `generation` on `ConnectionId`, handle `ENET_EVENT_TYPE_DISCONNECT_TIMEOUT`, clean up peer slots safely on reuse, maintain refcounted `Singleton<EnetRuntime>`, enforce `maxPayload`, support non-destructive `StopListen()`, report live peer RTT, keep `Network.Transport.Udp.Static` free of `Framework`, and pass UDP conformance including session handshake, heartbeat keep-alive, and `RedirectTo`.

#### Scenario: ENet rejects stale generation handles and completes UDP control conformance
- **WHEN** `UdpTransport` receives a mismatched generation handle or client/server complete `Hello`/`HelloAck`/`RedirectTo` over UDP
- **THEN** the stale handle SHALL return `NetResult::NotConnected` and control frames SHALL succeed over real UDP

### Requirement: Standalone Asio plugin implements TCP/mTLS, RFC 6455 WebSocket, and HTTP control server
`plugins/network/stream` (`SKY_BUILD_NETWORK_STREAM=ON`) SHALL implement `TcpTlsTransport` (TCP + OpenSSL TLS 1.2+/mTLS with hostname/IP verification, per-lane `PumpLane`/`WakeupLane`, connect timeout) and `WebSocketTransport` (RFC 6455 `ws://` and TLS `wss://`) without Boost or C++ exceptions (`ASIO_NO_EXCEPTIONS`), keeping `Network.Transport.Stream.Static` free of `Framework`. Non-blocking HTTP/1.1 `AsioControlServer` SHALL reside in `tools/dedicated_server`.

#### Scenario: Asio TLS/mTLS and WebSocket transports pass conformance
- **WHEN** client and server connect over mutual-TLS TCP or `ws://`/`wss://` WebSocket
- **THEN** transport conformance, hostname verification, and `requireEncryption = true` (for TLS/`wss://`) SHALL pass

### Requirement: Engine provides HTTP control plane, cluster async RPC, headless dedicated server, and editor diagnostics
`tools/dedicated_server` SHALL own `ControlPlaneService` (exposing `/healthz`, `/readyz`, `/metrics`, and fail-closed Bearer-authenticated `/admin/drain` & `/admin/redirect` with strict RFC 9112 framing and RapidJSON parsing), optional `AsioControlServer`, bounded chunked `ClusterNode`, and `DedicatedServerHost` running headless via `TransportRegistry` with zero Aurora/Sandbox/rendering dependencies and two-phase `EntityHandover`.

#### Scenario: Orchestrator executes live drain handover and fail-closed auth
- **WHEN** an orchestrator queries HTTP probes, submits unauthenticated `/admin/*` requests without a configured token, or triggers authorized `/admin/drain` + redirect between two `SkyDedicatedServer` instances
- **THEN** unauthenticated `/admin/*` without token SHALL return `403 Forbidden`, and authorized drain/redirect SHALL move clients preserving `SessionId` until the draining server reaches `Closed`

### Requirement: Engine provides dynamic property-bag replication and a script-agnostic value-handle facade
`Network.World` SHALL provide `DynamicReplicatedComponent` supporting up to 64 dynamically declared typed slots (`Bool`, `Int64`, `Float`, `Vec3`, `String`, `Bytes`) with a self-describing wire schema, finite-value validation, and two-phase atomic `ApplyAll()` integrated into `ActorReplicationSource`.

#### Scenario: Dynamic component replicates self-describing schema atomically
- **WHEN** a server mutates slots on `DynamicReplicatedComponent` and sends updates to a fresh replica
- **THEN** the replica SHALL auto-declare missing slots atomically and reject malformed payloads without partial mutation

## REMOVED Requirements

### Requirement: GNS backend provides encrypted reliable and unreliable UDP transport
**Reason**: Removed in favor of the single consolidated `plugins/network` domain (`udp` + optional `stream`, with future QUIC slot).
**Migration**: Use `"udp"` (`plugins/network/udp`) or `"tcp"`/`"ws"` (`plugins/network/stream` with TLS/mTLS).

### Requirement: Lockstep supports chunked resync, rollback CPU budget, and deterministic traces
**Reason**: Removed unused lockstep/rollback subsystem from core networking to focus on authoritative state replication and client prediction.
**Migration**: Use authoritative `ReplicationHost` + `PredictionHost`.

### Requirement: Source is adaptable by both the component model and the ECS
**Reason**: Removed unused `engine/network/ecs` adapter; `IReplicationSource` remains Framework-free in `engine/network/core` while `engine/network/adaptor` provides `ActorReplicationSource`.
**Migration**: Implement `IReplicationSource` directly if a custom simulation backend is needed.

### Requirement: Peers exchange input frames and simulate deterministically
**Reason**: Lockstep simulation mode removed from `engine/network/core`.
**Migration**: Use `ReplicationHost` and `PredictionHost`.

### Requirement: Input frames are ordered and complete
**Reason**: Lockstep simulation mode removed from `engine/network/core`.
**Migration**: Use `PredictionHost` input sequencing.

### Requirement: Input delay is configurable
**Reason**: Lockstep simulation mode removed from `engine/network/core`.
**Migration**: Use `PredictionHost` local input prediction.

### Requirement: A reconnecting peer resynchronizes
**Reason**: Lockstep simulation mode removed from `engine/network/core`.
**Migration**: Reconnecting peers receive full snapshots from `ReplicationHost`.

### Requirement: Rollback resimulates corrected frames
**Reason**: Deterministic rollback mode removed from `engine/network/core`.
**Migration**: Use `PredictionHost` reconciliation replay.

### Requirement: Rollback depth is bounded
**Reason**: Deterministic rollback mode removed from `engine/network/core`.
**Migration**: Use `PredictionHost` bounded unacked input buffer.

### Requirement: Rollback is used only in deterministic mode
**Reason**: Deterministic rollback mode removed from `engine/network/core`.
**Migration**: Use `PredictionHost`.
