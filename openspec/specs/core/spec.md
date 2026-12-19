# core Specification

## Purpose

Define SkyEngine's foundational Core and Framework primitives: data-oriented ECS storage and deterministic access-dependency planning, header-only graph utilities, frame-scoped bump allocation and `std::pmr` aliases, generic `Curve` evaluation, RFC 9562 UUID v5, checked thread-safe positional I/O and read-only multi-volume `.pkg` containers, `ThreadPool` / `TaskDispatcher` / `Completion` async execution, process-shared reflection and bounded archives, hierarchical `BudgetRegistry` and `BudgetCoordinator`, and decentralized CVars, `CommandShell`, and toolkit-independent console frontends.

## Requirements

### Requirement: Data-Oriented Core ECS, Access Dependency Compilation & Header-Only Graph

`engine/core/ecs` SHALL provide 32-bit `EntityId` (`24-bit index | 8-bit generation`, retiring exhausted generations without wraparound and reserving `INVALID_ENTITY`), move-safe non-throwing `SparseSet<T>` with contiguous dense entity/data storage and swap-remove, and `EntityRegistry` with generation-independent liveness, smallest-pool-driven `View<Ts...>()` intersection, and lazy pools keyed by explicit `SKY_TYPE_TAG` constexpr FNV-1a `TypeId` (compile-time rejecting untagged types and asserting on debug hash collisions). Core SHALL provide render-agnostic `AccessDesc`/`AccessKey`/`SystemDesc` compiling purely into deterministic `DependencyPlan`s (stable topological ordering, conservative pool/resource RAW/WAR/WAW derivation, diagnostic rejection of cycles or invalid phases), frozen-structure `Read`/element-wise chunked `Write` views enforcing completion barriers across all chunks, and header-only `core/std/Graph.h` (`Graph` topological sort consumed by `ModuleManager` with zero Boost dependency).

#### Scenario: Generational EntityRegistry, smallest-pool View, and deterministic DependencyPlan compilation

- **WHEN** entities are created, added to `SparseSet<T>` pools, destroyed, and reused while `View<A, B>()` iterates and systems with overlapping `Read`/`Write` accesses compile in differing registration orders
- **THEN** stale generations fail `Get`/`Contains` without reviving retired indices, `View<A, B>()` scans only the smaller dense pool, identical `SystemDesc` sets emit identical `DependencyPlan`s, and cycles or undeclared frozen-phase writes fail explicitly

### Requirement: Frame-Scoped Bump Allocation, Generic Curve Evaluation & Deterministic UUID v5

`FrameAllocator` SHALL provide single-threaded O(1) bump allocation over `LinearStorage` (`Allocate`, `AllocateArray<T>`, `Construct<T>`, `GetMark`/`Rewind`/`Reset`), expose `Arena()` (`TransientAllocator&`) for `TransientStdAllocator<T>` / `TransientVector<T>` / `MakeTransientVector`, and track `GetCurrentBytes`/`GetPeakBytes`/`GetAllocationCount` atomically with zero per-allocation metadata; Core PMR aliases (`PmrResource`, `PmrVector`, `PmrList`, `PmrString`, `PmrHashMap`) SHALL alias `std::pmr`. `core/math/Curve.h` SHALL define `Curve` in `Core` (ordered finite keys in `[0, 1]`, `1..4` channels, `LINEAR`/`STEP`/`CUBIC` Hermite interpolation, `CLAMP`/`REPEAT`/`MIRROR`/`LINEAR` pre/post wrap) with deterministic, allocation-free `Evaluate(float t)` zeroing unused channels. `Uuid::CreateNameV5(namespace, name)` SHALL compute RFC 9562 SHA-1 UUID v5 over the 16 canonical namespace octets and exact supplied name bytes without normalization, shared state, or 64-bit bit-length overflow.

#### Scenario: FrameAllocator checkpoint rewind, allocation-free Curve evaluation, and exact-byte UUID v5

- **WHEN** temporary graph build data is allocated after `GetMark()` and rewound via `Rewind()`, a multi-channel `Curve` evaluates across wrap boundaries, and `Uuid::CreateNameV5` hashes exact UTF-8 or embedded-NUL byte spans
- **THEN** post-mark blocks and byte counters unwind cleanly for reuse, `Curve::Evaluate` matches exact interpolation/wrap rules without heap allocation, and `CreateNameV5` reproduces RFC 9562 and CityLab reference vectors deterministically

### Requirement: Checked Positional I/O, Logical Path Canonicalization & Read-Only `.pkg` Containers

`IFile` SHALL expose `GetSize(uint64_t&)` and `ReadRange(offset, size, out)` returning `FileReadResult` with explicit `FileReadError` (`None`, `NotFound`, `OutOfRange`, `ShortRead`, `Corrupt`, `IOError`, `END`), implemented for lock-free concurrent positional reads without shared seek cursors across Win32 overlapped, POSIX `pread`, Android `AAsset_openFileDescriptor64`, HarmonyOS `OH_ResourceManager_GetRawFileDescriptor64`, and `PackageFile`. Core SHALL provide `NormalizeLogicalPath` (normalizing `/`, collapsing duplicates, rejecting `..` traversal, absolute paths, and `:` prefixes), consistent normalized `FilePath::HashValue()`, and `FileTransaction` retrying `EINTR` with `FlushDirectory`. `PackageFileSystem` SHALL mount read-only deterministic single- or multi-volume `.pkg` containers (48-byte versioned header with `packageId`/`volumeIndex`/`volumeCount`/`entryCount`/`tocOffset`/`tocSize`/`tocCrc32` and CRC32-checked TOC), validating each physical volume size against `expectedSize` and `tocOffset + tocSize`, and exposing scoped sub-views via `CreateSubSystem`.

#### Scenario: Concurrent positional reads, path traversal rejection, and truncated volume detection

- **WHEN** worker threads call `IFile::ReadRange` concurrently on a mounted `PackageFileSystem` sub-view, `NormalizeLogicalPath` receives `"../secret"` or `"C:/foo"`, or a `.pkg` volume is truncated below `expectedSize`
- **THEN** concurrent reads return exact disjoint byte ranges without seek contention, invalid logical paths return `false`, and `PackageFileSystem` rejects corrupt or truncated volumes on mount

### Requirement: Engine ThreadPool, Bounded TaskDispatcher & Explicit Completion Protocol

`ThreadPool` SHALL manage `TaskNode` DAGs using batch arena/slab allocation (contiguous per-batch storage reclaimed on completion), inline >=4-slot spinlock-protected `children`, lazy `GetFuture()` promise allocation, and local worker queues with work-stealing and global fallback; `Task`, `TaskExecutor`, and `NamedThread` (`ThreadPool(1)`) SHALL build solely on `ThreadPool` with zero `taskflow` dependency. `TaskDispatcher` SHALL execute single-owner bounded static DAGs on an exclusive pool with explicit `DispatchError`/`DispatchState` returns (no `throw`/`try`/`catch`), propagating `FAILED` to `SKIPPED` consumers while independent branches continue and owning internal drain hooks cleanly. `ICompletion` / `CompletionSource` / `ContinuationExecutor` SHALL implement a coroutine-agnostic completion protocol (`PENDING`/`SUCCEEDED`/`FAILED`/`CANCELLED`, independent `CancelRequested`, single-assignment terminal state, race-free `Subscribe` returning `ACCEPTED`/`BUSY`/`INVALID_CALLBACK`/`INVALID_EXECUTOR` while preserving callback ownership on rejection, reserved capacity held until callback destruction, target-thread `Pump` rejecting wrong-thread/reentrant calls, and full accepted-notification drain on shutdown).

#### Scenario: Arena-allocated ThreadPool DAGs, checked TaskDispatcher failures, and ContinuationExecutor backpressure

- **WHEN** a `TaskDispatcher` batch encounters a failed checked callback alongside an independent node, or `ICompletion::Subscribe` races with completion under capacity pressure and executor shutdown
- **THEN** dependent consumers transition to `SKIPPED` while independent nodes finish, accepted continuations execute exactly once on their target executor with full capture lifetimes, and capacity-exceeded subscriptions return `BUSY` without consuming the callback

### Requirement: Process-Shared Reflection, Safe `Any` Value Semantics & Bounded Archives

`Environment` keys and `RuntimeTypeId<T>()` SHALL use 64-bit `Fnv1a64` hashes with identical Debug/Release `Environment` layout; `Singleton<T>` SHALL resolve through the shared `Environment` with serialized first construction and remove-before-delete `Destroy`. `SerializationContext::Register` SHALL enforce a single metadata owner per type ID/name (preserving registration order with owned keys in `TypeNode`, `VerifyAllMembersRegistered()`, `REPLICATED` on component accessor nodes with metadata-independent type identity, and argument-checked member function invocation). `Any` (`sizeof(Any) == 32`) SHALL safely copy/move/self-assign over-aligned types (`alignof(T) > alignof(void*)`) without exceptions, enforce strict `GetAsConst<T>()` identity checks (never cross-matching unregistered types or enums), and perform padding-independent structural `Any::Equals`. `JsonArchive` and `BinaryArchive` SHALL round-trip nested sequences, `std::array`, `std::optional`, and associative maps/sets symmetrically, validate `[first, END)` `EnumRange` without mutating destinations on failure, and bound binary container counts against remaining stream bytes.

#### Scenario: Strict Any safety, single-owner completeness, and bounded composite archive round-trip

- **WHEN** a reflected aggregate with nested containers, over-aligned fields, and an `EnumRange` is verified via `VerifyAllMembersRegistered()` and serialized through `JsonArchive`/`BinaryArchive`, or fed an `END` enum or oversized binary count
- **THEN** valid nested composites round-trip identically and compare structurally regardless of padding, while missing fields report `INCOMPLETE_MEMBERS` and corrupt enums/counts fail without over-allocating or mutating caller state

### Requirement: Hierarchical Core Budget Registry & Framework BudgetCoordinator

`engine/core/budget` SHALL provide cross-DLL `Singleton<BudgetRegistry>` (zero Framework/Aurora/plugin dependency) defining only the 7 physical root names in `BudgetRootNames` (`GPU_VRAM`, `CPU_RAM`, `CPU_FRAME_US`, `IO_READ_BYTES_PER_FRAME`, `IO_CONCURRENT_READS`, `GPU_UPLOAD_BYTES`, `GPU_UPLOAD_CREATES`), four orthogonal `BudgetKind`s (`CAPACITY`, `PER_FRAME_RATE`, `CONCURRENCY`, `TIME_SLICE`, plus `END`), symmetric `RegisterPool`/`UnregisterPool` with `deriveCapFromParent` auto-rebalancing, two-phase `CAPACITY` reservations (`TryReserve`/`Commit`/`Cancel`/`Release`, `ScopedBudgetReservation`), Soft Borrow and two-stage `reclaimPriority`-ordered `ComputeReclaimTarget` (`BudgetReclaimAction`), `BudgetReservePolicy::EXEMPT` preview exemption, 64-bit atomic wait-free `BudgetPressureState`, and domain-agnostic policy helpers (`ComputeSignificance`, `HysteresisController<LevelT>`, `PlanEvictions`, `PlanDetailAssignments` + `DetailFeatureProfile`). `engine/framework/budget` SHALL provide `Singleton<BudgetCoordinator>` registering a reflected `BudgetProfile` once in `CoreReflection`, owning the 7 roots and 5 `budget.*` CVars, supporting name-keyed `SetPoolOverride`, scaling `gpu.vram` from `HardwareMemorySnapshot` (discrete/UMA/fallback), and driving asymmetric-hysteresis thermal/frame-time pressure updates.

#### Scenario: Two-phase reservations, Soft Borrow reclaim, and hardware VRAM scaling with wait-free pressure

- **WHEN** concurrent workers execute `TryReserve`/`Commit`/`AccumulateTimeUs`, sibling pools exceed parent `softCap` with borrowed slack or a sudden VRAM shrink, and `BudgetCoordinator` updates hardware memory and thermal pressure
- **THEN** in-flight reservations prevent overshoot, `ComputeReclaimTarget` reclaims slack then excess above `guaranteedMin` in ascending `reclaimPriority` order, `BudgetPressureState` reads remain wait-free atomic snapshots, and `Shutdown()` cleanly unregisters coordinator CVars

### Requirement: Decentralized CVars, CommandShell & Toolkit-Independent Console Frontends

`engine/core/console` SHALL provide typed `CVar<T>` (`bool`, `int`, `float`, `double`, `std::string`) with decentralized local storage (direct read-anywhere `Get()`, main-thread `Set()`/`SetFromString()`), auto-registration in `Singleton<CommandRegistry>`, `CVarFlags` (`NONE`, `READ_ONLY`, `CHEAT`, `ARCHIVE`, `HIDDEN`, `REQUIRES_RESTART`), `onChange` delegates, dot-prefix categories, and whitespace/quote `CommandToken` tokenization. `CommandShell` SHALL execute CVar get/set, registered commands, built-ins (`help`, `find`, `reset`, `echo`, `sys.exit`, `sys.version`), and `.cfg` `ExecFile` (`--exec`, `--headless`), while `ConsoleModule` (`plugins/console`) drives `ConsoleLog` (thread-safe >=2048-entry ring buffer flushed on main thread), syncs `ARCHIVE` CVars with `SettingRegistry`, runs `ConsoleTerminal` (`ITerminalIO` Win32 VT / POSIX `termios` raw mode, non-TTY line fallback, line editing, non-mutating Tab prefix listing, log/input interleaving, 1000-entry `<project>/.skyengine/console_history`), and bridges render-free `IConsoleUI` (`Interface<IConsoleUI>`) and dockable `sky::ui` editor Output Log/Console panels with `WantsInput()` viewport input gating.

#### Scenario: Decentralized CVar sync, headless ConsoleTerminal interleaving, and toolkit-independent editor console

- **WHEN** `ConsoleModule` runs under `--headless --exec startup.cfg` or alongside dockable `sky::ui` Output Log/Console panels while worker threads emit logs and users edit CVars
- **THEN** `READ_ONLY` CVars reject writes, `ARCHIVE` CVars persist through `SettingRegistry`, `ConsoleTerminal` interleaves logs without losing typed input, and `IConsoleUI` / editor panels gate viewport input whenever focused
