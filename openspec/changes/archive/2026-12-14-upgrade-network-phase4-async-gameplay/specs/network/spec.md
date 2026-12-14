## MODIFIED Requirements

### Requirement: Host serializes backend access in OwnedThread mode

When the host runs in `OwnedThread` mode, it SHALL serialize all non-thread-safe backend access (`Send`, `Close`, `Listen`, `Connect`, and `ProcessReconnect`) onto the owning I/O worker thread via value-based connection IDs, recycle packet buffers through a sharded `NetBufferPool`, buffer inbound events in per-lane queues without cross-lane lock contention before draining on the caller thread, invoke `Wakeup()` / `WakeupLane()` when supported, and spawn per-lane I/O workers when the backend advertises `supportsPerLanePump == true` and `laneCount > 1`.

#### Scenario: Multi-lane I/O shards inbound queues and buffer pool allocations

- **WHEN** `AsioTcpTlsBackend` runs with `ioLaneCount = 4` under `NetworkHost` (`OwnedThread`, `laneCount = 4`)
- **THEN** each lane SHALL push into its own inbound queue and pool shard, per-connection message order SHALL be preserved, per-connection overflow isolation SHALL hold, and callbacks SHALL run strictly on the caller thread

#### Scenario: Multi-lane WebSocket I/O preserves per-connection order

- **WHEN** `AsioWebSocketBackend` runs with `ioLaneCount = 4` under `NetworkHost` (`OwnedThread`, `laneCount = 4`)
- **THEN** connections SHALL shard across lanes via `PumpLane`/`WakeupLane`, per-connection message ordering SHALL hold, and callbacks SHALL run strictly on the caller thread

### Requirement: Snapshots are delta-compressed against a per-connection baseline

`SnapshotCodec` and `ReplicationHost` SHALL gather and encode changed records once per tick into a shared `TickSnapshotFrame` backed by immutable shared byte blobs (`NetByteBlob`) keyed by full 64-bit `(ReplicatedEntityId, ReplicationTypeId)`, allowing per-connection baselines and pending snapshot windows to share encoded payloads without per-connection deep copies. `ReplicationHost` SHALL support optional `sky::ThreadPool` parallel Stage 2 building across connections while preserving deterministic outbound delivery order. `SnapshotCodec` SHALL support optional LZ4 block compression guarded by flag validation and uncompressed-size bounds. Dormant ticks with no changed records SHALL emit no snapshot and SHALL NOT advance `lastSent`.

#### Scenario: Parallel Stage 2 matches single-threaded output and shares encoded blobs

- **WHEN** `ReplicationHost` runs Stage 2 across multiple connections with an attached `sky::ThreadPool`
- **THEN** all connections SHALL receive deterministic state identical to single-threaded execution while sharing immutable encoded blobs across baselines and pending windows

#### Scenario: Optional LZ4 snapshot compression reduces wire bytes and rejects malformed streams

- **WHEN** `ReplicationConfig::enableCompression` is enabled for repetitive snapshot bodies
- **THEN** `SnapshotCodec` SHALL compress bodies transparently, restore identical replica state on `ApplyState`, and reject unknown flag bits, oversized uncompressed-size claims, or truncated streams

## ADDED Requirements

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
