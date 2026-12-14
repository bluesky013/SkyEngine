# Design: SkyEngine Network Stack v2

## Architecture Overview

1. **Bottom-Up Layering**
   - `Network` (`Core` only): transport seam (`INetBackend`, `ConnectionId`, `NetworkBackendRegistry`), 2-byte host logical-channel framing (`NetworkChannels.h`: reserved `0..6`, `CHANNEL_USER_BASE = 16`), `NetworkHost`, `NetBufferPool`, `ResumeKeyRing`/`ResumeTokenCodec`, `ByteCodec`.
   - `NetworkReplication` / `NetworkLockstep` / `NetworkControl` / `NetworkCluster` (`Network` only): framework-free protocol and simulation layers.
   - `NetworkPrediction` (`NetworkReplication` only): sequenced client input prediction, authoritative replay reconciliation, visual display smoothing, shared `RewindHistoryBuffer`, and `LagCompensationSystem`.
   - `NetworkWorld` (`NetworkReplication` + `Framework`) + `Network.World` module: `ActorReplicationSource` (reflected fields + per-field quantization + revision tracking), `NetworkWorldHost` (128-bit UUID spawn/despawn applied in `PostTickApply()`), `NetworkWorldSession`, and `NetworkWorldSubSystem` registered by `NetworkWorldModule` as the unique metadata owner.
   - `Network.Editor.Static` + `Network.Editor` (`EditorCore` only, no runtime reverse dependency): `NetworkDiagnosticsModel` + `NetworkEditorExtension` via `EditorActionRegistry` and `EditorExtensionRegistry`.
   - Plugins (`EnetNetwork.Static`, `AsioNetwork.Static`, `GnsNetwork.Static`): pure transport static libraries free of `Framework`; thin `*Module.cpp` targets link `Framework` and register roles into cross-DLL `Singleton<NetworkBackendRegistry>` (GNS takes precedence over unencrypted ENet when both are present).

2. **Concurrency & Ownership Contracts**
   - `NetworkHost` drains all inbound callbacks strictly on the caller/main thread in `Update()`.
   - In `OwnedThread` mode with `!threadSafeSend` backends, `Send`, `Close`, `Listen`, `Connect`, and `ProcessReconnect` marshal onto the owning I/O worker thread (`FlushOutbound`), using `SendById`/`CloseById`/`GetConnectionRttMs` value handles to prevent raw-pointer UAF and `SyncOp` rendezvous for synchronous `Listen`/`Connect` returns.
   - Asio backends wake sleeping `io.run_one()` loops via `asio::post` (never `io.stop()` on send/wakeup) and create `asio::ssl::context` from raw `SSL_CTX*` to avoid C++ exceptions.
   - `GnsRuntime` uses `sky::Singleton<GnsRuntime>` for cross-DLL process-wide GNS lifecycle ref-counting and callback routing.

3. **Replication, Prediction & Cloud Planes**
   - Stage 1 (`SnapshotCodec::GatherFrame`) encodes dirty records once per tick into an immutable `TickSnapshotFrame` backed by full 64-bit `(entity, type)` `EncodedRecordCache` keys.
   - Stage 2 filters by `ISpatialInterestIndex` (enter/exit radius hysteresis + always-relevant overrides), applies anti-starvation priority boost, packs within `NetworkHost::GetMaxUserPayload()`, and delta-compresses against selective 32-bit `ackBitfield` baselines.
   - `SkyDedicatedServer` reuses `NetworkWorldSession`, serves ENet or encrypted GNS gameplay connections alongside `AsioControlServer` HTTP probes and `AsioTcpTlsBackend` + `ClusterNode` cluster links, and supports `SIGINT`/`SIGTERM` graceful drain + redirect handover without render/editor dependencies.
