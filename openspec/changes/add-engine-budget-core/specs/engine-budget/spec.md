## ADDED Requirements

### Requirement: Process-wide hierarchical budget registry lives in Core and stays domain-agnostic

The engine SHALL provide a cross-DLL `BudgetRegistry` (`Singleton<BudgetRegistry>` stored in `Environment`) under `engine/core/budget` with zero dependency on Framework, Aurora, or plugins. `Core` SHALL define only the 7 physical/platform root pool names in `BudgetRootNames` (`GPU_VRAM`, `CPU_RAM`, `CPU_FRAME_US`, `IO_READ_BYTES_PER_FRAME`, `IO_CONCURRENT_READS`, `GPU_UPLOAD_BYTES`, `GPU_UPLOAD_CREATES`); concrete domain child pool names SHALL be defined and registered by each owning subsystem. `BudgetRegistry` SHALL support hierarchical pools across four orthogonal `BudgetKind` dimensions: `CAPACITY`, `PER_FRAME_RATE`, `CONCURRENCY`, and `TIME_SLICE` (with exclusive `END` enumerator), symmetric `RegisterPool`/`UnregisterPool`, and automatic weight-based child cap derivation (`BudgetLimits::deriveCapFromParent` + `RebalanceChildren`).

#### Scenario: Dynamic domain pool registration, auto-rebalance, and symmetric unregistration
- **WHEN** two domain child pools register under `gpu.vram` with `deriveCapFromParent = true` and weights `0.50` and `0.25`, and the parent root `hardCap` updates
- **THEN** `BudgetRegistry` automatically derives their `hardCap` and `softCap` proportionally to their weights while honoring `guaranteedMin` floors
- **AND** when one child calls `UnregisterPool`, its residual `used`/`reserved` accounting is released from ancestors, `FindPool` no longer resolves it, existing sibling `BudgetPoolId` handles remain valid, and remaining `deriveCapFromParent` siblings rebalance automatically

#### Scenario: Mismatched pool kind is rejected explicitly
- **WHEN** a caller attempts to re-register an existing pool name with a different `BudgetKind`
- **THEN** registration fails explicitly by returning `INVALID_BUDGET_POOL` without throwing exceptions or corrupting the existing pool

### Requirement: Capacity pools enforce two-phase reservations without overshoot

`CAPACITY` pools SHALL track both `used` (committed resident usage) and `reserved` (in-flight asynchronous usage) separately. Admission via `TryReserve` SHALL verify `used + reserved + amount` against the effective ceiling before issuing a `BudgetReservation`. `Commit` SHALL atomically transfer `reserved` into `used` (adjusting for actual committed size), `Cancel` SHALL release `reserved`, and `Release` SHALL release `used`.

#### Scenario: In-flight reservations prevent cross-frame overshoot
- **WHEN** a pool with `hardCap = 100` already has `used = 60` and an in-flight `reserved = 30`
- **THEN** a new `TryReserve(20)` fails and increments `deferrals`, preventing over-commitment while async work is pending

#### Scenario: Scoped reservation cancels automatically on early exit
- **WHEN** a `ScopedBudgetReservation` goes out of scope without calling `Commit()`
- **THEN** its reserved amount is automatically returned to the pool

### Requirement: Hierarchical pools support Soft Borrow and two-stage priority-ordered Pressure Reclaim

When a child `CAPACITY` pool has `canBorrowSlack = true` and its parent pool has a finite `hardCap`, `TryReserve` MAY exceed the child's `hardCap` up to the parent's available headroom and record `borrowedSlack`. When sibling pools consume parent headroom or overall parent pressure rises, `ComputeReclaimTarget` SHALL operate in two priority-ordered stages (ascending `reclaimPriority`, lower reclaims first) and report exact `reclaimBytes` plus a staged `BudgetReclaimAction` (`NONE`, `TRIM_SLACK`, `STEP_DOWN_QUALITY`, `EVICT_UNNEEDED`, `EMERGENCY_SHED`):
- **Stage 1**: greedily reclaim `borrowedSlack` across borrowing siblings in ascending `reclaimPriority` order.
- **Stage 2**: if remaining parent excess persists while parent is in `HIGH` or `CRITICAL` pressure (e.g., sudden hardware VRAM shrink when slack is exhausted), distribute the remaining excess across siblings above their `guaranteedMin` in ascending `reclaimPriority` order.

#### Scenario: Lower reclaimPriority bucket yields borrowed slack before higher reclaimPriority bucket
- **WHEN** `gpu.vram` has `hardCap = 1000` (`softCap = 800`), a texture bucket (`reclaimPriority = 10`) borrows `200` slack and a geometry bucket (`reclaimPriority = 20`) borrows `100` slack, and parent committed usage exceeds `softCap` by `100`
- **THEN** `ComputeReclaimTarget(textures)` reports `100` bytes to reclaim and `ComputeReclaimTarget(geometry)` reports `0`
- **AND** when parent excess reaches `250`, `textures` reclaims all `200` slack and `geometry` reclaims the remaining `50`

#### Scenario: Sudden parent shrink triggers Stage 2 reclaim above guaranteedMin in priority order
- **WHEN** parent `gpu.vram` shrinks suddenly into `CRITICAL` pressure while sibling pools hold zero `borrowedSlack`
- **THEN** `ComputeReclaimTarget` distributes the parent excess above each sibling's `guaranteedMin` in ascending `reclaimPriority` order and reports `EMERGENCY_SHED`

### Requirement: Process-level preview exemption, wait-free pressure state, and multi-threaded safety

`BudgetRegistry` SHALL remain process-wide, support `BudgetReservePolicy::EXEMPT` (admitting preview viewport allocations regardless of cap while still accounting real memory usage), and support `DetailInstanceInput::exemptFromThrottling` (keeping preview instances at `FULL` / `detailLod = 0` without consuming main-scene budgets). `SetPressureState()` / `GetPressureState()` SHALL pack `BudgetPressureState` into a single 64-bit atomic for wait-free, lock-free worker reads. `BudgetReservation` SHALL guard against stale epoch commits/cancels, `TIME_SLICE` pools SHALL support concurrent `AccumulateTimeUs` under shared lock via atomic counters, and `BudgetCoordinator` SHALL be safe under concurrent calls from main, render, console, and worker threads.

#### Scenario: Concurrent worker reservations, shared-lock time accumulation, and wait-free pressure reads remain consistent
- **WHEN** multiple worker threads concurrently execute `TryReserve`/`Commit`/`Cancel`/`Release`, `AccumulateTimeUs`, and `GetPressureState()` while `BudgetCoordinator::UpdateFrame` and `UpdateHardwareMemory` run concurrently
- **THEN** final pool accounting has zero leaks or negative/torn values and every `BudgetPressureState` read observes a coherent atomic snapshot

### Requirement: Per-frame rate, concurrency, and time-slice pools operate deterministically

`PER_FRAME_RATE` pools SHALL admit work via `TryConsume` up to `hardCap` and reset per-frame usage on `BeginFrame()`. `CONCURRENCY` pools SHALL bound active slots via `TryAcquire`/`Release`. `TIME_SLICE` pools SHALL accept frame timings via `ReportTimeUs` or parallel `AccumulateTimeUs`, update EWMA smoothed pressure, and classify `BudgetPressureLevel` (`NOMINAL`, `ELEVATED`, `HIGH`, `CRITICAL`).

#### Scenario: Per-frame rate limit resets cleanly across frames
- **WHEN** a `PER_FRAME_RATE` pool reaches its frame cap and rejects additional requests (recording `deferrals`)
- **THEN** calling `BeginFrame()` resets `used` to zero while preserving `peak` and cumulative `deferrals`

### Requirement: Reusable significance, hysteresis, eviction, and domain-agnostic detail-throttling primitives

`engine/core/budget` SHALL provide reusable, framework-free, domain-agnostic policy helpers:
- `ComputeSignificance` mapping `SignificanceClass` (`CRITICAL`, `HERO`, `GAMEPLAY`, `AMBIENT`, `BACKGROUND`) and visibility/coverage/distance into deterministic `[0, 1]` scores with preserved class hierarchy.
- `HysteresisController<LevelT>` upgrading immediately, delaying downgrades by `downgradeFrames`, delaying unloads by `unloadFrames`, and enforcing `minResidentFrames`.
- `PlanEvictions` selecting deterministic eviction victims respecting `pinned`, `alwaysResident`, and `minResidentFrames` in order of `unneeded > overQuality`, lowest priority, oldest `lastUsedFrame`, and largest `reclaimBytes`.
- `PlanDetailAssignments` assigning per-instance staggered `tickInterval` (`1`/`2`/`4`/`0`), `tickPhase`, `DetailTier` (`FULL`/`REDUCED`/`MINIMAL`/`FROZEN`), generic `detailLod` (`0`/`1`/`2`/`3`), pose-interpolation hint, and `enabledFeatureMask` resolved via a caller-supplied `DetailFeatureProfile` (`defaultMasks` and `highPriorityMasks`) under a CPU time budget, full-rate count cap, `forcedMinTier`, and `throttleScale`.

#### Scenario: Significance preserves class hierarchy over ambient proximity
- **WHEN** a `HERO` instance and a closer `AMBIENT` instance are scored
- **THEN** the `HERO` instance receives a strictly higher significance score than the `AMBIENT` instance

#### Scenario: Detail planner staggers updates and applies caller-defined feature profiles under CPU pressure
- **WHEN** visible `GAMEPLAY`/`AMBIENT` instances exceed the CPU time budget and full-rate count cap with a caller-supplied `DetailFeatureProfile`
- **THEN** highest-significance instances receive `DetailTier::FULL` (`tickInterval = 1`, `detailLod = 0`), lower-significance visible instances step down to `REDUCED` (`tickInterval = 2`, `detailLod = 1`) and `MINIMAL` (`tickInterval = 4`, `detailLod = 2`) with staggered phases and the profile's tier/priority feature masks, offscreen instances receive `FROZEN` (`tickInterval = 0`, `detailLod = 3`), and `exemptFromThrottling` preview instances remain `FULL` without consuming scene budget

#### Scenario: Eviction planner protects pinned, always-resident, and young items
- **WHEN** `PlanEvictions` is invoked with pinned, always-resident, below-`minResidentFrames`, and eligible LRU candidates
- **THEN** only eligible candidates are selected, preferring `unneeded` over `overQuality`, and stopping once `neededBytes` is met

### Requirement: Framework BudgetCoordinator orchestrates physical roots, CVars, overrides, and pressure state

`engine/framework/budget` SHALL provide:
- A reflected platform root `BudgetProfile` (physical VRAM/RAM/frame-time/IO/upload roots and hysteresis parameters only) registered once in `CoreReflection` with `CommonPropertyKey` UI metadata and deterministic platform presets (`DESKTOP_HIGH`, `DESKTOP_MEDIUM`, `MOBILE_HIGH`, `MOBILE_LOW`).
- `BudgetCoordinator` (`Singleton<BudgetCoordinator>`) with symmetric `Init`/`Shutdown` that registers only the 7 physical root pools and 5 single-owner root `budget.*` CVars without static-library global CVar duplication.
- Extensible name-keyed `SetPoolOverride(poolName, limits)` / `ClearPoolOverride(poolName)` that applies limit overrides to dynamically registered domain pools whether registered before or after the override call.
- Dynamic `gpu.vram` root scaling from `HardwareMemorySnapshot` (supporting discrete, UMA, and invalid-query fallback) that automatically rebalances registered `deriveCapFromParent` domain child pools.
- An asymmetric-hysteresis pressure loop consuming VRAM, RAM, CPU/GPU frame time (`FramePerfSnapshot`), and `AdaptivePerfManager::IThermal` to publish domain-agnostic `BudgetPressureState` (`vramPressure`, `ramPressure`, `cpuPressure`, `gpuPressure`, `thermalPressure`, `overallPressure`, `vramReclaimAction`, `forcedMinDetailTier`, `vramScale`, `ramScale`, `computeScale`).

#### Scenario: Hardware VRAM snapshot scales root pool and automatically rebalances registered domain children
- **WHEN** domain child pools register under `BudgetCoordinator::GetVramRootPool()` with `deriveCapFromParent = true` and `UpdateHardwareMemory` receives invalid fallback, discrete, and UMA snapshots
- **THEN** root `gpu.vram` scales with fallback / discrete / UMA fractions and registered domain child pools automatically rebalance proportionally without `BudgetCoordinator` knowing their concrete types

#### Scenario: Sustained VRAM, CPU, or thermal pressure escalates BudgetPressureState and recovers with hysteresis
- **WHEN** sustained `HIGH`/`CRITICAL` VRAM or thermal pressure persists beyond `pressureEscalateFrames`
- **THEN** `BudgetCoordinator` publishes escalated `vramPressure` / `thermalPressure`, reduced `vramScale` / `computeScale`, raised `forcedMinDetailTier`, and an explicit `vramReclaimAction`
- **AND** when pressure returns to `NOMINAL`, `BudgetPressureState` recovers step-by-step only after `pressureRecoverFrames`

#### Scenario: Root CVars and dynamic pool overrides apply cleanly and clean up symmetrically on Shutdown
- **WHEN** a root `budget.*` CVar is modified or `SetPoolOverride` targets a dynamically registered domain pool
- **THEN** the corresponding root or domain pool limit updates cleanly on the next frame or immediately if already registered, and `Shutdown()` cleanly unregisters coordinator-owned CVars without leaving stale pointers
