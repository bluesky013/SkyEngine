# Tasks: Upgrade C++ Reflection Architecture

## Phase 1: Core RTTI, Container Traits, and Any Hardening
- [x] Exclude `std::basic_string` and `std::array` from `ContainerTraits::IS_SEQUENCE`; add `IS_FIXED_ARRAY`, `IS_OPTIONAL`, `AssociativeContainerMap`, and ObjC++-safe trait tag names.
- [x] Extend `StaticTypeInfo` (`alignment`, `primitiveKind`, `isSigned`, `isFixedArray`, `isOptional`) and `TypeInfoRT` (`copyAssign`, `moveAssign`, `equals`, `readEnum`, `writeEnum`).
- [x] Make `TypeInfoObj::RtInfo()` thread-safe with owned name/container metadata, destructor cleanup, and late-register `underlyingTypeId` propagation.
- [x] Harden `Any` (`SameTypeInfo`, over-aligned `AlignMalloc`/`AlignFree`, `MoveFrom` reset, move-only copy guard, exception-free `Create`, `TryReadEnum*`/`CreateEnum`, recursive `Any::Equals`, `AnyRef`/`AnyConstRef`).

## Phase 2: Registration Factory, Context, Archives, and Consumer Migration
- [x] Replace `std::map` with insertion-ordered, key-owning `OrderedMemberMap`, `OrderedEnumMap`, and `OrderedFunctionMap`.
- [x] Flatten variadic `TypeFactory<T, S...>` into `TypeFactory<T>` + `MemberFactory<T>`, add static member read/write, `.OnChanged<>()`, `.Replicated()`, `.AssetType()`, `.PersistenceDefault()`, and `DUPLICATE_ENUM`/`DUPLICATE_FUNCTION` status codes.
- [x] Add `std::shared_mutex`, `Unregister`, `InvokeMemberFunction` (`const`/`void`), and type-checked `SetValue`/`SetValueAny`/`GetMemberRef`.
- [x] Refactor `BinaryArchive` and `JsonArchive` (`PrimitiveKind`, direct member iteration, `addressFn`, `EnumRange` validation, clear-before-load, `Name`/`Matrix4` binary hooks).
- [x] Migrate `ExportPreset`, `WorldAsset`, `PropertyDescriptor`, `PropertyValidation`, `ReflectedForm`, `EnumReflectedWidget`, `ReflectedFormView`, `PythonBinding`, and `UsdReflectionBridge`.

## Phase 3: 64-bit Environment, Completeness Checks, and Composite Containers
- [x] Upgrade `Environment` keys and `RuntimeTypeId<T>()` to 64-bit `Fnv1a64` with debug collision checks and ABI-stable layout.
- [x] Unify `MakeTypeId(std::string_view)` across `SerializationContext` and `Component.h`.
- [x] Add `consteval AggregateFieldCount<T>()`, `ExpectMemberCount()`, and `VerifyAllMembersRegistered()`.
- [x] Remove 8 redundant enum `JsonLoad` hooks in `AuroraAssetReflection.cpp` and `WeatherMetadata.cpp`.
- [x] Implement `FixedArrayView`, `OptionalView`, and `AssociativeView` (`InsertKey` for sets) wired into `Any::Equals`, `BinaryArchive`, and `JsonArchive` (including nested composite containers).

## Review & Verification
- [x] Fix P0/P1/P2 review findings (`Environment` ABI, strict single-owner `Register`, aligned enum temp storage, binary container count validation, nested containers, JSON optional empty-array & orphan-key handling, signed enum `isSigned` & Python binding, test environment isolation).
- [x] Verify all unit test suites (`CoreTest`, `FrameworkTest` including `--gtest_shuffle`, `Aurora.AdaptorTest`, `Weather.AssetsTest`, `Content.AssetsTest`, `SkyUsd.BuilderTest`, `EditorCoreTest`, `EditorWidgetsTest`, `EditorShellTest`, `EditorRenderTest`, `SandboxProjectTest`) and live Metal `SandboxEditor` smoke runs.
