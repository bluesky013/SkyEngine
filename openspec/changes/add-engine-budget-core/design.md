## Context

SkyEngine's subsystems enforce limits in isolation:
- **Aurora**: `FrameTransientPool` (`256 MiB`), `ResourceCatalog` (`256 MiB`), `ResourceUploader` (`16 MiB/frame`), `SceneAssetSource` (`256 MiB`, `1024` assets), `ShaderLocalCache` (`64 MiB` RAM / `512 MiB` disk), plus Texture Streaming independently claiming 50% of discrete VRAM (25% UMA).
- **Animation**: `AnimationWorldHost` linearly evaluates every `AnimationComponent` at full rate and full graph depth every tick; `AnimationPlan` already compiles graphs into flat `AnimOpRecord` arrays with per-op `AnimFrameState::opEnabled` masks, ready for LOD/node shedding.
- **Particle**: `ParticleSystem` enforces `maxParticles` in actor-insertion order (starving late high-priority VFX) and scales distance spawn rate without CPU-time, upload-byte, or significance coordination.
- **Audio / Physics / Navigation / Terrain / Vegetation / PVS**: Unbounded voices in Audio; hardcoded `256 MiB` shape prep cap in Jolt; duplicated per-tick load caps and hysteresis timers across Navigation/Terrain/Vegetation/PVS.
- **Platform**: `AdaptivePerfManager` exposes `IThermal::GetThermalHeadroom()` and `IPerformanceHint`, currently unwired.

Architectural constraints (`AGENTS.md`):
- Core logic modules (`Animation`, `Particle`, `Audio`, `Aurora.Core.Static`) may only depend on `Core` — never on `Framework` or plugins.
- `Core` and `Framework` must remain domain-agnostic: concrete domain pool names (`gpu.vram.textures`, `cpu.frame_us.animation`, etc.), domain feature bits, and domain configs belong in their respective subsystems/plugins, not hardcoded in `Core` or `Framework`.
- `Core` and `Framework` are static libraries linked into multiple DLLs, so process-wide shared state must inherit `sky::Singleton<T>` (stored in `Environment`), reflection must have a single metadata owner, and CVars must not be registered via static-library file-scope globals.
- No C++ exceptions (`throw` / `try-catch`), no `dynamic_cast`, and contiguous enums must carry an exclusive `END` bound.

## Industry Engine Survey

| Engine | Mechanisms | Lessons Adopted for SkyEngine |
|---|---|---|
| **Unreal Engine** | `USignificanceManager` (universal `[0..N]` importance ranking); `AnimBudgetAllocator` (CPU ms time-slice dynamically steering `Update Rate Optimization (URO)` frame-skipping + staggered phase + per-`AnimNode` `LODThreshold` node shedding + pose interpolation); `r.Streaming.PoolSize` + `r.MipMapLODBias` + `r.SkeletalMeshLODBias` / `r.StaticMeshLODDistanceScale` under memory/perf pressure; `FXSystem` significance culling. | Separate **budget ledger + significance ranking + generic detail/rate planner** from domain execution. `Core` provides `PlanDetailAssignments` emitting `DetailTier`, staggered `tickInterval`, `detailLod`, and a caller-defined `DetailFeatureProfile` mask; Animation maps that onto `AnimFrameState::opEnabled` and `AnimationBoneMask`, while Particle maps it onto emitter modules. |
| **Unity** | `QualitySettings.streamingMipmapsMemoryBudget` + `globalTextureMipmapLimit` + `lodBias`; `AnimatorCullingMode` (`AlwaysAnimate` / `CullUpdateTransforms` / `CullCompletely`); `ParticleSystem` culling & `maxParticles`. | Publish coherent global pressure signals (`BudgetPressureState`: `vramPressure`, `ramPressure`, `cpuPressure`, `gpuPressure`, `thermalPressure`, `vramReclaimAction`, `vramScale`, `computeScale`, `forcedMinDetailTier`) so each domain translates them locally into mip bias, mesh LOD bias, rate scale, or detail tier without central coupling. |
| **Frostbite / Naughty Dog** | Hierarchical memory arenas with soft/hard caps and temporary slack borrowing; phase-staggered character tick buckets to avoid frame-time spikes; budget-driven dynamic resolution / LOD / particle rate scaling; thermal & frame-time EWMA closed-loop controllers. | Use **two-phase reservation** (`Reserve -> Commit/Cancel -> Release`) to prevent async streaming overshoot; stagger throttled ticks by `stableKey % interval`; smooth pressure with EWMA + asymmetric hysteresis (step down fast, recover slowly). |
| **O3DE / CryEngine** | Separate IO bandwidth, GPU upload, and resident VRAM pools; explicit pool pressure and deferral metrics; per-category CVar overrides. | Keep the 4 budget dimensions (`CAPACITY`, `PER_FRAME_RATE`, `CONCURRENCY`, `TIME_SLICE`) distinct so IO stalls, CPU spikes, and VRAM pressure are diagnosed and mitigated independently. |

## Goals / Non-Goals

**Goals:**
- Provide a zero-framework-dependency, domain-agnostic `engine/core/budget` substrate usable by `Animation`, `Particle`, `Audio`, `Aurora`, `Framework`, and all plugins.
- Keep `Core` and `Framework` free of concrete subsystem pool names, domain configs, and domain-specific directives: `Core`/`Framework` own only the 7 physical/platform roots, and subsystems dynamically register/unregister their own child pools with weights and reclaim priorities.
- Support automatic parent-to-child cap derivation (`deriveCapFromParent` + `RebalanceChildren`) so hardware VRAM updates automatically partition caps across whichever domain pools are currently loaded.
- Support **Two-Stage Priority-Ordered Pressure Reclaim**: Stage 1 returns borrowed slack in ascending `reclaimPriority` order (e.g., textures before geometry); Stage 2 handles severe parent `HIGH`/`CRITICAL` excess (e.g., sudden hardware VRAM shrink) by reclaiming above-`guaranteedMin` allocations in priority order.
- Provide wait-free 64-bit atomic `BudgetPressureState` reads and parallel `shared_lock` + atomic `AccumulateTimeUs` for multi-threaded worker jobs.
- Provide reusable **Significance**, **Hysteresis**, **Eviction**, and **Staggered Rate + Generic LOD / Caller-Defined Feature-Mask** planners.

**Non-Goals:**
- Hardcoding `gpu.vram.textures`, `cpu.frame_us.animation`, `maxActiveParticles`, or `textureMipBias` inside `Core` or `Framework`.
- Replacing domain-specific formulas (UV texel density, bone math, particle physics, audio attenuation).
- Rewriting Texture Streaming, Animation, or Particle runtimes inside this foundational change (each migrates in its own follow-up change).
- Building the Sandbox Budget HUD panel in this change.

## Architecture

```
engine/core/budget (Core.lib — zero upward dependencies, domain-agnostic)
  ├── BudgetTypes.h          BudgetKind, BudgetPressureLevel, BudgetReclaimAction,
  │                          BudgetReservePolicy, BudgetLimits (deriveCapFromParent),
  │                          BudgetSnapshot, BudgetReservation, BudgetPressureState,
  │                          BudgetRootNames (7 physical/platform roots only)
  ├── BudgetRegistry.h/.cpp  Singleton<BudgetRegistry> (Environment-backed, cross-DLL)
  │                          std::deque<PoolState>, RegisterPool/UnregisterPool,
  │                          RebalanceChildren, two-phase Reserve/Commit/Cancel/Release,
  │                          Two-stage priority-ordered ComputeReclaimTarget,
  │                          shared_lock + atomic AccumulateTimeUs,
  │                          wait-free 64-bit atomic Set/GetPressureState
  └── BudgetPolicy.h/.cpp    ComputeSignificance, HysteresisController<T>,
                             PlanEvictions, PlanDetailAssignments (staggered URO +
                             generic detailLod + caller-supplied DetailFeatureProfile)

engine/framework/budget (Framework.lib — physical roots & orchestration only)
  ├── BudgetProfile.h/.cpp   Reflected platform root budget config + Presets (CoreReflection owner)
  └── BudgetCoordinator.h/.cpp Singleton<BudgetCoordinator>
                             Init/Shutdown symmetric 7 root pools & 5 root budget.* CVars,
                             Name-keyed SetPoolOverride/ClearPoolOverride for domain pools,
                             Hardware VRAM/RAM root scaling (auto-rebalances child pools),
                             VRAM + RAM + FrameTime + AdaptivePerfManager::IThermal pressure loop
                             -> publishes wait-free BudgetPressureState

Domain Subsystems (follow-up changes — each owns its pool names, weights, CVars & feature masks):
  ├── Aurora / TextureStreaming  registers "gpu.vram.textures" (w=0.50, prio=10, borrow=true),
  │                              "gpu.vram.geometry" (w=0.20, prio=20, borrow=true),
  │                              "gpu.vram.lighting", "gpu.vram.transient" under gpu.vram
  ├── Animation                  registers "cpu.frame_us.animation" under cpu.frame_us,
  │                              defines AnimFeatureBit & DetailFeatureProfile (IK/MotionMatching/etc.)
  ├── Particle                   registers "gpu.vram.particles", "cpu.frame_us.particle",
  │                              "count.particles.active", defines ParticleFeatureProfile
  └── Audio / Physics / Nav / ... registers own child pools under cpu.ram / cpu.frame_us / count.*
```

## Decisions

### D1: Strict domain decoupling — physical roots in Core/Framework, domain pools in domain modules
`Core` and `Framework` must not become a monolith of every subsystem's budget names, weights, or quality knobs:
- `BudgetRootNames` in `Core` defines **only** the 7 physical/platform roots (`GPU_VRAM`, `CPU_RAM`, `CPU_FRAME_US`, `IO_READ_BYTES_PER_FRAME`, `IO_CONCURRENT_READS`, `GPU_UPLOAD_BYTES`, `GPU_UPLOAD_CREATES`).
- `BudgetCoordinator` creates and manages **only** those 7 root pools and 5 root `budget.*` CVars (`budget.vram.overrideMiB`, `budget.ram.capMiB`, `budget.frame.targetMs`, `budget.io.readMiBPerFrame`, `budget.gpu.uploadMiBPerFrame`).
- Each domain subsystem defines its own pool name constants, registers its child pool(s) under the corresponding root handle (`BudgetCoordinator::GetVramRootPool()`, etc.) during its own module `Init`, and calls `BudgetRegistry::UnregisterPool` during `Shutdown`.
- When a child sets `BudgetLimits::deriveCapFromParent = true` with a relative `weight`, `BudgetRegistry::RebalanceChildren` automatically computes its `hardCap`/`softCap` whenever siblings register/unregister or whenever `BudgetCoordinator::UpdateHardwareMemory` updates the parent root cap.
- `BudgetCoordinator::SetPoolOverride(poolName, limits)` / `ClearPoolOverride(poolName)` allows project configs or tests to override any domain pool by name before or after the domain registers it, without coupling `Framework` to domain types.

### D2: Four orthogonal dimensions with two-phase `CAPACITY` reservations
A single byte counter cannot separate IO latency from VRAM residency or CPU frame spikes. `BudgetKind` distinguishes:
- `CAPACITY`: tracks both `used` (resident) and `reserved` (in-flight async reads/uploads). Admission checks `used + reserved + amount`, eliminating the cross-frame overshoot bug in Texture Streaming and matching upgrade peak memory (`fallback + full`). `ScopedBudgetReservation` guarantees RAII cancel on early return.
- `PER_FRAME_RATE`: resets on `BeginFrame()` (IO read bytes/frame, GPU upload bytes/frame, creates/frame, tile applies/frame).
- `CONCURRENCY`: bounded in-flight slots (async streaming reads, path queries, shape preps).
- `TIME_SLICE`: microsecond CPU/GPU frame budget with EWMA smoothing (`ReportTimeUs` or parallel `AccumulateTimeUs`).

### D3: Hierarchical Soft Borrow & Two-Stage Priority-Ordered Pressure Reclaim
When a child `CAPACITY` pool has `canBorrowSlack = true` and its parent pool has a finite `hardCap`, `TryReserve` may exceed the child's `hardCap` up to the parent's available headroom, recording `borrowedSlack`. When sibling pools claim their guaranteed share or hardware `availableBytes` shrinks:
1. `BudgetRegistry::ComputeReclaimTarget(poolId)` computes `parentNeed = max(parentCommitted - parentSoft, parentCommitted + siblingShortfall - parentHard)` and sorts active sibling pools in ascending `reclaimPriority` order (lower reclaims first, e.g. `textures` `10` before `geometry` `20`):
   - **Stage 1 (Borrowed Slack)**: greedily reclaims `borrowedSlack` in priority order so higher-priority pools (e.g., `geometry` Mesh LOD) are not forced to degrade while lower-priority pools (e.g., `textures`) still hold returnable slack.
   - **Stage 2 (Severe Hardware Shrink / Emergency Excess)**: if `remainingNeed > 0` and the parent is in `HIGH` or `CRITICAL` pressure (e.g., sudden VRAM shrink from background GPU workload when slack is already exhausted), distributes the remaining excess across children above their `guaranteedMin` in ascending `reclaimPriority` order.
2. `ComputeReclaimTarget` returns `{reclaimBytes, BudgetReclaimAction}` (`NONE`, `TRIM_SLACK`, `STEP_DOWN_QUALITY`, `EVICT_UNNEEDED`, `EMERGENCY_SHED`).
3. `BudgetCoordinator` publishes domain-agnostic `BudgetPressureState` (`vramPressure`, `ramPressure`, `cpuPressure`, `gpuPressure`, `thermalPressure`, `overallPressure`, `vramReclaimAction`, `forcedMinDetailTier`, `vramScale`, `ramScale`, `computeScale`). Each subsystem interprets these signals locally (e.g., Aurora translates `vramPressure` + `ComputeReclaimTarget` into `textureMipBias` / `meshLodBias` / GI scale; Particle translates `computeScale` into spawn rate; Animation passes `computeScale` and `forcedMinDetailTier` into `PlanDetailAssignments`).

### D4: Reusable Significance, Hysteresis, Eviction, and Generic Detail-Throttling Planners
- **`ComputeSignificance`**: combines `SignificanceClass` (`CRITICAL`, `HERO`, `GAMEPLAY`, `AMBIENT`, `BACKGROUND`) with `screenCoverage`, `distance`, `visible`, and `userWeight` into a deterministic `[0, 1]` score with non-overlapping priority bands so `CRITICAL`/`HERO` assets and VFX are never starved by ambient clutter.
- **`HysteresisController<LevelT>`**: templated value state machine enforcing immediate upgrades, `downgradeFrames` delay, `unloadFrames` delay, and `minResidentFrames` age protection.
- **`PlanEvictions`**: pure deterministic victim selector respecting `pinned`, `alwaysResident`, and `minResidentFrames`, prioritizing `unneeded` over `overQuality`, then lowest priority, oldest `lastUsedFrame`, and largest `reclaimBytes`.
- **`PlanDetailAssignments`** (domain-agnostic CPU detail & URO planner):
  - Ranks instances by `significance` (never actor insertion order).
  - Assigns each instance a `DetailTier` (`FULL`, `REDUCED`, `MINIMAL`, `FROZEN`), staggered `tickInterval` (`1`, `2`, `4`, `0`) with phase `stableKey % tickInterval`, generic `detailLod` (`0`..`3`), and an `enabledFeatureMask` resolved from a **caller-supplied `DetailFeatureProfile`** (`defaultMasks` and `highPriorityMasks` indexed by `DetailTier`).
  - **Domain usage examples** (owned by their respective subsystems, not `Core`):
    - *Animation* defines its own bitmask (`PRIMARY | SECONDARY_LAYERS | ADDITIVE_BLENDS | CONSTRAINTS_IK | MOTION_MATCHING | SECONDARY_PHYSICS | FINE_DETAIL`), configures `highPriorityMasks` so `CRITICAL`/`HERO` retain `MOTION_MATCHING` in `REDUCED` while `GAMEPLAY`/`AMBIENT` shed it, and maps `detailLod` onto `AnimationBoneMask` and `enabledFeatureMask` onto `AnimationPlan` / `AnimFrameState::opEnabled`.
    - *Particle* defines its own module mask (`CORE_SIM | TRAILS | COLLISIONS | LIGHTS | SUB_EMITTERS`) and maps `detailLod` onto emitter LOD levels.
  - **Editor Preview Exemption**: instances with `exemptFromThrottling = true` (e.g., Sandbox preview viewports) always stay `FULL` / `tickInterval = 1` / `detailLod = 0` without consuming scene CPU/count budgets; VRAM/RAM allocations using `BudgetReservePolicy::EXEMPT` are never blocked while still truthfully accounting real hardware memory.

### D5: Single-Owner Reflection and Symmetric CVar Ownership
- `BudgetProfile::Reflect(SerializationContext *)` is called once from `CoreReflection(SerializationContext *)` (no static-bool or `once_flag` guards).
- `BudgetCoordinator` owns its 5 root `CVar<T>` instances as members created in `Init()` and destroyed outside `mutex_` in `Shutdown()` (never file-scope globals in a static library), preventing duplicate registration across DLLs and lock-order inversion with `CommandRegistry`.

### D6: Asymmetric Hysteresis in Pressure Feedback Loop
To prevent oscillation (e.g., dropping mip bias for 1 frame, pressure drops, restoring immediately, spiking again):
- `BudgetCoordinator` steps pressure **up** quickly (`pressureEscalateFrames`, default `3` frames; immediate on `CRITICAL`),
- and steps pressure **down** slowly (`pressureRecoverFrames`, default `45` frames, one level at a time).

### D7: Process-level Multi-Threaded Safety & Concurrency
- `BudgetRegistry` stores pools in `std::deque<PoolState>` so element addresses remain stable across dynamic registrations.
- `accumulatedUs`, `evictions`, and `deferrals` are `std::atomic<uint64_t>`, allowing `AccumulateTimeUs`, `RecordEviction`, and `RecordDeferral` to execute concurrently under `std::shared_lock` + `fetch_add` without write-lock serialization across worker jobs.
- `BudgetPressureState` is bit-packed into a **single 64-bit `std::atomic<uint64_t>`** (47 bits: 6×2-bit pressure levels, 3-bit reclaim action, 2-bit `forcedMinDetailTier`, 3×10-bit quantized `[0.0, 1.0]` scales), giving truly wait-free, lock-free, zero-spin, TSan-clean `GetPressureState()` / `SetPressureState()` reads and writes.
- `BudgetReservation` carries a monotonic `epoch` so stale worker tokens spanning a reset/shutdown become safe no-ops on `Commit`/`Cancel`.
- `UnregisterPool` marks slots inactive (tombstone) rather than shifting indices, preserving all existing `BudgetPoolId` handles while detaching children, releasing residual `used`/`reserved` from ancestors, and rebalancing remaining siblings.

## Risks / Trade-offs

- [Dynamic registration order of domain pools] -> `RebalanceChildren` runs automatically on every child `RegisterPool`, `UnregisterPool`, and parent `SetLimits`, and `BudgetCoordinator::SetPoolOverride` caches overrides by pool name so startup order between `BudgetCoordinator::Init` and domain modules does not matter.
- [Mutex contention on `BudgetRegistry` hot paths] -> Per-frame subsystems read wait-free `GetPressureState()` and `BudgetSnapshot` once per frame, accumulate parallel worker timings via `shared_lock` + atomic `AccumulateTimeUs`, and batch-report capacity changes rather than locking per particle or per bone.
- [Soft Borrow oscillation between sibling VRAM pools] -> Protect sibling `guaranteedMin`, smooth pressure with EWMA, and use asymmetric hysteresis (`3` frames escalate / `45` frames recover).
- [Over-aggressive detail shedding on gameplay characters] -> `CRITICAL` and `HERO` classes are bounded by `DetailInstanceInput::maxAllowedDegradation` and `DetailFeatureProfile::highPriorityMasks`.

## Migration Plan

1. Land `add-engine-budget-core` (`Core` + `Framework` + tests) on `feat/engine-budget-core` with zero regressions to existing modules.
2. Restore the cleanly merged Texture Streaming change onto the budget core, fix the 8 reviewed bugs, and register Aurora's domain pools (`gpu.vram.textures`, `gpu.vram.geometry`, `gpu.vram.lighting`, `gpu.vram.transient`) under `BudgetCoordinator::GetVramRootPool()`.
3. Migrate `ParticleSystem` (register `gpu.vram.particles`, `cpu.frame_us.particle`, `count.particles.active`, plus significance + module shedding) and `AnimationWorldHost` + `AnimationPlan` (register `cpu.frame_us.animation` + staggered URO + `opEnabled` node shedding + `AnimationBoneMask`).
4. Adopt in Audio, Navigation, Terrain, Vegetation, Physics, and add a unified Sandbox Budget & Pressure panel.
