## ADDED Requirements

### Requirement: Bounded production multi-worker defaults, CLI overrides, and info reporting

Aurora SHALL provide `ResolveDefaultRendererWorkers(uint32_t hardwareThreads)` returning bounded `(prepareWorkers, encodeWorkers)` counts that avoid thread oversubscription (`1/1` on `<= 2` cores, `2/2` on `3..4` cores, `clamp(cores / 4, 2, 4)` each on `>= 5` cores). `AuroraModule` and `EditorRenderer` SHALL initialize renderer worker counts from `ResolveDefaultRendererWorkers()` unless overridden via `--aurora-prepare-workers <N>` or `--aurora-encode-workers <N>` (validated in `[1, 64]`), and SHALL accept `--aurora-transient-aliasing object|heap` (defaulting to `HEAP`, rejecting unknown values with `INVALID_ARGUMENT`), while `RendererProvider::Create` continues rejecting out-of-range values. `RendererInfo` SHALL expose the active `prepareWorkers`, `encodeWorkers`, and `transientAliasingMode` settings.

#### Scenario: Production hosts resolve bounded multi-worker counts and honor CLI overrides
- **WHEN** `AuroraModule` initializes without worker flags on a multi-core machine, or with explicit `--aurora-prepare-workers 2 --aurora-encode-workers 3` flags, or with an invalid value such as `0` or `128`
- **THEN** default initialization selects bounded counts `> 1` without exceeding available cores, explicit valid flags override both worker counts and appear in `RendererInfo`, and invalid flags fail explicitly with `INVALID_ARGUMENT`

### Requirement: Adaptive parallel prepare chunking and wakeup-driven backpressure

`RendererRuntime` SHALL compute adaptive prepare chunk sizes when `prepareWorkers > 1` (targeting `~2 * prepareWorkers` chunks clamped to `[64, 512]` rows instead of a fixed `1024`) and scale `PrepareOutputConfig` budgets (`maxOutputRecords`, `maxOutputBytes`, `maxParallelNodes`) so editor scenes with geometry snapshots enabled parallelize cleanly without false budget exhaustion or premature serial fallback. When pending frames reach `maxPendingPackets`, `RendererRuntime::Prepared` SHALL wait on a wakeup-driven condition notified by encoding/submission completion rather than polling with `sleep_for(1ms)`.

#### Scenario: Medium and large scenes parallelize prepare cleanly without 1ms sleep stalls
- **WHEN** `RendererRuntime` runs with `prepareWorkers = 2` and `encodeWorkers = 2` on scenes ranging from 300 to 15,000 entities with geometry snapshots enabled under multi-frame backpressure, rapid resize, and cancellation
- **THEN** prepare splits into multiple parallel chunks (`prepareChunks > 1`, `prepareSerialFallback == false`), backpressure wakes immediately upon slot completion without 1ms polling delays, and all frames complete or cancel cleanly without deadlocks or validation errors

### Requirement: Renderer CPU phase timings, runtime GPU profiling toggle, and FrameGraph telemetry export

`IRenderer` SHALL expose `SetGpuProfilingEnabled(bool)` and `SetTransientAliasingMode(TransientAliasingMode)` to toggle FrameGraph GPU timestamp profiling and transient aliasing mode (`OBJECT` vs `HEAP`) dynamically at runtime. `FrameCompleted` SHALL carry combined `FrameGraphTelemetry` populated with coordinator CPU phase timings (`applyMs`, `prepareMs`, `buildGraphMs`, `compileMs`, `encodeWaitMs`, `submitMs`, `totalCpuMs`), prepare parallelism metrics (`prepareWorkers`, `prepareChunks`, `prepareSerialFallback`), active aliasing mode, upload sub-allocator counters, and backend FrameGraph/memory/cache metrics.

#### Scenario: FrameCompleted delivers end-to-end CPU, GPU, memory, and worker telemetry
- **WHEN** a frame completes on `IRenderer` after toggling `SetGpuProfilingEnabled(true)`
- **THEN** the `FrameCompleted` event provides non-negative CPU phase timings, active `prepareWorkers`/`encodeWorkers`, live/culled pass counts, transient logical vs physical heap bytes, cache hit/miss counts, and GPU pass intervals
