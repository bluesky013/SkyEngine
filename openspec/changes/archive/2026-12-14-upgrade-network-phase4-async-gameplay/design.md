# Design: Network Phase 4 — Async Performance & Engine Gameplay Layer

## Phase 4A: Async & Replication Performance

1. **Sharded `NetBufferPool` & Per-Lane `NetworkHost` Inbound Queues**
   - `NetBufferPool` partitions free lists into `SHARD_COUNT = 8` `alignas(64)` shards (`PoolShard`). `PooledNetBuffer` records `(tierIndex, shardIndex)` so `Release()` returns to the originating shard with zero cross-shard lock contention, while stats use relaxed atomics.
   - `NetworkHost` replaces its single `eventQueue`/`queueMutex` with `laneInbounds[laneIndex]` (one `alignas(64)` queue per I/O worker). Each `BackendEventSink` pins to its lane index and enforces per-connection queue quotas inside that lane's lock. `DrainEvents()` swaps each lane queue in deterministic lane order on the caller thread.

2. **Immutable `NetByteBlob` Sharing & Parallel Stage 2 Replication**
   - `NetByteBlob` wraps `std::shared_ptr<const std::vector<uint8_t>>` with value equality (`a.ptr == b.ptr` fast-path) and zero-copy assignment.
   - `EncodedRecord`, `GatheredRecord`, `ConnectionState::{baseline,fieldBaseline,ackedBaseline,ackedFieldBaseline}`, and `PendingRecord::{full,fields}` all store `NetByteBlob`, eliminating `2 * C` per-connection deep copies.
   - `ReplicationHost::SetWorkerPool(sky::ThreadPool *, uint32_t minParallelConnections)` dispatches Stage 2 (`SpatialInterest::Query` + `BuildStateMessagesFromFrame`) in parallel batches via `ThreadPool::Parallel` over an immutable `TickSnapshotFrame`, writing per-connection messages to isolated slots and sending on the main thread in deterministic `ConnectionId` order.

3. **Incremental `ActorReplicationSource` & Asio Hot-Path Hygiene**
   - `ActorReplicationSource` maintains a `Uuid`-sorted `sortedActors` vector updated only on `OnActorAttached`/`OnActorDetached`, eliminating per-tick `std::sort` in `ForEachRecord`, and reuses scratch buffers during member encoding.
   - `AsioTcpTlsBackend::Impl::LaneWorker`, `AsioWebSocketBackend::Impl`, and `AsioControlServer::Impl` own a persistent `asio::steady_timer` passed into `RunIoWithTimeoutNoThrow`. `AsioWebSocketBackend` parses frames from `readBuffer` via a `readOffset` cursor with lazy compaction.

## Phase 4B: Script-Agnostic Gameplay Network Layer

1. **`NetIdentityComponent` & `OnRep`**
   - `NetAuthorityRole` (`None`, `Authority`, `AutonomousProxy`, `SimulatedProxy`, `Count`) and `NetIdentityData` (`ownerSession`, `archetypeTag`, `netRole`) are registered as a persistent component data type in `RegisterNetworkWorldMeta`.
   - `NetworkWorldHost` sets `localSession` from `NetworkHost`'s session observer and populates `NetIdentityComponent` on client actors during `PostTickApply()` (`AutonomousProxy` for local owner, `SimulatedProxy` otherwise).
   - `ActorReplicationSource::SetOnRepCallback` fires after `DecodeMember` applies a field inside `ReplicationApplyScope`.

2. **Gameplay RPC (`CHANNEL_GAMEPLAY_RPC = 7`)**
   - `NetworkRpcHost` registers on `CHANNEL_GAMEPLAY_RPC` with `RpcKind` (`Server`, `Client`, `Multicast`, `Count`) and wire format `(u8 kind, u64 entityId, u32 rpcId, u16 payloadLen, payload)`.
   - Server enforces `senderSession == NetIdentityComponent::GetOwnerSession()` on `Server` RPCs when `requireOwner == true`; `Client` RPCs reject server-originated delivery on server hosts and target the owning/specified connection.

3. **Dynamic Replication & Value-Handle Facade**
   - `DynamicReplicatedComponent` stores up to `64` named/indexed dynamic typed slots (`Bool`, `Int64`, `Float`, `Vec3`, `String`, `Bytes`) with per-slot dirty mask and revision counter, adapted into `ActorReplicationSource` for full field-level delta replication.
   - `NetworkScriptFacade` wraps `NetworkWorldSession` with pure value/handle methods (`uint64_t` IDs, `std::vector<uint8_t>` payloads, main-thread `PollEvents()` queue of `ScriptNetworkEvent` structs) and zero `plugins/python` dependencies.
