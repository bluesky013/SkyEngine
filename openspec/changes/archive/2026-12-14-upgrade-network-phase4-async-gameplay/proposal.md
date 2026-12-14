# Change: Network Phase 4 — Async Pipeline Performance & Script-Ready Gameplay Layer

## Why

The architecture review of Network v2 identified two structural gaps before supporting high-density multiplayer rooms and gameplay/scripting layers (while keeping `plugins/python` untouched during its ongoing refactor):
1. **Async & multi-connection scaling bottlenecks**:
   - Multi-lane `OwnedThread` I/O contended on a single `NetBufferPool::mutex` and single `NetworkHost::queueMutex`.
   - `SnapshotCodec::BuildStateMessagesFromFrame` deep-copied every sent field vector twice per connection (baseline + pending snapshot window), scaling memory as `O(C * W * E)`, and Stage 2 ran single-threaded (`6.6 ms/tick` at 64 connections x 1000 entities).
   - `ActorReplicationSource::ForEachRecord` scanned and re-sorted all actors/components every tick and allocated temporary buffers per field.
   - Asio backends constructed a fresh `steady_timer` per poll and `AsioWebSocketBackend` erased frames with `O(N)` `vector::erase`.
2. **Engine-side Gameplay & Script-Ready ABI gaps**:
   - Client/server `Actor` instances lacked persistent network authority roles (`NetIdentityComponent`) and `OnRep` change notifications.
   - There was no Actor-scoped Gameplay RPC channel (`Server` / `Client` / `Multicast` with ownership enforcement), no dynamic property-bag replication component (`DynamicReplicatedComponent`), and no value-handle main-thread facade (`NetworkScriptFacade`) for future scripting runtimes.

## What Changes

- **Phase 4A (Async Pipeline & Replication Scalability)**:
  - Shard `NetBufferPool` into cache-line-aligned shards with lane hints and atomic telemetry; shard `NetworkHost` inbound queues per I/O lane while preserving per-connection ordering and backpressure isolation.
  - Replace duplicated baseline/pending `std::vector<uint8_t>` copies in `ReplicationSnapshot` with immutable shared `NetByteBlob` references (O(1) pointer fast-path diff and copy).
  - Add optional `sky::ThreadPool *` parallel Stage 2 dispatch to `ReplicationHost` with deterministic main-thread send ordering and benchmark coverage.
  - Cache deterministically sorted actor lists and reusable encoding scratch buffers in `ActorReplicationSource`.
  - Reuse persistent `asio::steady_timer` instances across Asio backends/control server and replace `AsioWebSocketBackend` linear `readBuffer.erase` with a read cursor + lazy compaction.
- **Phase 4B (Script-Agnostic Engine Gameplay Network Layer — zero `plugins/python` edits)**:
  - Reserve `CHANNEL_GAMEPLAY_RPC = 7` in `NetworkChannels.h`.
  - Add `NetIdentityComponent` (`NetAuthorityRole` + `ownerSession` + `archetypeTag`), auto-populated by `NetworkWorldHost::PostTickApply()`.
  - Add `OnRep` replication callback on `ActorReplicationSource`.
  - Add `NetworkRpcHost` on `CHANNEL_GAMEPLAY_RPC` supporting `Server` (owner-validated), `Client`, and `Multicast` RPCs wired into `NetworkWorldSession`.
  - Add `DynamicReplicatedComponent` (up to 64 dynamic typed slots implementing `IReplicationRecord` field-level delta) and value-handle `NetworkScriptFacade` (main-thread `PollEvents()`, zero `std::span`/`std::function`/Python dependency) reflected via `Network.World`.
- **Phase 4C (Production Completeness — All Non-Python Follow-Ups)**:
  - **Compression, Bitstream & Replay**: Optional LZ4 block compression in `SnapshotCodec` (with zip-bomb bounds and flag validation), `NetBitWriter`/`NetBitReader` (`NetBitStream.h`), and binary `ReplayRecorder`/`ReplayPlayer` (`NetworkReplay`).
  - **World & RPC Full Loop**: `NetworkWorldHost` authoritative actor tracking and automatic initial baseline sync on connect/reconnect, `NetworkWorldSession` automatic viewer AoI tracking from owned actor transforms, and `NetworkRpcHost::CallMulticastRpcForInterested` backed by `ReplicationHost::GetConnectionsViewing`.
  - **Seamless Zone Handover**: `ClusterMessageType::EntityHandover` + `EntityHandoverPacket` in `NetworkCluster`, `ActorReplicationSource::CaptureActorState`/`RestoreActorState`, and `DedicatedServerHost::HandoverActorToPeer`.
  - **Transport & Hosting**: Multi-lane `AsioWebSocketBackend` (`PumpLane`/`WakeupLane`), GNS bandwidth/MTU/STUN/symmetric tuning options, `DedicatedServerHost` worker pool / WebSocket / cluster listener / RPC+lane Prometheus metrics, `NetworkDiagnosticsModel` RPC/lane/time-series telemetry, and multi-client parallel loss/reconnect/key-rotation soak tests.

## Impact

- Affected spec: `network`
- Affected targets: `Network`, `NetworkControl`, `NetworkCluster`, `NetworkReplication`, `NetworkWorld`, `Network.World`, `Network.Editor`, `AsioNetwork.Static`, `GnsNetwork.Static`, `SkyDedicatedServer`, `NetworkBenchmark`, and all 13 unit test suites.
- Untouched by design: `plugins/python` (deferred until Python refactor completes) and third-party Jolt deterministic rebuild (`CROSS_PLATFORM_DETERMINISTIC`).
