## 1. Engine Core Consolidation (`engine/network/core`)
- [x] 1.1 Create `engine/network/core` (`Network` static library, Core + explicit optional `3rdParty::lz4`) removing dead `SKY_NETWORK_OPENSSL` branch.
- [x] 1.2 Implement value-handle `ITransport`, thread-safe factory `TransportRegistry`, and built-in `LoopbackTransport` + `NetworkSimulatorConfig`.
- [x] 1.3 Harden `NetworkHost`, `NetworkSession`, `NetBufferPool`, `NetworkAddress`, and `ByteCodec` (CSPRNG key, channel auth gate, control/data queue split, sync `Disconnect()`, failed-connect recovery, `Stop()`-safe marshaling, rate-limit before drop, lane cap).
- [x] 1.4 Merge and harden `Replication` (`SnapshotCodec`, `ReplicationHost`, `NetBitStream`, `NetQuantize`, `SpatialInterest`, `ReplicationTick`, `ReplicationInterpolation`, `NetworkReplay`) and fix `ReplicationBenchmark`.
- [x] 1.5 Merge and harden `Prediction` (`PredictionHost`, `LagCompensation`, `RewindHistoryBuffer`, `AdaptiveInterpolation`, `VisualErrorSmoother`, `PredictedReplicationRecord`).

## 2. World Adaptor Consolidation (`engine/network/adaptor`)
- [x] 2.1 Create `engine/network/adaptor` (`Network.World.Static` + `Network.World` gated by `SKY_BUILD_NETWORK`).
- [x] 2.2 Add `CommonPropertyKey::REPLICATION_CONDITION` and native `SET_REPLICATED()` on `TransformComponent` and `NetIdentityComponent`.
- [x] 2.3 Harden `ActorReplicationSource` (cross-DLL `Singleton` apply guard, non-reentrant record views, `IsValid()`/`GetReflectedObject()`/`ValidatePersistentData()`, base-class traversal, little-endian framing, `World::Reset()` cleanup).
- [x] 2.4 Upgrade `DynamicReplicatedComponent` wire format to self-describe slot schema with atomic `ApplyAll()` and JSON serialization.
- [x] 2.5 Harden `NetworkWorldHost` (paced late-join streaming, auth-gated sync, `IWorldEvent` tracking, archetype whitelist), `NetworkRpcHost` (auth + AoI cleanup), `NetworkWorldSession` (factory transport + PIE multi-world), and `NetworkWorldSubSystem` (`StartSimulation`/`StopSimulation`/`PreTick`/`Tick`/`OnWorldReset` + full config copy).

## 3. Single Plugin Domain (`plugins/network`) & Removal of Sprawl
- [x] 3.1 Remove `engine/network/{ecs,lockstep,control,cluster,editor}`, `NetworkScriptFacade`, and `plugins/network-{enet,asio,gns}`.
- [x] 3.2 Implement `plugins/network/udp` (`Network.Transport.Udp.Static` / `Network.Transport.Udp`) with repaired ENet (`DISCONNECT_TIMEOUT`, refcounted `Singleton<EnetRuntime>`, real `StopListen()`, `maxPayload`, thread-safe broadcast, factory registration).
- [x] 3.3 Implement `plugins/network/stream` (`Network.Transport.Stream.Static` / `Network.Transport.Stream`, `SKY_BUILD_NETWORK_STREAM`, `ASIO_NO_EXCEPTIONS`, TLS 1.2+ & hostname verification, DNS resolution, WS fixes, ASCII-only, factory registration).

## 4. Dedicated Server Consolidation (`tools/dedicated_server`)
- [x] 4.1 Move `ControlPlaneService` (+ optional `AsioControlServer`) and `ClusterNode` / `ClusterProtocol` into `tools/dedicated_server`.
- [x] 4.2 Harden Control Plane (fail-closed 403 default, env token, validate-before-mutate, thread-safe snapshot + command queue, HTTP smuggling & Slowloris guards, C-locale Prometheus).
- [x] 4.3 Harden Cluster Plane (chunked frames, bidirectional mesh, timeout/wrap safety, handler copy safety) and implement two-phase `EntityHandover` with rollback.
- [x] 4.4 Decouple `DedicatedServerHost` via `TransportRegistry`, call `RegisterNetworkWorldMeta()` + `world->StartSimulation()`, fix `--lanes > 64` OOB, drift-free clock loop, and signal handling.

## 5. Build, Configs, Docs & Verification
- [x] 5.1 Update `cmake/options.cmake`, `cmake/plugin_switches.cmake`, `cmake/thirdparty.cmake`, `engine/CMakeLists.txt`, `tools/CMakeLists.txt`, `plugins/plugins.json`, `configs/modules_{game,editor}.json`, `CMakePresets.json`, `export_presets.json`, CI workflows, `AGENTS.md`, and `docs/`.
- [x] 5.2 Build and pass all network tests (`NetworkTest`, `NetworkWorldTest`, `NetworkUdpTransportTest`, `NetworkStreamTransportTest`, `DedicatedServerTest`), `FrameworkTest`, `CMakeSourceOwnership`, and Python module configuration tests.
