## Context

SkyEngine's subsystems enforce limits in isolation:
- **Aurora**: `FrameTransientPool` (`256 MiB`), `ResourceCatalog` (`256 MiB`), `ResourceUploader` (`16 MiB/frame`), `SceneAssetSource` (`256 MiB`, `1024` assets), `ShaderLocalCache` (`64 MiB` RAM / `512 MiB` disk), plus Texture Streaming independently claiming 50% of discrete VRAM (25% UMA).
- **Animation**: `AnimationWorldHost` linearly evaluates every `AnimationComponent` at full rate and full graph depth every tick; `AnimationPlan` already compiles graphs into flat `AnimOpRecord` arrays with per-op `AnimFrameState::opEnabled` masks, ready for LOD/node shedding.
- **Particle**: `ParticleSystem` enforces `maxParticles` in actor-insertion order (starving late high-priority VFX) and scales distance spawn rate without CPU-time, upload-byte, or significance coordination.
- **Audio / Physics / Navigation / Terrain / Vegetation / PVS**: Unbounded voices in Audio; hardcoded `256 MiB` shape prep cap in Jolt; duplicated per-tick load caps and hysteresis timers across Navigation/Terrain/Vegetation/PVS.
- **Platform**: `AdaptivePerfManager` exposes `IThermal::GetThermalHeadroom()` and `IPerformanceHint`, currently unwired.

Architectural constraints (`AGENTS.md`):
- Core logic modules (`Animation`, `Particle`, `Audio`, `Aurora.Core.Static`) may only depend on `Core` — never on `Framework` or plugins.
- `Core` and `Framework` are static libraries linked into multiple DLLs, so process-wide shared state must inherit `sky::Singleton<T>` (stored in `Environment`), reflection must have a single metadata owner, and CVars must not be registered via static-library file-scope globals.
- No C++ exceptions (`throw` / `try-catch`), no `dynamic_cast`, and contiguous enums must carry an exclusive `END` bound.

## Industry Engine Survey

| Engine | Mechanisms | Lessons Adopted for SkyEngine |
|---|---|---|
| **Unreal Engine** | `USignificanceManager` (universal `[0..N]` importance ranking); `AnimBudgetAllocator` (CPU ms time-slice dynamically steering `Update Rate Optimization (URO)` frame-skipping + staggered phase + per-`AnimNode` `LODThreshold` node shedding + pose interpolation); `r.Streaming.PoolSize` + `r.MipMapLODBias` + `r.SkeletalMeshLODBias` / `r.StaticMeshLODDistanceScale` under memory/perf pressure; `FXSystem` significance culling. | Separate **budget ledger + significance ranking + detail/rate planner** from domain execution. For Animation, combine staggered tick-interval throttling (`1/2/4/0`) with **node-level LOD shedding** (`AnimFrameState::opEnabled`) so secondary layers, additive blends, IK, and facial/finger nodes drop cleanly before locomotion degrades. |
| **Unity** | `QualitySettings.streamingMipmapsMemoryBudget` + `globalTextureMipmapLimit` + `lodBias`; `AnimatorCullingMode` (`AlwaysAnimate` / `CullUpdateTransforms` / `CullCompletely`); `ParticleSystem` culling & `maxParticles`. | Provide explicit global directives (`textureMipBias`, `meshLodBias`, `particleRateScale`) alongside per-pool byte/count caps so subsystems react coherently without hard-crashing. |
| **Frostbite / Naughty Dog** | Hierarchical memory arenas with soft/hard caps and temporary slack borrowing; phase-staggered character tick buckets to avoid frame-time spikes; budget-driven dynamic resolution / LOD / particle rate scaling; thermal & frame-time EWMA closed-loop controllers. | Use **two-phase reservation** (`Reserve -> Commit/Cancel -> Release`) to prevent async streaming overshoot; stagger throttled ticks by `entityId % interval`; smooth pressure with EWMA + asymmetric hysteresis (step down fast, recover slowly). |
| **O3DE / CryEngine** | Separate IO bandwidth, GPU upload, and resident VRAM pools; explicit pool pressure and deferral metrics; per-category CVar overrides. | Keep the 4 budget dimensions (`Capacity`, `PerFrameRate`, `Concurrency`, `TimeSlice`) distinct so IO stalls, CPU spikes, and VRAM pressure are diagnosed and mitigated independently. |

## Goals / Non-Goals

**Goals:**
- Provide a zero-framework-dependency `engine/core/budget` substrate usable by `Animation`, `Particle`, `Audio`, `Aurora`, `Framework`, and all plugins.
- Support hierarchical budgets across 4 orthogonal dimensions (`Capacity`, `PerFrameRate`, `Concurrency`, `TimeSlice`) with two-phase async reservation.
- Support **VRAM Soft Borrow & Pressure Reclaim** so flexible pools (`gpu.vram.textures`, `gpu.vram.geometry`) can utilize idle VRAM headroom and return it via staged degradation (texture mip downgrade → mesh LOD bias → eviction → emergency shed) when sibling pools or hardware VRAM enter pressure.
- Provide reusable **Significance**, **Hysteresis**, **Eviction**, and **Staggered Rate + Node-Shedding Detail** planners so Animation, Particle, Texture, and Audio share battle-tested policy primitives without duplicating boilerplate.
- Provide a Framework `BudgetCoordinator` with reflected `BudgetProfile` presets, single-owner `budget.*` CVars, and closed-loop VRAM/CPU/Thermal pressure directives.

**Non-Goals:**
- Replacing domain-specific formulas (UV texel density, bone math, particle physics, audio attenuation).
- Rewriting Texture Streaming, Animation, or Particle runtimes inside this foundational change (each migrates in its own follow-up change).
- Building the Sandbox Budget HUD panel in this change.

## Architecture

```
engine/core/budget (Core.lib — zero upward dependencies)
  ├── BudgetTypes.h          BudgetKind, BudgetPressureLevel, BudgetReclaimAction,
  │                          BudgetLimits, BudgetSnapshot, BudgetReservation,
  │                          BudgetQualityDirective, BudgetNames
  ├── BudgetRegistry.h/.cpp  Singleton<BudgetRegistry> (Environment-backed, cross-DLL)
  │                          Hierarchical pools, two-phase Reserve/Commit/Cancel/Release,
  │                          Soft Borrow & ComputeReclaimTarget, PerFrameRate/Concurrency/TimeSlice
  └── BudgetPolicy.h/.cpp    ComputeSignificance, HysteresisController<T>,
                             PlanEvictions, PlanDetailAssignments (staggered URO + node-shedding)

engine/framework/budget (Framework.lib)
  ├── BudgetProfile.h/.cpp   Reflected project/platform budget config + Presets (CoreReflection owner)
  └── BudgetCoordinator.h/.cpp Singleton<BudgetCoordinator>
                             Init/Shutdown symmetric pool & CVar registration,
                             Hardware VRAM/RAM partitioning,
                             VRAM + FrameTime + AdaptivePerfManager::IThermal pressure loop
                             -> publishes BudgetQualityDirective & pool cap adjustments
```

## Decisions

### D1: Split pure budget substrate (`Core`) from orchestration/policy (`Framework`)
`Animation`, `Particle`, `Audio`, and `Aurora.Core.Static` link `Core` only. Putting `BudgetRegistry`, two-phase reservations, and policy primitives in `engine/core/budget` lets every core subsystem participate directly without violating `AGENTS.md` layering. Reflection (`BudgetProfile`), CVars, platform presets, and `AdaptivePerfManager` wiring live in `engine/framework/budget`.

### D2: Four orthogonal dimensions with two-phase `Capacity` reservations
A single byte counter cannot separate IO latency from VRAM residency or CPU frame spikes. `BudgetKind` distinguishes:
- `CAPACITY`: tracks both `used` (resident) and `reserved` (in-flight async reads/uploads). Admission checks `used + reserved + amount`, eliminating the cross-frame overshoot bug in Texture Streaming and matching upgrade peak memory (`fallback + full`). `ScopedBudgetReservation` guarantees RAII cancel on early return.
- `PER_FRAME_RATE`: resets on `BeginFrame()` (IO read bytes/frame, GPU upload bytes/frame, creates/frame, tile applies/frame).
- `CONCURRENCY`: bounded in-flight slots (async streaming reads, path queries, shape preps).
- `TIME_SLICE`: microsecond CPU/GPU frame budget with EWMA smoothing (`ReportTimeUs`).

### D3: Hierarchical VRAM Soft Borrow & Staged Pressure Reclaim
Root pool `gpu.vram` is derived by `BudgetCoordinator` from hardware `DeviceMemoryInfo` (with UMA vs discrete fraction and platform fallback) and partitioned by `BudgetProfile` weights across:
- `gpu.vram.textures` (`canBorrowSlack = true`, `reclaimPriority = 10` — yields borrowed slack first)
- `gpu.vram.geometry` (`canBorrowSlack = true`, `reclaimPriority = 20` — yields only after texture slack is exhausted)
- `gpu.vram.lighting` (`reclaimPriority = 30`, GI probes / env LUTs / shadows)
- `gpu.vram.particles` (`reclaimPriority = 40`, future GPU particle pools)
- `gpu.vram.transient` (`reclaimPriority = 50`, render targets / framegraph transient heaps)

When `gpu.vram` has idle headroom, a pool with `canBorrowSlack = true` may exceed its own `hardCap` up to parent headroom, recording `borrowedSlack`. When another sibling claims its guaranteed share or hardware `availableBytes` shrinks:
1. `BudgetRegistry::ComputeReclaimTarget(poolId)` greedily allocates `parentNeed` across borrowing buckets in ascending `reclaimPriority` order (`textures` before `geometry`), so `geometry` (Mesh LOD) is not forced to degrade while `textures` still holds returnable slack, and reports exact `reclaimBytes` plus a staged `BudgetReclaimAction`:
   - `TRIM_SLACK`: return borrowed headroom without visible quality loss (evict unneeded/offscreen caches).
   - `STEP_DOWN_QUALITY`: raise `textureMipBias` (step textures from `FULL` → `FALLBACK`/coarser mip) and `meshLodBias` (force coarser mesh LODs, reducing active geometry/skinning pressure).
   - `EVICT_UNNEEDED`: aggressively reclaim LRU unpinned resources regardless of soft hysteresis margins.
   - `EMERGENCY_SHED`: drop optional lighting/GI/particle caches and clamp `textureMipBias` / `meshLodBias` harder to prevent OOM/device loss.
2. `BudgetCoordinator` maps VRAM + GPU + CPU + Thermal pressure into `BudgetQualityDirective`, giving Aurora (`LodGroup` / `PreparedScene` / `TextureStreamingPolicy` / `SceneGi` / `SceneEnvironment`) and Particle/Animation one coherent set of degradation knobs.

### D4: Reusable Significance, Hysteresis, Eviction, and Staggered Detail/Node-Shedding Planners
- **`ComputeSignificance`**: combines `SignificanceClass` (`CRITICAL`, `HERO`, `GAMEPLAY`, `AMBIENT`, `BACKGROUND`) with `screenCoverage`, `distance`, `visible`, and `userWeight` into a deterministic `[0, 1]` score with non-overlapping priority bands so `CRITICAL`/`HERO` assets and VFX are never starved by ambient clutter.
- **`HysteresisController<LevelT>`**: templated value state machine enforcing immediate upgrades, `downgradeFrames` delay, `unloadFrames` delay, and `minResidentFrames` age protection.
- **`PlanEvictions`**: pure deterministic victim selector respecting `pinned`, `alwaysResident`, and `minResidentFrames`, prioritizing `unneeded` over `overQuality`, then lowest priority, oldest `lastUsedFrame`, and largest `reclaimBytes`.
- **`PlanDetailAssignments`** (industry-aligned Animation & VFX CPU budgeting):
  - Ranks instances by `significance` (never actor insertion order).
  - Assigns each instance a `DetailTier` (`FULL`, `REDUCED`, `MINIMAL`, `FROZEN`) and staggered `tickInterval` (`1`, `2`, `4`, `0`) with phase `stableKey % tickInterval` so throttled evaluations spread evenly across frames instead of spiking together.
  - Emits an `enabledFeatureMask` (`DetailFeatureBit` bitmask) and `boneLodLevel` (`0` full skeleton → `1` drop fingers/facial → `2` core silhouette → `3` frozen) directly supporting **selective node/module & bone-LOD shedding**:
    - For **Animation** (mapping directly onto `AnimationPlan` / `AnimFrameState::opEnabled` and `AnimationBoneMask`):
      - `FULL`: `tickInterval = 1`, `boneLodLevel = 0`, all nodes active (`PRIMARY | SECONDARY_LAYERS | ADDITIVE_BLENDS | CONSTRAINTS_IK | MOTION_MATCHING | SECONDARY_PHYSICS | FINE_DETAIL`).
      - `REDUCED`: `tickInterval = 2` (with `interpolateSkipped = true` for `HERO`/`GAMEPLAY`), `boneLodLevel = 1`, sheds `FINE_DETAIL` and `SECONDARY_PHYSICS`, and sheds `MOTION_MATCHING` for `GAMEPLAY`/`AMBIENT` (keeping `MOTION_MATCHING` on `CRITICAL`/`HERO`).
      - `MINIMAL`: `tickInterval = 4` (`interpolateSkipped = false`), `boneLodLevel = 2`, evaluates `PRIMARY` locomotion only — `AnimFrameState::DisableOps` skips all `AdditiveBlend` / secondary `Layer` / `CONSTRAINTS_IK` / `MOTION_MATCHING` ops without rebuilding the compiled `AnimationPlan`.
      - `FROZEN`: `tickInterval = 0`, `boneLodLevel = 3` (offscreen or beyond cull distance), skips pose evaluation entirely while keeping clock/root-motion advancement when flagged.
    - **Editor Preview Exemption**: instances with `exemptFromThrottling = true` (e.g., Sandbox character/material/particle preview viewports) always stay `FULL` / `60Hz` / `boneLodLevel = 0` without consuming main-scene CPU/count budgets; VRAM/RAM allocations using `BudgetReservePolicy::EXEMPT` are never blocked while still truthfully accounting real hardware memory.
    - For **Particle / VFX**:
      - `FULL`: full spawn rate, collisions, lights, trails, sub-emitters.
      - `REDUCED`: drops optional lights & secondary collision/sub-emitter modules and scales `rateScale`.
      - `MINIMAL`: core billboard/mesh simulation only at reduced rate.
      - `FROZEN`: paused/culled.

### D5: Single-Owner Reflection and Symmetric CVar Ownership
- `BudgetProfile::Reflect(SerializationContext *)` is called once from `CoreReflection(SerializationContext *)` (no static-bool or `once_flag` guards).
- `BudgetCoordinator` owns its `CVar<T>` instances as members created in `Init()` and destroyed in `Shutdown()` (never file-scope globals in a static library), preventing duplicate registration across DLLs.

### D6: Asymmetric Hysteresis in Pressure Feedback Loop
To prevent oscillation (e.g., dropping mip bias for 1 frame, pressure drops, restoring immediately, spiking again):
- `BudgetCoordinator` steps pressure **up** quickly (configurable `pressureEscalateFrames`, default `3` frames, immediate on `CRITICAL`),
- and steps pressure **down** slowly (configurable `pressureRecoverFrames`, default `45` frames).

### D7: Process-level Multi-Threaded Safety & Concurrency
- `BudgetRegistry` uses `std::shared_mutex` for read-mostly snapshot/query concurrency and a lock-free seqlock (`directiveSeq_`) for `GetDirective()` so high-frequency worker threads (Animation/Particle parallel jobs, Streaming IO workers, Render coordinator) never block on mutexes.
- `BudgetReservation` carries a monotonic `epoch` so stale worker tokens spanning a reset/shutdown become safe no-ops on `Commit`/`Cancel`.
- `TIME_SLICE` pools support `AccumulateTimeUs(id, deltaUs)` for parallel worker fan-outs (flushed and EWMA-smoothed on `BeginFrame()`).
- `BudgetCoordinator` guards its mutable state with `std::mutex`, tracks CVar updates via `std::atomic<bool>`, and destroys owned CVars outside the lock in `Shutdown()` to prevent lock-order inversion with `CommandRegistry`.

## Risks / Trade-offs

- [Mutex contention on `BudgetRegistry` hot paths] -> Per-frame subsystems should read cached `BudgetSnapshot` / `BudgetQualityDirective` once per frame and batch-report totals (`TryConsume`/`ReportTimeUs`) rather than locking per particle or per bone.
- [Soft Borrow oscillation between Texture Streaming and TransientPool] -> Protect sibling `guaranteedMin`, smooth pressure with EWMA, and use asymmetric hysteresis (`3` frames escalate / `45` frames recover).
- [Over-aggressive Animation node shedding causing visual pops on gameplay characters] -> `CRITICAL` and `HERO` classes are clamped to `minDetailTier = FULL` / `REDUCED` via `DetailInstanceInput::maxAllowedDegradation`, ensuring player and boss rigs keep IK and full rate.

## Migration Plan

1. Land `add-engine-budget-core` (`Core` + `Framework` + tests) on `feat/engine-budget-core` with zero regressions to existing modules.
2. Rebase/apply `feat/texture-streaming` onto the budget core, fix the 8 reviewed bugs, and migrate Texture Streaming / `FrameTransientPool` / `ResourceUploader` / `SceneAssetSource` to `BudgetRegistry` + `BudgetCoordinator`.
3. Migrate `ParticleSystem` (significance + count/time budgets + module shedding) and `AnimationWorldHost` + `AnimationPlan` (staggered URO + `opEnabled` node shedding + `cpu.frame_us.animation`).
4. Adopt in Audio, Navigation, Terrain, Vegetation, Physics, and add a unified Sandbox Budget & Pressure panel.
