# network Specification

## Purpose

Define transport, sessions, tick synchronization, replication and supported simulation models.
## Requirements
### Requirement: Deterministic batch iteration in the source

The framework replication source SHALL iterate replicated components grouped by type, in an order that is deterministic and independent of actor/component container layout. The source SHALL build this view itself (`World` exposes only the actor list; no per-type index is added to the framework).

#### Scenario: Grouped by type

- **WHEN** the replication source builds a snapshot over the framework world
- **THEN** it SHALL iterate replicated components grouped by type, not per-actor

#### Scenario: Layout-independent order

- **WHEN** actors or components are added and removed so container order changes
- **THEN** the replication iteration order SHALL remain stable (ordered by stable actor id)

### Requirement: Framework implements the replication seam

The framework SHALL provide an `IReplicationSource` implementation over `Actor`/`ComponentBase` that the same algorithm can use as the ECS adapter, without the algorithm depending on `Framework`.

#### Scenario: Same algorithm, framework source

- **WHEN** a replication source is provided by the framework component model
- **THEN** the replication algorithm SHALL operate over it without source-specific branching

### Requirement: Field selection from metadata

The framework replication source SHALL select replicated fields from the component reflection metadata and encode/apply them through the existing reflection and binary serialization.

#### Scenario: Unmarked fields are not replicated

- **WHEN** a component member is not marked replicated
- **THEN** its value SHALL NOT be encoded

#### Scenario: Marked fields use reflection

- **WHEN** a replicated field is encoded or applied
- **THEN** it SHALL use the existing reflection member and binary archive for its type

### Requirement: Defined apply point and host-owned lifecycle

The network host (`NetworkWorldHost` / `NetworkWorldSession`) SHALL transmit full 128-bit actor UUIDs on a reliable channel and resolve structural actor creation and removal exclusively during an explicit `PostTickApply()` phase on the main thread outside `World::Tick()`. `ActorReplicationSource` SHALL track per-actor dirty revisions, support per-field quantization, and only attach or remove replica components on actors that already exist. `Network.World` SHALL provide the unique runtime module owner registering `NetworkWorldConfig` metadata and `NetworkWorldSubSystem` with `WorldSubSystemRegistry`.

#### Scenario: Spawn applied after tick

- **WHEN** a client receives an authoritative actor spawn message during network update
- **THEN** the actor SHALL NOT be created until `PostTickApply()` runs, at which point it SHALL appear in the `World` with the exact authoritative 128-bit `Uuid`

#### Scenario: NetworkWorldSubSystem attaches to a World from reflected config

- **WHEN** `Network.World` registers `NetworkWorldConfig` metadata and `NetworkWorldSubSystem`
- **THEN** `WorldSubSystemRegistry` SHALL validate config and instantiate the subsystem without render or editor dependencies

### Requirement: Side-effect-free apply

Applying replicated values SHALL NOT trigger gameplay side effects (for example component reconstruction on a field setter).

#### Scenario: Apply does not reconstruct

- **WHEN** a replicated field whose setter would normally rebuild state is applied on a client replica
- **THEN** the apply SHALL suppress that side effect

### Requirement: Client replicas are read-only

Clients SHALL apply received state and SHALL NOT propagate applied state as an authoritative change; authority SHALL be owned by the network layer.

#### Scenario: Applied state does not echo upstream

- **WHEN** a client applies replicated state
- **THEN** the applied value SHALL NOT be sent upstream as an authoritative change

### Requirement: Components declare which fields replicate

A component SHALL be able to mark a subset of its serialized fields as replicated, and non-marked fields SHALL NOT be sent to clients.

#### Scenario: Unmarked fields stay server-only

- **WHEN** a component has a field not marked as replicated
- **THEN** that field's value SHALL NOT appear in any replication message

### Requirement: Replication reuses the existing reflection and binary serialization

Replicated-field metadata SHALL be built on the existing reflection system and component binary serialization rather than a separate serialization path.

#### Scenario: Replicated serialization uses existing types

- **WHEN** a replicated field of a registered type is encoded
- **THEN** it SHALL use the existing reflection and binary archive types for that type

### Requirement: Clients create and destroy replicas from replication messages

The client SHALL create a replica for an entity on spawn and remove it on despawn, driven by replication messages rather than by load-time world data.

#### Scenario: Replica created on spawn

- **WHEN** the client receives a spawn for a replicated entity
- **THEN** the client SHALL instantiate the entity and its replicated components

#### Scenario: Replica removed on despawn

- **WHEN** the client receives a despawn for a replicated entity
- **THEN** the client SHALL remove that entity and its replicated components

### Requirement: Delta state uses a replicated-field bitmask

Each replicated component SHALL encode its delta as a bitmask of changed replicated fields followed by the changed values, so unchanged fields are omitted.

#### Scenario: Only changed fields are encoded

- **WHEN** one replicated field of a component changes
- **THEN** the encoded delta SHALL contain that field's bit and value and SHALL omit the unchanged fields

### Requirement: Network core is interface-, data-, and backend-agnostic logic only

`engine/network` SHALL contain interfaces, data types, and backend-agnostic host logic, and SHALL link `Core` only. It SHALL NOT include or link `Framework`, any plugin, or any render/Aurora target.

#### Scenario: Core builds without world or plugin dependencies

- **WHEN** the `Network` target is built
- **THEN** it SHALL link only `Core` and SHALL NOT include `framework/world` or any plugin header

### Requirement: Host is drivable without a World or render stack

The network host SHALL advance through an explicit update entry point that does not depend on a `World`, `IWorldSubSystem`, a window, or any render target, so a dedicated server can run it from a plain module loop.

#### Scenario: Dedicated server host without a world

- **WHEN** a process with no `World` and no render target creates a host and calls its update entry point each tick
- **THEN** the host SHALL process inbound and outbound traffic without error

### Requirement: Host composes one backend per role

The host SHALL support concurrent backends addressed by `NetworkRole` (`Client`, `Server`, `Cluster`, `Control`), allowing more than one backend to be active at a time with role-specific transports registered through `NetworkBackendRegistry`.

#### Scenario: Server hosts two roles concurrently

- **WHEN** a host is configured with a backend for `Server` and a backend for `Cluster`
- **THEN** both backends SHALL be active simultaneously and addressable by their role

### Requirement: Backends implement a single pump primitive

Every backend SHALL implement `Pump(sink, maxEvents, waitMs)` as its only I/O advancement entry point, where `waitMs == 0` means non-blocking and `waitMs > 0` may block for at most `waitMs`.

#### Scenario: Pump does not block when waitMs is zero

- **WHEN** `Pump` is called with `waitMs == 0`
- **THEN** it SHALL return promptly after processing currently ready events

### Requirement: Host owns the threading policy

The host SHALL support a `CallerPump` mode that calls `Pump` on the caller thread and an `OwnedThread` mode that runs `Pump` on a host-owned I/O thread, without changing the backend contract.

#### Scenario: Same backend runs under either mode

- **WHEN** the same backend is used first in `CallerPump` mode and then in `OwnedThread` mode
- **THEN** both modes SHALL deliver events and accept sends without backend-specific code changes

### Requirement: User callbacks are invoked only on the caller thread

In all threading modes, user callbacks SHALL be invoked only during the host update on the calling thread, in event arrival order, and never on a backend or I/O thread.

#### Scenario: Callbacks under OwnedThread

- **WHEN** `OwnedThread` mode is active and the I/O thread receives messages
- **THEN** the user callbacks SHALL be invoked from the caller thread during the next update

### Requirement: Lane model is fixed at startup with per-connection ordering

The host SHALL assign each connection to one lane for its lifetime, with the lane count fixed at startup, so that events for a given connection are delivered in order. Each lane SHALL be an independent object so that add/remove of lanes for new connections can be introduced later without live-connection migration.

#### Scenario: Events for one connection stay ordered

- **WHEN** multiple messages arrive on one connection served by a single lane
- **THEN** the host SHALL deliver them to the user in arrival order

#### Scenario: Lane count is fixed for the process lifetime

- **WHEN** the host is created with a given lane count
- **THEN** connections SHALL be assigned only to lanes created at startup

### Requirement: Network time is independent of game time

The host SHALL use a real monotonic clock for timeouts, heartbeats, reconnect backoff, and statistics, and SHALL NOT derive them from the world tick delta.

#### Scenario: Paused world keeps the connection alive

- **WHEN** the world simulation is paused while the host update continues to be driven
- **THEN** heartbeat and timeout handling SHALL continue using real time and the connection SHALL NOT time out due to the pause

### Requirement: Host serializes backend access in OwnedThread mode

When the host runs in `OwnedThread` mode, it SHALL serialize all non-thread-safe backend access (`Send`, `Close`, `Listen`, `Connect`, and `ProcessReconnect`) onto the owning I/O worker thread via value-based connection IDs, recycle packet buffers through a sharded `NetBufferPool`, buffer inbound events in per-lane queues without cross-lane lock contention before draining on the caller thread, invoke `Wakeup()` / `WakeupLane()` when supported, and spawn per-lane I/O workers when the backend advertises `supportsPerLanePump == true` and `laneCount > 1`.

#### Scenario: Multi-lane I/O shards inbound queues and buffer pool allocations

- **WHEN** `AsioTcpTlsBackend` runs with `ioLaneCount = 4` under `NetworkHost` (`OwnedThread`, `laneCount = 4`)
- **THEN** each lane SHALL push into its own inbound queue and pool shard, per-connection message order SHALL be preserved, per-connection overflow isolation SHALL hold, and callbacks SHALL run strictly on the caller thread

#### Scenario: Multi-lane WebSocket I/O preserves per-connection order

- **WHEN** `AsioWebSocketBackend` runs with `ioLaneCount = 4` under `NetworkHost` (`OwnedThread`, `laneCount = 4`)
- **THEN** connections SHALL shard across lanes via `PumpLane`/`WakeupLane`, per-connection message ordering SHALL hold, and callbacks SHALL run strictly on the caller thread

### Requirement: Simulation uses a fixed deterministic step

The deterministic simulation SHALL advance on a fixed timestep with a bounded catch-up budget, independent of render frame rate and wall-clock time.

#### Scenario: Frame rate does not affect simulation

- **WHEN** the render frame rate varies
- **THEN** the simulation SHALL advance at the configured fixed rate with no wall-clock dependence

### Requirement: Deterministic iteration order

Simulation code SHALL iterate entities and components in a deterministic order stabilized by a stable key such as the entity id, and SHALL NOT depend on unordered container iteration or on the physical layout of dense arrays (for example `SparseSet` swap-remove reordering).

#### Scenario: Stable iteration across peers

- **WHEN** two peers simulate the same tick with the same inputs
- **THEN** they SHALL visit entities and components in the same order

#### Scenario: Layout change does not change order

- **WHEN** entities are removed and re-added so that underlying dense arrays reorder
- **THEN** the iteration order SHALL be unchanged for the same live entity set

### Requirement: Deterministic random number generation

Any randomness in the simulation SHALL come from a deterministic source seeded consistently across peers, and SHALL NOT use an unspecified global RNG.

#### Scenario: Same seed same result

- **WHEN** two peers simulate a tick with the same seed and inputs
- **THEN** they SHALL produce the same random draws

### Requirement: Deterministic math mode is required

The simulation SHALL run with a deterministic math mode and SHALL NOT enable fast-math or other floating-point behavior that varies across platforms.

#### Scenario: Non-deterministic mode rejected

- **WHEN** the simulation is configured with a non-deterministic math mode
- **THEN** the system SHALL reject the configuration

### Requirement: Divergence is detected

Peers SHALL exchange a simulation hash at a configured cadence, and a mismatch SHALL be reported.

#### Scenario: Mismatch detected

- **WHEN** two peers report different simulation hashes
- **THEN** the system SHALL report a desync and initiate recovery

### Requirement: Divergence triggers resynchronization

On a desync, the system SHALL resynchronize affected peers from authoritative state.

#### Scenario: Recovery from authoritative state

- **WHEN** a desync is confirmed
- **THEN** the affected peer SHALL be resynchronized from authoritative state before continuing

### Requirement: Replication is filtered by area of interest

The server SHALL determine which entities are relevant to each connection using a spatial structure, and SHALL NOT include entities outside that connection's area of interest.

#### Scenario: Distant entities are excluded

- **WHEN** an entity is outside a connection's area of interest
- **THEN** that entity SHALL NOT be included in that connection's state messages

### Requirement: Unchanged entities are dormant

An entity whose replicated state has not changed SHALL be omitted from steady-state snapshot updates until it changes again.

#### Scenario: Static entity sent once

- **WHEN** a replicated entity does not change between ticks
- **THEN** the server SHALL NOT resend its state until it changes

### Requirement: A per-connection budget bounds bandwidth

Each connection SHALL have a bandwidth budget, and when the relevant entity set exceeds it the server SHALL order sends by priority and defer lower-priority entities.

#### Scenario: Budget exceeded defers low-priority entities

- **WHEN** the relevant entities for a connection exceed its budget
- **THEN** the server SHALL send higher-priority entities first and defer the rest to a later tick

### Requirement: State messages respect the transport payload limit

The replication layer SHALL pack state into messages that respect the maximum payload size exposed by the transport, and SHALL split across messages when needed.

#### Scenario: Oversized snapshot split

- **WHEN** the relevant state for a connection exceeds the transport payload limit
- **THEN** the replication layer SHALL split it into multiple messages within the limit

### Requirement: Host exposes an explicit lifecycle state machine

The host SHALL expose lifecycle states `Accepting`, `Draining`, and `Closed`. While `Draining`, the host SHALL reject new incoming connections by closing them at the underlying transport before dropping host tracking, while keeping existing sessions served until all active connections end or a configured drain timeout elapses, at which point the host SHALL close any remaining connections and transition to `Closed`.

#### Scenario: Drain closes new connections at the transport and transitions to Closed

- **WHEN** the host enters `Draining` with a timeout, rejects a new peer, and either all active connections end or the timeout elapses
- **THEN** the rejected peer SHALL observe a disconnect, active sessions SHALL continue until completion or timeout, and the host SHALL transition to `Closed`

### Requirement: Redirect moves clients during drain

While draining, the host SHALL be able to ask connected clients to reconnect to another endpoint by sending a redirect carrying a resume token.

#### Scenario: Client is redirected

- **WHEN** the host calls redirect for a connection with a target address and resume token
- **THEN** the client SHALL receive the redirect and be able to reconnect to the target endpoint using the token

### Requirement: Shutdown ordering is defined and safe

Host shutdown SHALL stop producers before releasing resources: it SHALL first signal and join the I/O thread when running in `OwnedThread` mode, then stop delivering events, and only then release transport resources. The backend `Pump` SHALL return within its `waitMs` bound so shutdown cannot stall indefinitely.

#### Scenario: No callbacks after shutdown begins

- **WHEN** host shutdown is initiated
- **THEN** no user callback SHALL be invoked after shutdown completes

### Requirement: Host reports statistics for orchestration

The host SHALL report per-backend and per-lane statistics including active connections, round-trip time, bandwidth, and packet loss, intended as input for an external orchestrator.

#### Scenario: Stats are available while serving

- **WHEN** the host is serving connections
- **THEN** it SHALL expose current connection counts and network statistics that can be read without stopping the host

### Requirement: Peers exchange input frames and simulate deterministically

Peers SHALL exchange input frames for each tick on a reliable-ordered channel and SHALL advance a fixed simulation tick without transmitting steady-state entity state.

#### Scenario: Same inputs produce the same tick

- **WHEN** all peers have received the input frame for a tick
- **THEN** each peer SHALL advance the simulation for that tick using only those inputs

### Requirement: Input frames are ordered and complete

The lockstep channel SHALL guarantee that every peer applies the same set of inputs for a given tick in the same order.

#### Scenario: No peer advances early

- **WHEN** a peer has not received the input frame for a tick
- **THEN** it SHALL wait rather than advance the simulation for that tick

### Requirement: Input delay is configurable

The system SHALL support a configurable input delay so inputs are available before their tick, and SHALL allow latency-sensitive genres to enable input prediction with rollback instead.

#### Scenario: Delay applied before tick

- **WHEN** an input is produced locally for a future tick within the input delay
- **THEN** it SHALL be scheduled and available before that tick is simulated

### Requirement: A reconnecting peer resynchronizes

A peer that rejoins after missing input frames SHALL obtain authoritative state and resynchronize before participating in lockstep again.

#### Scenario: Missed inputs recovered

- **WHEN** a peer reconnects after missing inputs
- **THEN** it SHALL resynchronize from authoritative state rather than replaying gaps

### Requirement: Server is authoritative and clients hold read-only replicas

The server SHALL own the authoritative value of every replicated entity, and clients SHALL apply received state without sending authoritative changes back.

#### Scenario: Client receives state without owning it

- **WHEN** the server changes a replicated field
- **THEN** clients SHALL receive and apply the new value, and SHALL NOT be the source of authority for that field

### Requirement: Snapshots are delta-compressed against a per-connection baseline

`SnapshotCodec` and `ReplicationHost` SHALL gather and encode changed records once per tick into a shared `TickSnapshotFrame` backed by immutable shared byte blobs (`NetByteBlob`) keyed by full 64-bit `(ReplicatedEntityId, ReplicationTypeId)`, allowing per-connection baselines and pending snapshot windows to share encoded payloads without per-connection deep copies. `ReplicationHost` SHALL support optional `sky::ThreadPool` parallel Stage 2 building across connections while preserving deterministic outbound delivery order. `SnapshotCodec` SHALL support optional LZ4 block compression guarded by flag validation and uncompressed-size bounds. Dormant ticks with no changed records SHALL emit no snapshot and SHALL NOT advance `lastSent`.

#### Scenario: Parallel Stage 2 matches single-threaded output and shares encoded blobs

- **WHEN** `ReplicationHost` runs Stage 2 across multiple connections with an attached `sky::ThreadPool`
- **THEN** all connections SHALL receive deterministic state identical to single-threaded execution while sharing immutable encoded blobs across baselines and pending windows

#### Scenario: Optional LZ4 snapshot compression reduces wire bytes and rejects malformed streams

- **WHEN** `ReplicationConfig::enableCompression` is enabled for repetitive snapshot bodies
- **THEN** `SnapshotCodec` SHALL compress bodies transparently, restore identical replica state on `ApplyState`, and reject unknown flag bits, oversized uncompressed-size claims, or truncated streams

### Requirement: Application-level acknowledgement is distinct from transport reliability

Clients SHALL acknowledge received snapshots using the delivery sequence number exposed by the core, and the server SHALL treat that acknowledgement as the new baseline independently of transport reliability.

#### Scenario: New baseline established

- **WHEN** a client acknowledges snapshot sequence N
- **THEN** the server SHALL use snapshot N as the baseline for the next delta to that connection

### Requirement: Discrete events use a reliable-ordered channel

Spawn, despawn, and discrete gameplay events SHALL be delivered on a reliable-ordered channel separate from the unreliable state channel.

#### Scenario: Lost snapshot does not block an event

- **WHEN** a state snapshot is lost while an event is pending on the reliable channel
- **THEN** the event SHALL still be delivered in order and SHALL NOT be blocked by the lost snapshot

### Requirement: Lost baselines are repaired

If a connection does not acknowledge a baseline within a configured window, the server SHALL send a full (non-delta) snapshot to repair the connection.

#### Scenario: Repair after sustained loss

- **WHEN** a connection fails to acknowledge state for longer than the configured window
- **THEN** the server SHALL send a full snapshot that does not depend on a prior baseline

### Requirement: Repair snapshots are marked full

A snapshot that does not depend on a prior baseline (a repair) SHALL be marked as full so a client accepts it regardless of sequence continuity.

#### Scenario: Full snapshot accepted regardless of sequence

- **WHEN** a client receives a snapshot marked full
- **THEN** it SHALL apply it and advance its expected sequence

### Requirement: Gapped deltas are ignored and not acknowledged

A client SHALL apply a delta only when its `sequence` advances past `lastApplied` and its `baseSequence <= lastApplied` (or when marked `full`). A delta whose `baseSequence` exceeds `lastApplied` SHALL be ignored and SHALL NOT be acknowledged, so the server's repair path triggers instead of leaving the client desynchronized.

#### Scenario: Delta referencing an unapplied baseline is ignored

- **WHEN** a client receives a non-full delta whose `baseSequence` is greater than `lastApplied`
- **THEN** the client SHALL ignore it without acknowledging, and SHALL resume once a compatible delta or full snapshot arrives

### Requirement: Replication reads through a source seam

Replication SHALL read simulation state through an engine-side replication-source interface defined in the algorithm target (`NetworkReplication`), rather than depending on a concrete world model such as `Actor`/`ComponentBase`. The algorithm target SHALL NOT depend on `Framework` or on a concrete simulation model.

#### Scenario: Source supplied by the host

- **WHEN** a world is set up for replication
- **THEN** the replication layer SHALL obtain state through the replication-source interface and SHALL NOT reference a concrete world model type

#### Scenario: Algorithm target is Framework-free

- **WHEN** the algorithm target is built
- **THEN** it SHALL NOT link `Framework`, so a pure-ECS adapter can be used without it

### Requirement: Source is adaptable by both the component model and the ECS

The source seam SHALL be implementable by both the `Actor`/`ComponentBase` model (adapter target `NetworkWorld`, links `Framework`) and the data-oriented ECS (adapter target `NetworkEcs`, links `Core`), without changing the replication algorithm.

#### Scenario: Two adapters, one algorithm

- **WHEN** a replication source is provided by the component model and, separately, by the ECS
- **THEN** the same replication algorithm SHALL operate over both without source-specific branching

### Requirement: Iteration is batched and dense

The source SHALL expose replicated entities/components in batches by type, iterated densely, so encoding does not perform per-entity virtual dispatch.

#### Scenario: Batch per type

- **WHEN** the replication layer builds a snapshot
- **THEN** it SHALL iterate replicated components grouped by type in dense batches

### Requirement: Network type identity is stable across modules

Replicated types SHALL be identified by a cross-module, call-order-independent identifier (such as the ECS compile-time tag-hash `TypeId` or a component `Uuid`). Runtime reflection SHALL NOT be used as the network identity.

#### Scenario: Identity consistent across modules

- **WHEN** the same replicated type is referenced from two modules or plugins
- **THEN** its network identifier SHALL be identical regardless of call order or module

### Requirement: Replicated state is stored in field columns

The source SHALL expose replicated state as per-field columns (structure of arrays) so delta, quantization, and bandwidth budgeting operate on fields in batches.

#### Scenario: Field-wise delta

- **WHEN** a snapshot delta is computed for a type
- **THEN** it SHALL be computed per field column rather than per entity object

### Requirement: Iteration order is deterministic

The source SHALL iterate in a deterministic order independent of underlying container layout, so `SparseSet` swap-remove reordering cannot change snapshot content or delta baselines.

#### Scenario: Order independent of container layout

- **WHEN** entities are removed and re-added so the underlying dense array order changes
- **THEN** the replication iteration order SHALL remain stable

### Requirement: Simulation state can be captured and restored deterministically

The system SHALL be able to capture the deterministic simulation state at a tick and restore it exactly, over stable entity ids.

#### Scenario: Restore reproduces state

- **WHEN** state is captured at a tick and later restored
- **THEN** the simulation SHALL continue identically to the original as if it had never advanced past that tick

### Requirement: Rollback resimulates corrected frames

On receiving a corrected or predicted input for a past tick, the system SHALL roll back to that tick, apply the input, and resimulate the frames up to the present.

#### Scenario: Late input corrects the past

- **WHEN** a peer learns that a predicted remote input was wrong for a past tick
- **THEN** it SHALL roll back to that tick, apply the correct input, and resimulate to the present

### Requirement: Rollback depth is bounded

Rollback SHALL be limited to a configured maximum number of frames, and SHALL NOT grow unbounded.

#### Scenario: Excessive lag clamps rollback

- **WHEN** a correction would require rolling back further than the configured limit
- **THEN** the system SHALL resynchronize from authoritative state instead of rolling back

### Requirement: Rollback is used only in deterministic mode

Rollback SHALL only be available when the simulation is running in the deterministic mode; it SHALL NOT be used over the state-replication path.

#### Scenario: Rollback unavailable without determinism

- **WHEN** the simulation is not in deterministic mode
- **THEN** rollback SHALL be rejected

### Requirement: Session identity is separate from the physical connection

The host SHALL represent a logical session by a stable `SessionId` that is independent of the physical `ConnectionId`, so a session can survive a disconnect and be re-bound to a new connection.

#### Scenario: Session survives reconnect

- **WHEN** a client disconnects and reconnects with a valid resume token
- **THEN** the host SHALL re-bind the existing `SessionId` to the new connection

### Requirement: Resume tokens are stateless, signed, and expiring

`ResumeKeyRing` SHALL manage rotating 256-bit HMAC-SHA256 signing keys addressed by `keyId` with per-key expiration and constant-time signature verification so any server holding the shared key ring can validate tokens without a directory lookup. `NetworkHost` SHALL reject expired, tampered, replayed, or revoked (`RevokeSession`) resume tokens.

#### Scenario: Key rotation, replay protection, and revocation

- **WHEN** a server rotates its active key from `keyId = 1` to `keyId = 2`, a token from `keyId = 1` is presented once, then replayed or belonging to a revoked session
- **THEN** the first presentation SHALL succeed before expiry, new tokens SHALL sign under `keyId = 2`, and replayed or revoked tokens SHALL be rejected

### Requirement: Reconnection uses bounded backoff

A client SHALL be able to reconnect automatically using bounded, increasing backoff and a resume token.

#### Scenario: Backoff grows then stops

- **WHEN** repeated connection attempts fail
- **THEN** the host SHALL increase the retry interval up to a configured maximum and SHALL report attempts through its statistics

### Requirement: Handover may hold multiple connections

During a redirect or re-homing, the host SHALL allow more than one connection to be active for the same session until the handover completes.

#### Scenario: Overlap during handover

- **WHEN** a session is being moved to a new endpoint
- **THEN** the host SHALL keep the old connection usable until the new connection is established or a timeout elapses

### Requirement: Replication advances on a fixed network tick

Replication SHALL advance on a fixed network tick that is independent of the render frame rate, using an accumulator that is decoupled from frame delta.

#### Scenario: Frame rate does not change tick cadence

- **WHEN** the render frame rate varies
- **THEN** the number of network ticks per second SHALL remain at the configured fixed rate

### Requirement: Remote entities are rendered by interpolation

The client SHALL render remote replicated entities by interpolating between the two most recent received snapshots, rather than snapping to the latest value.

#### Scenario: Smooth remote motion

- **WHEN** the client has two consecutive snapshots for a remote entity
- **THEN** it SHALL interpolate between them for display

### Requirement: Network timing uses the real monotonic clock

The fixed network tick and its timing SHALL be driven by the real monotonic clock, not by the world simulation time, so that pausing or slowing the simulation does not corrupt network cadence.

#### Scenario: Simulation pause does not stall the network tick

- **WHEN** the world simulation is paused
- **THEN** the network tick SHALL continue to advance on real time

### Requirement: Catch-up is bounded

When the host falls behind, the accumulator SHALL bound catch-up work per frame to avoid an unbounded tick spiral.

#### Scenario: Backlog does not spiral

- **WHEN** the host has accumulated many pending network ticks
- **THEN** it SHALL process at most a configured maximum per frame and drop the excess backlog

### Requirement: Transport seam is expressed as connections and channels

The backend contract SHALL expose connection and listener objects with channel-based sending. It SHALL NOT expose raw sockets or datagrams to consumers. Payloads SHALL be opaque byte spans, and the transport layer SHALL NOT depend on any serialization format.

#### Scenario: Consumer sends bytes without serialization knowledge

- **WHEN** a consumer sends a payload on a channel
- **THEN** the transport SHALL treat the payload as opaque bytes and SHALL NOT interpret or serialize it

### Requirement: Backends self-describe capabilities

Each backend SHALL report a capability descriptor including reliable/unreliable delivery, ordering, encryption, client/server/peer-to-peer support, threading behavior (caller-pump, host-thread, backend-owned-threads, thread-safe send, wakeup support), and default delivery mode. Consumers SHALL select behavior from capabilities rather than from a concrete backend type.

#### Scenario: Consumer routes by capability

- **WHEN** a consumer requires reliable ordering
- **THEN** it SHALL determine availability from the backend capability descriptor and SHALL fail explicitly when the backend does not support it

### Requirement: Connection handles are stable and validated

Consumers SHALL reference connections by an opaque handle composed of an index and a generation. A default handle SHALL be invalid and SHALL NOT resolve to a live connection.

#### Scenario: Stale handle does not resolve

- **WHEN** a connection is closed and its handle is later used
- **THEN** the host SHALL reject the operation because the handle no longer resolves to a live connection

### Requirement: Delivery modes are defined by the seam

The seam SHALL define delivery modes `ReliableOrdered`, `ReliableUnordered`, `UnreliableSequenced`, and `Unreliable`. A send under a mode the backend does not support SHALL be reported as an error rather than silently downgraded.

#### Scenario: Unsupported delivery mode is rejected

- **WHEN** a send requests a delivery mode the backend does not support
- **THEN** the host SHALL report an error and SHALL NOT send the message under a different mode

### Requirement: Backend registration is by role

Backends SHALL be registered and resolved by `NetworkRole`, and no consumer SHALL reference a concrete backend type.

#### Scenario: Backend resolved through the registry

- **WHEN** a host resolves its `Client` role backend
- **THEN** it SHALL do so through the registry without naming a concrete backend class

### Requirement: Backends pass a conformance suite

Every backend SHALL pass a shared conformance suite covering connect, send, each supported delivery mode, close, and queue-overflow behavior before it is considered supported.

#### Scenario: New backend validated by conformance

- **WHEN** a new backend implementation is added
- **THEN** the conformance suite SHALL exercise connect, send, delivery modes, and close against it

### Requirement: Event queue overflow causes controlled disconnect

The host inbound event queue SHALL be bounded, and when it overflows the affected connection SHALL be closed with an explicit backpressure reason instead of silently dropping events.

#### Scenario: Overflow closes the connection

- **WHEN** the inbound event queue reaches capacity for a connection
- **THEN** the host SHALL close that connection with a backpressure reason and SHALL surface the event to the consumer

### Requirement: Message size limits are exposed

The transport SHALL expose `maxPayload`, and `NetworkHost::GetMaxUserPayload` SHALL expose the usable user payload limit after subtracting the 2-byte host frame header so higher layers can pack within the effective limit and reject oversized sends with `NetResult::PayloadTooLarge`.

#### Scenario: Upper layer packs within the effective user payload limit

- **WHEN** a higher layer queries `NetworkHost::GetMaxUserPayload`
- **THEN** the host SHALL return `maxPayload - HOST_FRAME_HEADER_SIZE` and reject any send exceeding that limit with `NetResult::PayloadTooLarge`

### Requirement: Sequenced delivery exposes peer sequence numbers

For `UnreliableSequenced` delivery, the host SHALL expose the sequence number associated with each delivered message, so an upper layer can implement application-level acknowledgement and baseline tracking (distinct from transport reliability). A backend that cannot carry the sender's sequence SHALL report `realSendSequence = false`; consumers SHALL NOT rely on a synthesized sequence for loss detection.

#### Scenario: Application acks a snapshot

- **WHEN** a message is delivered on an `UnreliableSequenced` channel
- **THEN** the host SHALL report the message sequence number to the consumer so it can acknowledge the corresponding baseline

#### Scenario: Synthesized sequence is not loss-detectable

- **WHEN** a backend reports `realSendSequence = false`
- **THEN** consumers SHALL use their own application sequence for gap detection rather than the reported sequence

### Requirement: IPv4 listen endpoints complete handshakes on macOS

The ENet transport backend SHALL complete client/server handshakes when listening on an IPv4 loopback or IPv4 listen address on macOS, without requiring `ENET_IPV4_ONLY`, and SHALL continue to support explicit IPv6 listen addresses. The requested port SHALL be preserved, and `INetListener::GetAddress()` SHALL report the address passed to `Listen()`.

#### Scenario: IPv4 loopback handshake

- **WHEN** a server listens on `127.0.0.1:<port>` and a client connects to the same endpoint
- **THEN** both sides SHALL report a connected peer within the conformance timeout

#### Scenario: Explicit IPv6 listen

- **WHEN** a server listens on `[::1]:<port>` and a client connects to the same endpoint
- **THEN** both sides SHALL report a connected peer within the conformance timeout

#### Scenario: Requested address is reported

- **WHEN** `Listen()` succeeds for an IPv4 address
- **THEN** `INetListener::GetAddress()` SHALL return the requested address, including its port

### Requirement: macOS IPv4 binding limitation is documented

The backend SHALL document that, on macOS with the dual-stack ENet socket, a specific IPv4 listen address binds to all IPv4 interfaces while the requested address is retained for reporting. It SHALL NOT silently drop the requested port or switch the whole build to IPv4-only.

#### Scenario: Port is honored

- **WHEN** the server is configured for port `39555`
- **THEN** clients connecting to port `39555` SHALL reach it, regardless of the macOS bind widening

#### Scenario: IPv6 remains available

- **WHEN** the project is configured with the ENet backend on macOS
- **THEN** explicit IPv6 listeners SHALL still work and the build SHALL NOT define `ENET_IPV4_ONLY`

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

### Requirement: Actors expose persistent network authority role, ownership, and OnRep notifications

`NetworkWorld` SHALL provide `NetIdentityComponent` persisting `NetAuthorityRole` (`Authority`, `AutonomousProxy`, `SimulatedProxy`), `ownerSession`, and `archetypeTag`, automatically populated on spawned client replicas during `NetworkWorldHost::PostTickApply()`. `ActorReplicationSource` SHALL support an `OnRep` callback invoked inside `ReplicationApplyScope` whenever a replicated field is applied on a client replica.

#### Scenario: Client spawn assigns AutonomousProxy vs SimulatedProxy and triggers OnRep

- **WHEN** a client receives spawns for a locally owned actor and a remote actor and applies subsequent field updates
- **THEN** `PostTickApply()` SHALL attach `NetIdentityComponent` with `AutonomousProxy` for the locally owned actor and `SimulatedProxy` for the remote actor, and `OnRep` SHALL fire with `IsApplyingReplication() == true` when replicated fields update

### Requirement: World supports authority-checked Actor Gameplay RPCs

`NetworkRpcHost` SHALL operate on reserved logical channel `CHANNEL_GAMEPLAY_RPC` (`7`) with explicit exclusive enum bounds (`RpcKind::Server`, `Client`, `Multicast`, `Count`). `Server` RPCs SHALL validate that the sender's `SessionId` matches the target actor's `NetIdentityComponent::GetOwnerSession()` when ownership is required; `Client` RPCs SHALL deliver only to the target/owning client; `Multicast` RPCs SHALL broadcast from server to connected clients.

#### Scenario: Non-owner Server RPC is rejected while owner Server RPC and Client/Multicast RPCs succeed

- **WHEN** a non-owning client invokes an owner-required `Server` RPC on an actor
- **THEN** the server SHALL reject it without executing the handler, whereas the owning client's `Server` RPC and server-initiated `Client`/`Multicast` RPCs SHALL execute with exact payloads

### Requirement: Engine provides dynamic property-bag replication and a script-agnostic value-handle facade

`NetworkWorld` SHALL provide `DynamicReplicatedComponent` supporting up to 64 dynamically declared typed slots (`Bool`, `Int64`, `Float`, `Vec3`, `String`, `Bytes`) integrated into `ActorReplicationSource` for field-level delta replication, and `NetworkScriptFacade` exposing value-semantic handle APIs (`uint64_t` handles, `std::vector<uint8_t>` payloads, main-thread `PollEvents()`) without `std::span`, `std::function`, or concrete script-engine dependencies.

#### Scenario: Dynamic component replicates field deltas and facade polls events on main thread

- **WHEN** a server mutates one slot on `DynamicReplicatedComponent` and sends an RPC/message observed through `NetworkScriptFacade`
- **THEN** only the changed dynamic slot SHALL replicate to clients and `NetworkScriptFacade::PollEvents()` SHALL return typed value events strictly on the caller thread

### Requirement: World supports late-join baseline sync, automatic AoI tracking, and seamless entity handover

`NetworkWorldHost` SHALL track authoritative spawned actors and automatically synchronize them to newly connected or reconnecting clients. `NetworkWorldSession` SHALL optionally update per-connection `ViewerInterest` from owned or assigned focal actor transforms, and `NetworkRpcHost` SHALL support AoI-filtered multicast via `ReplicationHost::GetConnectionsViewing`. `ClusterNode`, `ActorReplicationSource`, and `DedicatedServerHost` SHALL support acknowledged cross-server `EntityHandover` transferring actor state and ownership before despawning locally and redirecting the owning session.

#### Scenario: Seamless Actor handover transfers state across dedicated servers and redirects owner

- **WHEN** a dedicated server invokes `HandoverActorToPeer` over a live cluster connection
- **THEN** the target server SHALL restore the actor's reflected/dynamic state and `NetIdentityComponent` ownership, acknowledge the handover, and the source server SHALL despawn the local actor and redirect the owning session to the target server

### Requirement: Replication provides bit-level packing and binary snapshot replay

`NetworkReplication` SHALL provide `NetBitWriter`/`NetBitReader` for bounds-checked arbitrary bit-width, ranged integer, and non-finite-safe quantized float packing, and `ReplayRecorder`/`ReplayPlayer` for recording and deterministically replaying/seeking snapshot and lifecycle streams onto any `IReplicationSource`.

#### Scenario: ReplayPlayer reconstructs recorded ticks and supports deterministic seeking

- **WHEN** a sequence of spawn, multi-tick snapshot, and despawn frames is finalized by `ReplayRecorder` and loaded into `ReplayPlayer`
- **THEN** `SeekToTick` and `Step` SHALL reconstruct exact replica state at every tick and reject corrupted headers or invalid record enums

