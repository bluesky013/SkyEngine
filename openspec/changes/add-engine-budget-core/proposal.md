## Why

SkyEngine currently enforces resource and runtime limits independently in each subsystem: five different modules hardcode `256 MiB` caps, Texture Streaming unilaterally claims 50% of discrete VRAM without accounting for transient render targets, geometry, or particles, `ParticleSystem` trims excess particles in actor-insertion order instead of significance order, `AnimationWorldHost` evaluates every skeletal character at full rate and full graph depth every frame, `AudioSystem` has unbounded voices, and `AdaptivePerfManager` thermal signals are unwired. Without a shared budget substrate, subsystems compete blindly for VRAM, RAM, CPU frame time, and IO bandwidth, and cannot coordinate graceful degradation under hardware or thermal pressure.

## What Changes

- Add a framework-free core budget foundation under `engine/core/budget`:
  - Cross-DLL `BudgetRegistry` (`Singleton<BudgetRegistry>` in `Environment`) managing a hierarchical multi-dimensional budget tree (`Capacity`, `PerFrameRate`, `Concurrency`, `TimeSlice`).
  - Two-phase `BudgetReservation` (`TryReserve` → `Commit` / `Cancel` → `Release`) so in-flight async IO and GPU uploads cannot cause cross-frame budget overshoot.
  - Parent-child **Soft Borrow & Pressure Reclaim** semantics so pools like `gpu.vram.textures` can borrow idle parent VRAM headroom and smoothly return it (via mip downgrade, mesh LOD bias, or eviction) when sibling pools or overall VRAM enter pressure.
  - Reusable domain-agnostic policy primitives: `ComputeSignificance`, `HysteresisController<T>`, `PlanEvictions`, and `PlanDetailAssignments` (staggered update-rate throttling + detail/node-shedding masks for Animation, Particle, and similar CPU-bound systems).
- Add a framework budget orchestration layer under `engine/framework/budget`:
  - Reflected `BudgetProfile` (with platform presets `DESKTOP_HIGH` / `DESKTOP_MEDIUM` / `MOBILE_HIGH` / `MOBILE_LOW`) registered once in `CoreReflection` with `CommonPropertyKey` UI metadata.
  - `BudgetCoordinator` (`Singleton<BudgetCoordinator>`) with symmetric `Init`/`Shutdown`, single-owner `budget.*` CVar registration, dynamic VRAM/RAM/CPU/IO pool partitioning from hardware memory snapshots, and a smoothed pressure feedback loop integrating VRAM, CPU/GPU frame time, and `AdaptivePerfManager::IThermal` into a unified `BudgetQualityDirective` (`textureMipBias`, `meshLodBias`, `particleRateScale`, `animFullRateRatio`, `animMaxDetailLevel`, `shadowQualityScale`, `giUpdateScale`, `vramReclaimAction`).
- Add unit tests in `CoreTest` and `FrameworkTest` covering two-phase reservations, soft borrow and reclaim, significance ranking, hysteresis, eviction planning, staggered update-rate and node-shedding assignment, reflection round-trip, CVar ownership, and multi-signal pressure degradation.

## Capabilities

### New Capabilities

- `engine-budget`: Engine-wide hierarchical resource/time/IO/count budget registry, two-phase reservation, soft-borrow pressure reclaim, reusable significance/hysteresis/eviction/detail-throttling primitives, reflected project budget profiles, and hardware/thermal/frame-time pressure coordination.

## Impact

- `engine/core`: New public headers under `engine/core/include/core/budget/` and sources under `engine/core/src/budget/` (zero dependency on Framework/Aurora/plugins).
- `engine/framework`: New public headers under `engine/framework/include/framework/budget/`, sources under `engine/framework/src/budget/`, and single-owner reflection registration in `CoreReflection.cpp`.
- Tests: New suites `engine/core/test/BudgetTest.cpp` (`CoreTest`) and `engine/framework/test/BudgetCoordinatorTest.cpp` (`FrameworkTest`).
- Downstream adoption (separate follow-up changes): Texture Streaming / Aurora VRAM & IO adoption, Particle significance & rate/count budgeting, Animation URO throttling & `AnimationPlan` node-shedding, Audio/Navigation/Terrain/Vegetation/Physics adoption, and unified Sandbox Budget UI panel.

## Non-goals

- Rewriting subsystem-specific selection physics (e.g., UV texel-density math stays in Aurora; bone pose blending stays in Animation; emitter math stays in Particle).
- Migrating existing Texture Streaming, Animation, Particle, or World Streaming callers in this foundational change (those adopt the foundation in dedicated follow-up changes so each diff stays focused and reviewable).
- Adding a Sandbox UI panel in this change (follows once consumers report live telemetry into `BudgetRegistry`).
