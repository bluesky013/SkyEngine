## Why

SkyEngine currently enforces resource and runtime limits independently in each subsystem: five different modules hardcode `256 MiB` caps, Texture Streaming unilaterally claims 50% of discrete VRAM without accounting for transient render targets, geometry, or particles, `ParticleSystem` trims excess particles in actor-insertion order instead of significance order, `AnimationWorldHost` evaluates every skeletal character at full rate and full graph depth every frame, `AudioSystem` has unbounded voices, and `AdaptivePerfManager` thermal signals are unwired. Without a shared budget substrate, subsystems compete blindly for VRAM, RAM, CPU frame time, and IO bandwidth, and cannot coordinate graceful degradation under hardware or thermal pressure.

## What Changes

- Add a framework-free, domain-agnostic core budget foundation under `engine/core/budget`:
  - Cross-DLL `BudgetRegistry` (`Singleton<BudgetRegistry>` in `Environment`) managing a hierarchical multi-dimensional budget tree (`CAPACITY`, `PER_FRAME_RATE`, `CONCURRENCY`, `TIME_SLICE`) with dynamic child pool registration/unregistration (`RegisterPool` / `UnregisterPool`) and automatic weight-based child cap derivation (`deriveCapFromParent` + `RebalanceChildren`).
  - Only the 7 physical/platform root pool names live in `BudgetRootNames` (`gpu.vram`, `cpu.ram`, `cpu.frame_us`, `io.streaming.read_bytes_per_frame`, `io.streaming.concurrent_reads`, `gpu.upload.bytes_per_frame`, `gpu.upload.creates_per_frame`); domain child pool names, weights, and reclaim priorities are defined and registered by each owning subsystem.
  - Two-phase `BudgetReservation` (`TryReserve` -> `Commit` / `Cancel` -> `Release`) with monotonic `epoch` protection and `BudgetReservePolicy::EXEMPT` (for editor preview viewports) so in-flight async IO and GPU uploads cannot cause cross-frame budget overshoot.
  - Parent-child **Soft Borrow & Two-Stage Priority-Ordered Pressure Reclaim** (`ComputeReclaimTarget`): Stage 1 returns `borrowedSlack` in ascending `reclaimPriority` order (e.g., textures before geometry); Stage 2 handles severe parent `HIGH`/`CRITICAL` excess (such as sudden hardware VRAM shrink) by reclaiming above-`guaranteedMin` allocations in priority order.
  - Wait-free single 64-bit atomic `BudgetPressureState` publication (`SetPressureState` / `GetPressureState`) and `std::deque<PoolState>` + atomic `AccumulateTimeUs` under `std::shared_lock` for parallel worker fan-outs.
  - Reusable domain-agnostic policy primitives: `ComputeSignificance`, `HysteresisController<T>`, `PlanEvictions`, and `PlanDetailAssignments` (staggered update-rate throttling, generic `detailLod`, and caller-defined `DetailFeatureProfile` bitmasks).
- Add a domain-agnostic framework root orchestration layer under `engine/framework/budget`:
  - Reflected `BudgetProfile` covering only physical/platform root limits and pressure hysteresis (with platform presets `DESKTOP_HIGH` / `DESKTOP_MEDIUM` / `MOBILE_HIGH` / `MOBILE_LOW`), registered once in `CoreReflection` with `CommonPropertyKey` UI metadata.
  - `BudgetCoordinator` (`Singleton<BudgetCoordinator>`) with symmetric `Init`/`Shutdown`, registering only the 7 physical root pools and 5 root `budget.*` CVars, supporting name-keyed `SetPoolOverride`/`ClearPoolOverride` for dynamically registered domain pools, dynamically scaling `gpu.vram` from `HardwareMemorySnapshot` (automatically rebalancing registered child pools), and publishing domain-agnostic `BudgetPressureState` from VRAM, RAM, CPU/GPU frame time, and `AdaptivePerfManager::IThermal`.
- Add comprehensive unit tests in `CoreTest` and `FrameworkTest` covering two-phase reservations, auto-rebalance, `UnregisterPool`, two-stage soft-borrow/hard-reclaim, wait-free `BudgetPressureState`, parallel `AccumulateTimeUs`, significance/hysteresis/eviction/detail planning with caller-defined feature profiles, reflection round-trip, root CVar ownership, dynamic pool overrides, and multi-signal pressure degradation.

## Capabilities

### New Capabilities

- `engine-budget`: Domain-agnostic hierarchical resource/time/IO/count budget registry, dynamic domain pool registration and auto-rebalancing, two-phase reservation, two-stage priority-ordered pressure reclaim, wait-free pressure state publication, reusable significance/hysteresis/eviction/detail-throttling primitives, reflected platform root budget profiles, and hardware/thermal/frame-time pressure coordination.

## Impact

- `engine/core`: New public headers under `engine/core/include/core/budget/` and sources under `engine/core/src/budget/` (zero dependency on Framework/Aurora/plugins and zero domain-specific pool names or feature enums).
- `engine/framework`: New public headers under `engine/framework/include/framework/budget/`, sources under `engine/framework/src/budget/`, and single-owner reflection registration in `CoreReflection.cpp`.
- Tests: New suites `engine/core/test/BudgetTest.cpp` (`CoreTest`) and `engine/framework/test/BudgetCoordinatorTest.cpp` (`FrameworkTest`).
- Downstream adoption (separate follow-up changes): Each subsystem defines its own domain pool names, `BudgetLimits` (`weight`, `reclaimPriority`, `canBorrowSlack`, `deriveCapFromParent`), and `DetailFeatureProfile` masks: Texture Streaming / Aurora VRAM & IO adoption, Particle significance & rate/count budgeting, Animation URO throttling & `AnimationPlan` node-shedding, Audio/Navigation/Terrain/Vegetation/Physics adoption, and unified Sandbox Budget UI panel.

## Non-goals

- Embedding domain-specific pool names, domain config fields, or domain quality directives inside `Core` or `Framework`.
- Rewriting subsystem-specific selection physics (e.g., UV texel-density math stays in Aurora; bone pose blending stays in Animation; emitter math stays in Particle).
- Migrating existing Texture Streaming, Animation, Particle, or World Streaming callers in this foundational change (those adopt the foundation in dedicated follow-up changes so each diff stays focused and reviewable).
- Adding a Sandbox UI panel in this change (follows once consumers report live telemetry into `BudgetRegistry`).
