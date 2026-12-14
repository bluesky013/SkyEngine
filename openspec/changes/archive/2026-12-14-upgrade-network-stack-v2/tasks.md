## 1. Core Protocol, Security & Threading
- [x] 1.1 Add 2-byte logical-channel host framing (`NetworkChannels.h`), channel handler multiplexing, and multi-observer lifecycle hooks in `NetworkHost`
- [x] 1.2 Add exclusive `Count` sentinels and checked binary decoding for all wire protocol enums
- [x] 1.3 Add `NetBufferPool`, per-lane `OwnedThread` pumping, `Wakeup()` / `WakeupLane()`, value-based `SendById`/`CloseById`/`GetConnectionRttMs`, and `OwnedThread` marshaling for `Listen`/`Connect`/`ProcessReconnect`
- [x] 1.4 Implement 256-bit `ResumeKeyRing`, nonce replay protection, session revocation, `requireEncryption` gate, per-connection queue quotas, rate limiting, and draining transport close + timeout

## 2. Replication v2 & World Integration
- [x] 2.1 Fix dormant tick sequence advance, 64-bit `(entity, type)` record keys, shared `TickSnapshotFrame` gather, selective 32-bit `ackBitfield` baselines, and anti-starvation scheduling
- [x] 2.2 Implement `ISpatialInterestIndex` (`UniformGridInterestIndex`) with hysteresis and deterministic `NetQuantize` codecs (float16, bounded float/Vec3, octahedral normal32, smallest-three quat48)
- [x] 2.3 Implement `NetworkWorldHost`, `NetworkWorldSession`, `ActorReplicationSource` revision tracking + per-field quantization, `NetworkWorldSubSystem`, and `Network.World` runtime module

## 3. Prediction, Lag Compensation & Lockstep
- [x] 3.1 Implement `NetworkPrediction` (`PredictionHost`, `RewindHistoryBuffer`, `VisualErrorSmoother`, `AdaptiveInterpolationBuffer`, `PredictedReplicationRecord`)
- [x] 3.2 Implement `LagCompensationSystem` sharing `RewindHistoryBuffer` for rewound raycast and sphere-overlap hit queries
- [x] 3.3 Implement chunked lockstep resync, rollback CPU budget telemetry, and `DeterministicTraceRecorder` / `CompareTraces`

## 4. Transports, Cloud Planes, Dedicated Server & Editor
- [x] 4.1 Harden `EnetBackend` (maxConnections, handle generation validation, live RTT, real-UDP control conformance) and strip `Framework` from transport `.Static` targets
- [x] 4.2 Implement `NetworkControl`, `NetworkCluster`, and `plugins/network-asio` (`AsioTcpTlsBackend`, `AsioWebSocketBackend`, `AsioControlServer`) with zero-throw OpenSSL/Asio
- [x] 4.3 Implement `plugins/network-gns` (`GnsBackend`, `GnsRuntime` cross-DLL singleton, enforced X25519+AES-256-GCM encryption, IPv4/IPv6 conformance)
- [x] 4.4 Implement headless `SkyDedicatedServer` (zero render/editor deps, graceful drain/redirect handover) and `Network.Editor` (`NetworkDiagnosticsModel`, `NetworkEditorExtension`, `NetworkEditorModule`)

## 5. Verification
- [x] 5.1 Pass all 13 network test suites (154/154 tests), `CMakeSourceOwnership`, zero-throw/zero-`dynamic_cast` static scan, `NetworkBenchmark`, and `ldd SkyDedicatedServer` dependency check
