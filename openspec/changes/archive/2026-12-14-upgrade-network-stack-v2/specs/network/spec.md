## MODIFIED Requirements

### Requirement: Defined apply point and host-owned lifecycle

The network host (`NetworkWorldHost` / `NetworkWorldSession`) SHALL transmit full 128-bit actor UUIDs on a reliable channel and resolve structural actor creation and removal exclusively during an explicit `PostTickApply()` phase on the main thread outside `World::Tick()`. `ActorReplicationSource` SHALL track per-actor dirty revisions, support per-field quantization, and only attach or remove replica components on actors that already exist. `Network.World` SHALL provide the unique runtime module owner registering `NetworkWorldConfig` metadata and `NetworkWorldSubSystem` with `WorldSubSystemRegistry`.

#### Scenario: Spawn applied after tick

- **WHEN** a client receives an authoritative actor spawn message during network update
- **THEN** the actor SHALL NOT be created until `PostTickApply()` runs, at which point it SHALL appear in the `World` with the exact authoritative 128-bit `Uuid`

#### Scenario: NetworkWorldSubSystem attaches to a World from reflected config

- **WHEN** `Network.World` registers `NetworkWorldConfig` metadata and `NetworkWorldSubSystem`
- **THEN** `WorldSubSystemRegistry` SHALL validate config and instantiate the subsystem without render or editor dependencies

### Requirement: Host composes one backend per role

The host SHALL support concurrent backends addressed by `NetworkRole` (`Client`, `Server`, `Cluster`, `Control`), allowing more than one backend to be active at a time with role-specific transports registered through `NetworkBackendRegistry`.

#### Scenario: Server hosts two roles concurrently

- **WHEN** a host is configured with a backend for `Server` and a backend for `Cluster`
- **THEN** both backends SHALL be active simultaneously and addressable by their role

### Requirement: Host serializes backend access in OwnedThread mode

When the host runs in `OwnedThread` mode, it SHALL serialize all non-thread-safe backend access (`Send`, `Close`, `Listen`, `Connect`, and `ProcessReconnect`) onto the owning I/O worker thread via value-based connection IDs, recycle packet buffers through `NetBufferPool`, invoke `Wakeup()` / `WakeupLane()` when supported, and spawn per-lane I/O workers when the backend advertises `supportsPerLanePump == true` and `laneCount > 1`.

#### Scenario: Non-thread-safe backend under OwnedThread

- **WHEN** a backend with `threadSafeSend == false` runs in `OwnedThread` mode and the caller issues `Listen`, `Connect`, `Send`, `Disconnect`, or triggers auto-reconnect
- **THEN** the host SHALL marshal those operations onto the I/O worker thread without concurrent backend access from the caller thread

#### Scenario: Multi-lane pumping preserves per-connection order and recycles buffers

- **WHEN** `AsioTcpTlsBackend` runs with `ioLaneCount = 4` under `NetworkHost` (`OwnedThread`, `laneCount = 4`)
- **THEN** connections SHALL distribute across lanes, per-connection message order SHALL be preserved, callbacks SHALL run on the caller thread, and `GetStats().poolHits` SHALL be greater than zero

### Requirement: Host exposes an explicit lifecycle state machine

The host SHALL expose lifecycle states `Accepting`, `Draining`, and `Closed`. While `Draining`, the host SHALL reject new incoming connections by closing them at the underlying transport before dropping host tracking, while keeping existing sessions served until all active connections end or a configured drain timeout elapses, at which point the host SHALL close any remaining connections and transition to `Closed`.

#### Scenario: Drain closes new connections at the transport and transitions to Closed

- **WHEN** the host enters `Draining` with a timeout, rejects a new peer, and either all active connections end or the timeout elapses
- **THEN** the rejected peer SHALL observe a disconnect, active sessions SHALL continue until completion or timeout, and the host SHALL transition to `Closed`

### Requirement: Snapshots are delta-compressed against a per-connection baseline

`SnapshotCodec` and `ReplicationHost` SHALL gather and encode changed records once per tick into a shared `TickSnapshotFrame` keyed by full 64-bit `(ReplicatedEntityId, ReplicationTypeId)`. Server snapshots SHALL carry a `baseSequence` and delta-compress against each connection's acknowledged baseline using selective 32-bit `ackBitfield` tracking (re-emitting fields whose latest value differs from in-flight sends). Dormant ticks with no changed records SHALL emit no snapshot and SHALL NOT advance `lastSent`.

#### Scenario: Multiple connections share one source gather per tick

- **WHEN** a server tick builds snapshots for multiple connected clients
- **THEN** `IReplicationSource::ForEachRecord` SHALL be invoked once for that tick and full 64-bit entity keys SHALL never collide

#### Scenario: Idle ticks and single dropped snapshot recover without false gaps

- **WHEN** idle ticks pass with no changes or a single delta snapshot is lost in transit
- **THEN** idle ticks SHALL NOT advance `lastSent`, and the next delta built from the unadvanced acknowledged baseline SHALL self-heal on the client without waiting for `baselineRepairTicks`

### Requirement: Gapped deltas are ignored and not acknowledged

A client SHALL apply a delta only when its `sequence` advances past `lastApplied` and its `baseSequence <= lastApplied` (or when marked `full`). A delta whose `baseSequence` exceeds `lastApplied` SHALL be ignored and SHALL NOT be acknowledged, so the server's repair path triggers instead of leaving the client desynchronized.

#### Scenario: Delta referencing an unapplied baseline is ignored

- **WHEN** a client receives a non-full delta whose `baseSequence` is greater than `lastApplied`
- **THEN** the client SHALL ignore it without acknowledging, and SHALL resume once a compatible delta or full snapshot arrives

### Requirement: Resume tokens are stateless, signed, and expiring

`ResumeKeyRing` SHALL manage rotating 256-bit HMAC-SHA256 signing keys addressed by `keyId` with per-key expiration and constant-time signature verification so any server holding the shared key ring can validate tokens without a directory lookup. `NetworkHost` SHALL reject expired, tampered, replayed, or revoked (`RevokeSession`) resume tokens.

#### Scenario: Key rotation, replay protection, and revocation

- **WHEN** a server rotates its active key from `keyId = 1` to `keyId = 2`, a token from `keyId = 1` is presented once, then replayed or belonging to a revoked session
- **THEN** the first presentation SHALL succeed before expiry, new tokens SHALL sign under `keyId = 2`, and replayed or revoked tokens SHALL be rejected

### Requirement: Message size limits are exposed

The transport SHALL expose `maxPayload`, and `NetworkHost::GetMaxUserPayload` SHALL expose the usable user payload limit after subtracting the 2-byte host frame header so higher layers can pack within the effective limit and reject oversized sends with `NetResult::PayloadTooLarge`.

#### Scenario: Upper layer packs within the effective user payload limit

- **WHEN** a higher layer queries `NetworkHost::GetMaxUserPayload`
- **THEN** the host SHALL return `maxPayload - HOST_FRAME_HEADER_SIZE` and reject any send exceeding that limit with `NetResult::PayloadTooLarge`

## ADDED Requirements

### Requirement: Logical channels are framed and multiplexed independently of physical channels

`NetworkHost` SHALL prepend a 2-byte host frame header `(logicalChannel, frameFlags)` to every packet, strip and validate it on receive (rejecting truncated frames or unknown flags and incrementing `protocolErrors`), and dispatch by `RegisterChannelHandler` / `UnregisterChannelHandler` while rejecting duplicate or control-channel registrations. Backends SHALL map outbound sends strictly by `DeliveryMode` rather than logical channel IDs. Lifecycle notifications SHALL support multiple observers with symmetric unregistration on subsystem destruction.

#### Scenario: Subsystems coexist on reserved logical channels over four-channel ENet

- **WHEN** control, replication, world lifecycle, and cluster subsystems share one `NetworkHost` over ENet
- **THEN** each logical channel SHALL route exclusively to its registered handler without physical channel rejection, and subsystem destruction SHALL unregister handlers and observers cleanly

### Requirement: Wire protocol enums validate explicit exclusive bounds

Every wire-decoded protocol enum SHALL declare an exclusive `Count` sentinel without changing existing values, and binary decoding SHALL check `[firstValid, Count)` before casting; invalid values SHALL be rejected without overwriting caller outputs.

#### Scenario: Out-of-range message type byte is rejected

- **WHEN** a peer receives a control, replication, prediction, lockstep, or cluster frame with type `0`, `Count`, or `255`
- **THEN** decoding SHALL fail safely without modifying valid caller state

### Requirement: Spatial AoI, anti-starvation scheduling, and deterministic quantization

`NetworkReplication` SHALL provide `ISpatialInterestIndex` (`UniformGridInterestIndex`) with enter/exit radius hysteresis and always-relevant overrides, anti-starvation priority boost for deferred entities, and deterministic `NetQuantize` codecs (bounded float16, half-float16, bounded Vec3, 32-bit octahedral normals, and 48-bit smallest-three quaternions) usable directly and on reflected `ActorReplicationSource` fields.

#### Scenario: Hysteresis, starvation boost, and quantized reflected fields work together

- **WHEN** entities cross enter/exit AoI boundaries, exceed per-tick bandwidth budgets, or register a `QuantizedFieldSpec` on `ActorReplicationSource`
- **THEN** boundary hysteresis SHALL prevent visibility thrashing, deferred entities SHALL gain priority until sent, and quantized fields SHALL shrink wire payloads while round-tripping within tolerance

### Requirement: Host enforces encryption gating, per-connection backpressure isolation, and rate limiting

`NetworkHost::Start()` SHALL fail when `requireEncryption == true` and any attached `Client` or `Server` backend reports `encryption == false`. Inbound queues SHALL enforce per-connection quotas and packet/byte rate limits, disconnecting only abusive peers with `DisconnectReason::Backpressure`.

#### Scenario: Plaintext backend rejected and abusive peer isolated

- **WHEN** `requireEncryption == true` with an unencrypted backend, `Start()` SHALL return false; and when one peer exceeds its queue quota or rate limit, only that peer SHALL be disconnected with `DisconnectReason::Backpressure`

### Requirement: Client-side prediction, authoritative reconciliation, and server lag compensation

`NetworkPrediction` SHALL sequence and redundantly bundle local player inputs (`PredictionHost`), apply immediate local prediction only for locally controlled entities while remotely replicated entities remain interpolated (`AdaptiveInterpolationBuffer`), validate and deduplicate inputs on the server, reconcile mispredictions by restoring authoritative state and replaying unacknowledged inputs with display-only `VisualErrorSmoother` blending, and evaluate rewound raycast and sphere-overlap queries (`LagCompensationSystem`) over a clamped `RewindHistoryBuffer`.

#### Scenario: Redundant input recovery, replay reconciliation, and rewound hit query

- **WHEN** a client input packet is dropped, an authoritative state triggers reconciliation, or the server runs `RaycastRewound` within the rewind window
- **THEN** redundant inputs SHALL recover without stalling, client reconciliation SHALL replay unacknowledged inputs while smoothing display offset only, and `RaycastRewound` SHALL hit entities at their historical interpolated positions

### Requirement: Lockstep supports chunked resync, rollback CPU budget, and deterministic traces

`LockstepHost` SHALL fragment oversized resynchronization states into ordered reliable chunks validated against a bounded transfer size, enforce `rollbackBudgetMs` (triggering resync on overrun and recording `LockstepStats`), and provide `DeterministicTraceRecorder` / `CompareTraces` to pinpoint the first divergent frame.

#### Scenario: Large state resyncs in chunks and divergent trace identifies exact frame

- **WHEN** authoritative state exceeds `GetMaxUserPayload()` or two peer traces diverge at frame `K`
- **THEN** resync SHALL reassemble exact state across chunks within payload limits, and `CompareTraces` SHALL report `firstDivergentFrame == K`

### Requirement: ENet backend honors configured limits, handle generations, RTT, and control conformance

`EnetBackend` SHALL honor `ListenDesc::maxConnections`, validate both `index` and `generation` in `GetConnection`, report live peer RTT from `GetRttMs()`, keep `EnetNetwork.Static` free of `Framework`, and pass UDP conformance including session handshake, heartbeat keep-alive, and `RedirectTo`.

#### Scenario: ENet rejects stale generation handles and completes UDP control conformance

- **WHEN** `GetConnection` receives a mismatched generation handle or client/server complete `Hello`/`HelloAck`/`RedirectTo` over UDP
- **THEN** the stale handle SHALL return `nullptr` and control frames SHALL succeed over real UDP

### Requirement: GNS backend provides encrypted reliable and unreliable UDP transport

`plugins/network-gns` SHALL implement `INetBackend` over Valve GameNetworkingSockets with enforced encryption (`encryption = true`, `k_ESteamNetworkingConfig_Unencrypted = 0`), reliable and unreliable modes over IPv4/IPv6, `maxConnections` enforcement, live RTT, `realSendSequence = true`, cross-DLL `Singleton<GnsRuntime>`, and `GnsNetwork.Static` free of `Framework`.

#### Scenario: Encrypted UDP conformance and encryption gate pass on IPv4 and IPv6

- **WHEN** client and server connect via `GnsBackend` with `requireEncryption = true`
- **THEN** IPv4/IPv6 conformance SHALL pass, `IsConnectionEncrypted` SHALL report true, and connections beyond `maxConnections` SHALL be rejected

### Requirement: Standalone Asio plugin implements TCP/mTLS, RFC 6455 WebSocket, and HTTP control server

`plugins/network-asio` SHALL implement `AsioTcpTlsBackend` (TCP + OpenSSL TLS/mTLS, per-lane `PumpLane`, `wakeupSupport = true`, `realSendSequence = true`), `AsioWebSocketBackend` (RFC 6455 `ws://` and TLS `wss://`), and non-blocking HTTP/1.1 `AsioControlServer` without Boost or C++ exceptions, keeping `AsioNetwork.Static` free of `Framework` and `NetworkCluster`.

#### Scenario: Asio TLS/mTLS and WebSocket backends pass conformance

- **WHEN** client and server connect over mutual-TLS TCP or `ws://`/`wss://` WebSocket
- **THEN** backend conformance and `requireEncryption = true` (for TLS/`wss://`) SHALL pass

### Requirement: Engine provides HTTP control plane, cluster async RPC, headless dedicated server, and editor diagnostics

`NetworkControl` SHALL expose `/healthz`, `/readyz`, `/metrics` (Prometheus), and Bearer-authenticated `/admin/drain` & `/admin/redirect`. `NetworkCluster` SHALL provide timeout-aware async request/response and event RPC (including key-ring push and session revocation) over `CHANNEL_CLUSTER_RPC`. `SkyDedicatedServer` SHALL run headless with zero Aurora/Sandbox/rendering dependencies and support graceful drain/redirect handover over ENet or GNS. `Network.Editor` SHALL expose reflected `NetworkDiagnosticsConfig`, `NetworkDiagnosticsModel`, and `NetworkEditorExtension` via `EditorActionRegistry` without reverse dependencies from `Network` core.

#### Scenario: Orchestrator executes live drain handover and editor diagnostics reflect host metrics

- **WHEN** an orchestrator queries HTTP probes and triggers `/admin/drain` + redirect between two `SkyDedicatedServer` instances, or `NetworkEditorExtension` samples a `NetworkHost`
- **THEN** the client SHALL reconnect preserving its `SessionId`, the draining server SHALL reach `Closed`, and editor diagnostics SHALL expose live telemetry and registered chrome actions
