## 1. Core Budget Substrate (`engine/core/budget`)

- [x] 1.1 Add `engine/core/include/core/budget/BudgetTypes.h` with `BudgetKind`, `BudgetPressureLevel`, `BudgetReclaimAction`, `BudgetLimits`, `BudgetSnapshot`, `BudgetReservation`, `ScopedBudgetReservation`, `BudgetQualityDirective`, and `BudgetNames` (all enums with exclusive `END` bounds).
- [x] 1.2 Implement `BudgetRegistry` (`Singleton<BudgetRegistry>`) in `engine/core/include/core/budget/BudgetRegistry.h` and `engine/core/src/budget/BudgetRegistry.cpp`: hierarchical pools, two-phase `TryReserve`/`Commit`/`Cancel`/`Release`, Soft Borrow & `ComputeReclaimTarget`, `PerFrameRate` + `BeginFrame`, `Concurrency`, `TimeSlice` EWMA pressure, and thread-safe snapshots.
- [x] 1.3 Implement reusable policy primitives in `engine/core/include/core/budget/BudgetPolicy.h` and `engine/core/src/budget/BudgetPolicy.cpp`: `ComputeSignificance`, `HysteresisController<T>`, `PlanEvictions`, and `PlanDetailAssignments` (staggered URO intervals + feature/node-shedding masks).

## 2. Framework Budget Coordination (`engine/framework/budget`)

- [x] 2.1 Add `BudgetProfile` and platform presets (`DESKTOP_HIGH`, `DESKTOP_MEDIUM`, `MOBILE_HIGH`, `MOBILE_LOW`) in `engine/framework/include/framework/budget/BudgetProfile.h` and `engine/framework/src/budget/BudgetProfile.cpp`; register reflection once in `CoreReflection.cpp` with `CommonPropertyKey` metadata.
- [x] 2.2 Implement `BudgetCoordinator` (`Singleton<BudgetCoordinator>`) in `engine/framework/include/framework/budget/BudgetCoordinator.h` and `engine/framework/src/budget/BudgetCoordinator.cpp`: symmetric `Init`/`Shutdown`, standard pool hierarchy setup, single-owner `budget.*` CVar management, hardware VRAM/RAM partitioning, and asymmetric-hysteresis pressure loop (VRAM + FrameTime + `AdaptivePerfManager::IThermal`) publishing `BudgetQualityDirective`.

## 3. Unit Tests and Verification

- [x] 3.1 Add `engine/core/test/BudgetTest.cpp` covering two-phase reservation, soft borrow & reclaim, rate/concurrency/time-slice pools, significance class hierarchy, hysteresis with `minResidentFrames`, eviction ordering, and staggered detail/node-shedding assignment.
- [x] 3.2 Add `engine/framework/test/BudgetCoordinatorTest.cpp` covering `BudgetProfile` reflection & JSON round-trip, presets, symmetric `Init`/`Shutdown` CVar lifecycle, discrete/UMA/fallback VRAM partitioning, and multi-signal VRAM/CPU/thermal pressure escalation and hysteresis recovery.
- [x] 3.3 Reconfigure CMake (`CMakeSourceOwnership` check), build `CoreTest` and `FrameworkTest`, and verify all tests pass.
