## 1. Phase 4A — Async Pipeline & Replication Scalability
- [x] 1.1 Shard `NetBufferPool` into cache-line-aligned shards with lane hints and atomic telemetry
- [x] 1.2 Shard `NetworkHost` inbound queues per I/O lane while preserving per-connection ordering and backpressure isolation
- [x] 1.3 Introduce immutable shared `NetByteBlob` across `ReplicationSnapshot` cache, baselines, and pending snapshots
- [x] 1.4 Integrate optional `sky::ThreadPool` parallel Stage 2 execution in `ReplicationHost` and extend `NetworkBenchmark`
- [x] 1.5 Eliminate per-tick sorting and per-field buffer churn in `ActorReplicationSource`
- [x] 1.6 Reuse persistent `asio::steady_timer` across Asio backends/control server and add read cursor compaction to `AsioWebSocketBackend`

## 2. Phase 4B — Engine Gameplay Network Layer (Python-Independent)
- [x] 2.1 Reserve `CHANNEL_GAMEPLAY_RPC = 7` in `NetworkChannels.h`
- [x] 2.2 Implement `NetIdentityComponent` (`NetAuthorityRole`, `ownerSession`, `archetypeTag`) and auto-populate in `NetworkWorldHost::PostTickApply()`
- [x] 2.3 Add `OnRep` replication change callback to `ActorReplicationSource`
- [x] 2.4 Implement `NetworkRpcHost` (`Server` with ownership check, `Client`, `Multicast`) and wire into `NetworkWorldSession`
- [x] 2.5 Implement `DynamicReplicatedComponent` (up to 64 dynamic typed slots integrated with `ActorReplicationSource`)
- [x] 2.6 Implement value-handle `NetworkScriptFacade` (main-thread `PollEvents()`, reflected types in `RegisterNetworkWorldMeta`, zero `plugins/python` dependency)

## 3. Phase 4C — Production Completeness (All Non-Python Follow-Ups)
- [x] 3.1 Add optional LZ4 block compression to `SnapshotCodec` with flag/size validation and benchmark section
- [x] 3.2 Add `NetBitStream` (`NetBitWriter`/`NetBitReader`) and binary `ReplayRecorder`/`ReplayPlayer` (`NetworkReplay`)
- [x] 3.3 Add `NetworkWorldHost` late-join/reconnect initial actor sync, `NetworkWorldSession` auto-AoI tracking, and `NetworkRpcHost::CallMulticastRpcForInterested`
- [x] 3.4 Add `ClusterMessageType::EntityHandover`, `ActorReplicationSource::CaptureActorState`/`RestoreActorState`, and `DedicatedServerHost::HandoverActorToPeer`
- [x] 3.5 Upgrade `AsioWebSocketBackend` to multi-lane `PumpLane`/`WakeupLane` and add GNS bandwidth/MTU/STUN/symmetric config options
- [x] 3.6 Upgrade `DedicatedServerHost` (worker pool, WebSocket backend, cluster listener, CLI flags), `ControlPlaneService` Prometheus RPC/pool/lane metrics, and `NetworkDiagnosticsModel` RPC/lane/time-series telemetry

## 4. Verification
- [x] 4.1 Add unit tests for sharded pool/lanes, parallel Stage 2 replication, LZ4 compression, `NetBitStream`, `NetworkReplay`, Asio cursor/timer reuse & multi-lane WebSocket, `NetIdentityComponent`, `OnRep`, `NetworkRpcHost` (owner + AoI multicast), `DynamicReplicatedComponent`, `NetworkScriptFacade`, `EntityHandover`, `DedicatedServerHost` seamless handover/metrics, `NetworkDiagnosticsModel` RPC/series, and 24-client parallel loss/reconnect/key-rotation soak test
- [x] 4.2 Run `NetworkBenchmark` (1T vs 4T + LZ4 compression), all 13 test suites (171/171), `CMakeSourceOwnership` (26/26), headless `ldd`, and zero-throw/zero-`dynamic_cast` static scan
