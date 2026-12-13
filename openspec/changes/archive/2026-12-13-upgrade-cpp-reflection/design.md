# Design: C++ Reflection Architecture Upgrade

## Goals & Non-Goals

- **Goals**:
  - Eliminate UB and silent type confusion in `Any`, `SetValue`, enum decoding, and container reflection.
  - Keep `sizeof(Any) == 32` while honoring over-aligned types (`alignof(T) > alignof(void*)`).
  - Support arbitrary nested composite containers (`Sequence`, `FixedArray`, `Optional`, `Associative`) in both `BinaryArchive`, `JsonArchive`, and `Any::Equals`.
  - Preserve member/enum/function registration order, own string keys, and enforce strict single-owner type registration.
  - Keep zero C++ exceptions (`throw`/`try`/`catch`), zero `dynamic_cast`, and identical Debug/Release cross-DLL ABI for `Environment`.
- **Non-Goals**:
  - No offline Clang/header code generator (hand-written fluent registration remains simpler and cheaper to maintain).
  - No removal of `Base<U>()` (retained explicitly for future inheritance queries).
  - No directory or target reorganization.

## Key Architectural Decisions

1. **64-bit Cross-DLL Environment Keys & ABI Stability**
   - `RuntimeTypeId<T>()` and `Environment` keys switch from `Fnv1a32` to `Fnv1a64`.
   - `Environment::envTags` is kept as an unconditional member so Debug and Release modules share identical object layout across `Environment::Attach`, while collision assertions only execute in non-`NDEBUG` builds.
   - `MakeTypeId(std::string_view)` stays backed by `Uuid::CreateWithSeed(Fnv1a32(name))` so persisted asset and component type UUIDs remain wire-compatible.

2. **Type Identity & Container Views**
   - `SameTypeInfo(lhs, rhs)` compares pointer identity OR non-empty `registeredId`, preventing unregistered types (empty UUID) from matching each other and removing the unsafe `|| isEnum` bypass.
   - `ContainerInfo` stores live `valueTypeInfo` / `keyTypeInfo` pointers alongside cached UUIDs; `GetValueTypeId()` / `GetKeyTypeId()` resolve late-registered element/key types dynamically.
   - `AssociativeView` separates map mutation (`EmplaceDefault`/`Find`) from set insertion (`InsertKey`), returning `nullptr` from non-const `Find` on sets to prevent corrupting tree/hash invariants.

3. **Any Storage & Structural Equality**
   - `Any::IsHeapAllocated` checks `size > BLOCK_SIZE || alignment > alignof(void*)` and allocates via `AlignMalloc`/`AlignFree`, maintaining `sizeof(Any) == 32` without exceptions.
   - `Any::Equals` / `Any::EqualsRaw` dispatch in order: exact `TypeInfoRT::equals` (guarded by `IsEqualityComparable<T>()`), enum value comparison, composite container traversal, reflected member recursion (skipping static members), and trivial `memcmp` fallback only for unreflected trivial types.

4. **Ordered Metadata Maps & Non-Variadic Fluent Factory**
   - `OrderedMemberMap`, `OrderedEnumMap`, and `OrderedFunctionMap` combine `std::deque<std::string>` key storage, `std::deque<value_type>` insertion-ordered storage (pointer-stable), and an `unordered_map` index for O(1) lookup.
   - `TypeFactory<T>` and `MemberFactory<T>` replace recursive variadic `TypeFactory<T, S...>`, retaining fluent chaining with `.OnChanged<>()`, `.Replicated()`, `.AssetType()`, `.PersistenceDefault()`, `ExpectMemberCount()`, and `VerifyAllMembersRegistered()` (`consteval AggregateFieldCount<T>()`).
   - `SerializationContext::Register` enforces unique metadata ownership by logging and aborting on duplicate type ID/name rather than silently returning an existing `TypeNode`.

5. **Unified Recursive Archive Dispatch**
   - Both `BinaryArchive` and `JsonArchive` dispatch via `LoadObjectByInfo`/`SaveObjectByInfo` and `LoadValueByInfo`/`SaveValueByInfo` with depth bounds (`MAX_*_DEPTH = 32`), allowing nested composite containers without requiring container types to be registered in `SerializationContext`.
   - `BinaryInputArchive` validates container counts against `GetRemainingBytes()` before calling `Reserve` and invalidates immediately if `Emplace()` fails.
   - `JsonInputArchive` distinguishes JSON `null` from empty named arrays via `IsCurrentNull()` and enters both named and nested arrays uniformly via `EnterCurrentArray()`.
   - Enum range checks read into `alignas(uint64_t) uint8_t temp[8]` and only write to the destination after `[first, end)` validation passes.
