# Change: Upgrade C++ Reflection Architecture (RTTI, Any, Factory, and Archives)

## Why

A full review of SkyEngine's C++ reflection subsystem exposed correctness, memory-safety, ABI, and ergonomics gaps across `Core`, `Framework`, editor property UI, and plugin bridges:

1. **RTTI & Container Traits**: `std::string` was misclassified as a sequence container (forcing `valueType != char` workarounds in editor/project code); `TypeInfoObj::RtInfo()` lacked thread-safe lazy initialization and leaked `TypeInfoRT`; late-registered enums lost `underlyingTypeId`; `ContainerInfo::valueType` broke when container owners registered before element types; `std::array`, `std::optional`, `std::map`/`std::unordered_map`/`std::set` lacked runtime views.
2. **Type-Erased Values (`Any`)**: `Any::GetAsConst<T>()` bypassed type checking on enums (`|| isEnum`) and matched any two unregistered types sharing an empty UUID; over-aligned types (`alignof(T) > alignof(void*)`) caused UB in inline storage; `MoveFrom` left stale `info`; `Any::Create` threw `std::bad_alloc`; equality comparison fell back to raw `memcmp` (breaking on padding bytes and containers).
3. **Registration & Context**: `std::map<std::string_view, ...>` lost registration order and dangled on temporary keys; `TypeFactory<T, S...>` variadic nesting bloated compile times; `SerializationContext` lacked mutex protection and `Unregister`; `Environment` used 32-bit `Fnv1a32` keys for cross-DLL singletons.
4. **Archives & Consumers**: `BinaryArchive` and `JsonArchive` had O(N) `GetTypeMember` lookups, copied containers unnecessarily, lacked enum range enforcement without overwriting destinations, skipped `Name`/`Matrix4` binary serialization, and required manual enum `JsonLoad` hooks in downstream modules.

## What Changes

- **Core RTTI & Environment**:
  - Upgrade `Environment` keys and `RuntimeTypeId<T>()` to 64-bit `Fnv1a64` with debug collision tags while keeping `Environment` ABI identical across Debug/Release.
  - Exclude `std::basic_string` and `std::array` from `IS_SEQUENCE`; add `IS_FIXED_ARRAY`, `IS_OPTIONAL`, `AssociativeContainerMap`, and ObjC++-safe `YesType`/`NoType`.
  - Extend `StaticTypeInfo` (`alignment`, `primitiveKind` with `END`, `isSigned` including enum underlying signedness, `isFixedArray`, `isOptional`) and `TypeInfoRT` (`copyAssign`, `moveAssign`, `equals`, `readEnum`, `writeEnum`).
  - Add `Clear`/`Reserve`/`GetConstByIndex`/`ForEachConst` to `SequenceView`, plus `FixedArrayView`, `OptionalView`, and `AssociativeView` (with read-only key protection via `InsertKey` for sets).
  - Make `TypeInfoObj::RtInfo()` thread-safe via atomic double-checked locking with owned name/container storage and proper destruction; add `MakeTypeId(std::string_view)` and `consteval AggregateFieldCount<T>()`.
- **Framework Serialization & Any**:
  - Harden `Any` (strict `SameTypeInfo`, aligned heap allocation via `AlignMalloc`/`AlignFree`, forwarding ctor, `std::reference_wrapper`, zero exceptions, `TryReadEnumInt64`/`TryReadEnumUint64`/`CreateEnum`, recursive `Any::Equals`/`EqualsRaw`, `AnyRef`/`AnyConstRef`).
  - Replace `std::map` with insertion-ordered, key-owning `OrderedMemberMap`, `OrderedEnumMap`, `OrderedFunctionMap`; flatten variadic `TypeFactory<T, S...>` into `TypeFactory<T>` + `MemberFactory<T>` with `.OnChanged<>()`, `.Replicated()`, `.AssetType()`, `.PersistenceDefault()`, `ExpectMemberCount()`, and `VerifyAllMembersRegistered()`.
  - Keep `Base<U>()`; add `DUPLICATE_ENUM`, `DUPLICATE_FUNCTION`, `INCOMPLETE_MEMBERS`; enforce single-owner `SerializationContext::Register` without silent idempotency fallback; add `std::shared_mutex`, `Unregister`, `InvokeMemberFunction` (`const` & `void` support), and type-checked `SetValue`/`SetValueAny`/`GetMemberRef`.
  - Refactor `BinaryArchive` and `JsonArchive` for `PrimitiveKind` dispatch, direct member iteration, `addressFn` zero-copy paths, aligned `EnumRange` validation without partial writes, untrusted binary count bounds checking, and recursive nested composite containers (`Sequence`, `FixedArray`, `Optional`, `Associative`).
  - Add `BinSave`/`BinLoad` for `Name` and `Matrix4`; remove 8 redundant manual enum `JsonLoad` hooks in Aurora and Weather metadata.
- **Downstream & Editor Consumers**:
  - Remove `!= char` sequence hacks (`PropertyDescriptor`, `ExportPreset`); switch `ReflectedForm` dirty tracking to `Any::Equals`, `PropertyValidation`/`EnumReflectedWidget`/`ReflectedFormView` to `PrimitiveKind` and enum helpers, and `PythonBinding`/`UsdReflectionBridge`/`WorldAsset` to `GetValueTypeId()`, `copyAssign`, and signed/unsigned enum APIs.
  - Add comprehensive unit tests across `CoreTest`, `FrameworkTest`, `EditorCoreTest`, `EditorWidgetsTest`, `EditorShellTest`, and verify live `SandboxEditor` workflow.

## Impact

- Affected specs: `reflection` (`openspec/specs/reflection/spec.md`)
- Affected modules: `Core`, `Framework`, `Content.Assets`, `Aurora.Adaptor`, `Weather.Assets`, `EditorCore`, `EditorWidgets`, `Python`, `SkyUsd.Builder`
- Backward compatibility: Wire format for existing JSON/Binary reflected types and `MakeTypeId` (`Fnv1a32` UUID seed) remain unchanged; `Base<U>()` is preserved.
