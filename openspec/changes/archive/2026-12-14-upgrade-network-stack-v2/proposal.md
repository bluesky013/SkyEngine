# Change: Upgrade Network Stack v2

## Why

The initial SkyEngine network prototype left critical protocol bugs, missing replication/prediction/scale features, and unimplemented cloud/encrypted transport planes:
- `NetworkHost` indexed backend physical channels directly by upper-layer logical channel IDs (breaking control frames on 4-channel ENet), lacked channel multiplexing/multi-observer hooks, left wire enums unchecked, advanced snapshot sequences on dormant ticks, truncated 64-bit entity keys in encode caches, and lacked chunked lockstep resync.
- `NetworkReplication` re-iterated and re-encoded `IReplicationSource` per connection, had no spatial AoI or quantization, lacked selective ACK baseline recovery, and had no host-level `World` actor lifecycle / `WorldSubSystem` module.
- Client-side prediction, server lag compensation, encrypted UDP (`GnsBackend`), TLS/mTLS & WebSocket (`AsioTcpTlsBackend`, `AsioWebSocketBackend`), HTTP control plane (`NetworkControl` + `AsioControlServer`), cluster RPC (`NetworkCluster`), headless dedicated server (`SkyDedicatedServer`), and editor diagnostics (`Network.Editor`) were absent.

## What Changes

- **Core Protocol & Threading**: 2-byte logical channel host framing (`NetworkChannels.h`), multiplexed channel dispatch and multi-observer hooks, exclusive `Count` enum bounds checking, `NetBufferPool`, per-lane `OwnedThread` pumping with `Wakeup()` and deferred `Listen`/`Connect`/`Send`/`Close`, 256-bit rotating `ResumeKeyRing` with replay protection and revocation, encryption gating, per-connection backpressure and rate limiting.
- **Replication v2 & World Integration**: Shared per-tick `TickSnapshotFrame` gather, `ISpatialInterestIndex` (`UniformGridInterestIndex`) with enter/exit hysteresis, anti-starvation priority boost, selective 32-bit `ackBitfield` baseline tracking, deterministic `NetQuantize` codecs (bounded float16, half-float16, Vec3, octahedral normal32, smallest-three quat48), `NetworkWorldHost` / `NetworkWorldSession` / `NetworkWorldSubSystem` with `Network.World` runtime module.
- **Prediction, Lag Compensation & Lockstep Hardening**: `NetworkPrediction` (`PredictionHost`, `RewindHistoryBuffer`, `VisualErrorSmoother`, `AdaptiveInterpolationBuffer`, `PredictedReplicationRecord`, `LagCompensationSystem`), chunked lockstep resync, rollback CPU budget, and `DeterministicTraceRecorder`.
- **Cloud Planes, Encrypted Transports & Ecosystem**: `NetworkControl` (HTTP `/healthz`, `/readyz`, `/metrics`, Bearer-authenticated `/admin/drain` & `/admin/redirect`), `NetworkCluster` async RPC, `plugins/network-asio` (`AsioTcpTlsBackend`, `AsioWebSocketBackend`, `AsioControlServer`), `plugins/network-gns` (encrypted Valve GameNetworkingSockets UDP), `plugins/network-enet` hardening, `SkyDedicatedServer` headless binary, and `Network.Editor` toolkit-independent diagnostics.

## Impact

- Affected spec: `network`
- Affected targets: `Network`, `NetworkReplication`, `NetworkPrediction`, `NetworkLockstep`, `NetworkControl`, `NetworkCluster`, `NetworkWorld`, `Network.World`, `Network.Editor.Static`, `Network.Editor`, `EnetNetwork{.Static}`, `AsioNetwork{.Static}`, `GnsNetwork{.Static}`, `SkyDedicatedServer{.Static}`.
- Module boundaries preserved: zero `engine -> plugins` dependencies, plugin `.Static` libs free of `Framework`, `SkyDedicatedServer` free of Aurora/Sandbox/rendering dependencies, zero exceptions (`throw`/`try`/`catch`) and zero `dynamic_cast`.
