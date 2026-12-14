## ADDED Requirements

### Requirement: Process-wide hierarchical budget registry lives in Core

The engine SHALL provide a cross-DLL `BudgetRegistry` (`Singleton<BudgetRegistry>` stored in `Environment`) under `engine/core/budget` with zero dependency on Framework, Aurora, or plugins. It SHALL support hierarchical pools across four orthogonal `BudgetKind` dimensions: `CAPACITY`, `PER_FRAME_RATE`, `CONCURRENCY`, and `TIME_SLICE` (with exclusive `END` enumerator).

#### Scenario: Cross-subsystem pool registration and snapshot query
- **WHEN** a pool is registered under a parent pool with `BudgetLimits`
- **THEN** any module or plugin querying `BudgetRegistry::Get()->GetSnapshot(id)` observes the same pool state, parent linkage, limits, and telemetry counters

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

### Requirement: Hierarchical pools support Soft Borrow and priority-ordered Pressure Reclaim

When a child `CAPACITY` pool has `canBorrowSlack = true` and its parent pool has a finite `hardCap`, `TryReserve` MAY exceed the child's `hardCap` up to the parent's available headroom and record `borrowedSlack`. When sibling pools consume parent headroom or overall parent pressure rises, `ComputeReclaimTarget` SHALL greedily allocate the required reclaim bytes across borrowing buckets in ascending `reclaimPriority` order (e.g., `gpu.vram.textures` before `gpu.vram.geometry`) and report a staged `BudgetReclaimAction` (`NONE`, `TRIM_SLACK`, `STEP_DOWN_QUALITY`, `EVICT_UNNEEDED`, `EMERGENCY_SHED`).

#### Scenario: Texture bucket reclaims borrowed VRAM before geometry bucket
- **WHEN** `gpu.vram` has `hardCap = 1000` (`softCap = 850`), `gpu.vram.textures` (`reclaimPriority = 10`) borrows `200` slack and `gpu.vram.geometry` (`reclaimPriority = 20`) borrows `100` slack, and parent committed usage exceeds `softCap` by `150`
- **THEN** `ComputeReclaimTarget(textures)` reports `150` bytes to reclaim and `ComputeReclaimTarget(geometry)` reports `0`
- **AND** when parent excess reaches `250`, `textures` reclaims all `200` slack and `geometry` reclaims the remaining `50`

### Requirement: Process-level preview exemption and multi-threaded safety

`BudgetRegistry` SHALL remain process-wide, support `BudgetReservePolicy::EXEMPT` (admitting preview viewport allocations regardless of cap while still accounting real memory usage), and support `DetailInstanceInput::exemptFromThrottling` (keeping preview instances at `FULL` / `boneLodLevel = 0` without consuming main-scene budgets). `GetDirective()` SHALL be lock-free for worker threads, `BudgetReservation` SHALL guard against stale epoch commits/cancels, `TIME_SLICE` pools SHALL support parallel `AccumulateTimeUs`, and `BudgetCoordinator` SHALL be safe under concurrent calls from main, render, console, and worker threads.

#### Scenario: Concurrent worker reservations, time accumulation, and lock-free directive reads remain consistent
- **WHEN** multiple worker threads concurrently execute `TryReserve`/`Commit`/`Cancel`/`Release`, `AccumulateTimeUs`, and `GetDirective()` while `BudgetCoordinator::UpdateFrame` and `UpdateHardwareMemory` run concurrently
- **THEN** final pool accounting has zero leaks or negative/torn values and all directive snapshots remain consistent

### Requirement: Per-frame rate, concurrency, and time-slice pools operate deterministically

`PER_FRAME_RATE` pools SHALL admit work via `TryConsume` up to `hardCap` and reset per-frame usage on `BeginFrame()`. `CONCURRENCY` pools SHALL bound active slots via `TryAcquire`/`Release`. `TIME_SLICE` pools SHALL accept frame timings via `ReportTimeUs`, update EWMA smoothed pressure, and classify `BudgetPressureLevel` (`NOMINAL`, `ELEVATED`, `HIGH`, `CRITICAL`).

#### Scenario: Per-frame rate limit resets cleanly across frames
- **WHEN** a `PER_FRAME_RATE` pool reaches its frame cap and rejects additional requests (recording `deferrals`)
- **THEN** calling `BeginFrame()` resets `used` to zero while preserving `peak` and cumulative `deferrals`

### Requirement: Reusable significance, hysteresis, eviction, and detail-throttling primitives

`engine/core/budget` SHALL provide reusable, framework-free policy helpers:
- `ComputeSignificance` mapping `SignificanceClass` (`CRITICAL`, `HERO`, `GAMEPLAY`, `AMBIENT`, `BACKGROUND`) and visibility/coverage/distance into deterministic `[0, 1]` scores with preserved class hierarchy.
- `HysteresisController<LevelT>` upgrading immediately, delaying downgrades by `downgradeFrames`, delaying unloads by `unloadFrames`, and enforcing `minResidentFrames`.
- `PlanEvictions` selecting deterministic eviction victims respecting `pinned`, `alwaysResident`, and `minResidentFrames` in order of `unneeded > overQuality`, lowest priority, oldest `lastUsedFrame`, and largest `reclaimBytes`.
- `PlanDetailAssignments` assigning per-instance staggered `tickInterval` (`1`/`2`/`4`/`0`), `tickPhase`, `DetailTier` (`FULL`/`REDUCED`/`MINIMAL`/`FROZEN`), `boneLodLevel` (`0`/`1`/`2`/`3`), pose-interpolation hint, and `enabledFeatureMask` (including `MOTION_MATCHING`, `CONSTRAINTS_IK`, `SECONDARY_PHYSICS`, `FINE_DETAIL` node/module shedding) under a CPU time budget, full-rate count cap, and global `throttleScale`.

#### Scenario: Significance preserves class hierarchy over ambient proximity
- **WHEN** a `HERO` instance and a closer `AMBIENT` instance are scored
- **THEN** the `HERO` instance receives a strictly higher significance score than the `AMBIENT` instance

#### Scenario: Detail planner staggers throttled updates and sheds optional nodes under CPU pressure
- **WHEN** 10 `GAMEPLAY`/`AMBIENT` instances exceed the animation CPU time budget and full-rate count cap
- **THEN** highest-significance instances receive `DetailTier::FULL` at `tickInterval = 1` with all feature bits enabled, lower-significance visible instances step down to `REDUCED` (`tickInterval = 2`, shedding secondary physics/facial bits) and `MINIMAL` (`tickInterval = 4`, primary locomotion only) with staggered phases, and invisible distant instances receive `FROZEN` (`tickInterval = 0`)

#### Scenario: Eviction planner protects pinned, always-resident, and young items
- **WHEN** `PlanEvictions` is invoked with pinned, always-resident, below-`minResidentFrames`, and eligible LRU candidates
- **THEN** only eligible candidates are selected, preferring `unneeded` over `overQuality`, and stopping once `neededBytes` is met

### Requirement: Framework BudgetCoordinator orchestrates profiles, CVars, and pressure directives

`engine/framework/budget` SHALL provide:
- A reflected `BudgetProfile` registered once in `CoreReflection` with `CommonPropertyKey` UI metadata and deterministic platform presets (`DESKTOP_HIGH`, `DESKTOP_MEDIUM`, `MOBILE_HIGH`, `MOBILE_LOW`).
- `BudgetCoordinator` (`Singleton<BudgetCoordinator>`) with symmetric `Init`/`Shutdown` that registers the standard engine pool hierarchy and single-owner `budget.*` CVars without static-library global CVar duplication.
- Dynamic VRAM pool partitioning from `HardwareMemorySnapshot` (supporting discrete, UMA, and invalid-query fallback) and an asymmetric-hysteresis pressure loop consuming VRAM, CPU/GPU frame time, and thermal status to publish `BudgetQualityDirective` (`textureMipBias`, `meshLodBias`, `particleRateScale`, `animFullRateRatio`, `animMaxDetailLevel`, `shadowQualityScale`, `giUpdateScale`, `vramReclaimAction`).

#### Scenario: Hardware VRAM snapshot partitions pools and reacts to UMA vs discrete
- **WHEN** `BudgetCoordinator::UpdateHardwareMemory` receives a valid discrete memory snapshot vs a valid UMA snapshot
- **THEN** root `gpu.vram` and child pools (`textures`, `transient`, `geometry`, `particles`, `lighting`) scale proportionally with the configured discrete/UMA fraction and honor `guaranteedMin` floors

#### Scenario: Sustained VRAM, CPU, or thermal pressure steps down quality directives with hysteresis
- **WHEN** sustained `HIGH`/`CRITICAL` VRAM or thermal pressure persists beyond `pressureEscalateFrames`
- **THEN** `BudgetCoordinator` publishes increased `textureMipBias` and `meshLodBias`, reduced `particleRateScale` and `animFullRateRatio`, stricter `animMaxDetailLevel`, and an explicit `vramReclaimAction`
- **AND** when pressure returns to `NOMINAL`, directives recover gradually only after `pressureRecoverFrames`

#### Scenario: CVar overrides update live budgets and clean up symmetrically on Shutdown
- **WHEN** a `budget.*` CVar is modified at runtime after `BudgetCoordinator::Init`
- **THEN** the corresponding pool limit or directive override updates on the next frame, and `Shutdown()` cleanly unregisters coordinator-owned CVars without leaving stale pointers
