# reflection Delta Specification

## ADDED Requirements

### Requirement: 64-bit cross-DLL Environment keys with stable ABI

`Environment` keys and `RuntimeTypeId<T>()` SHALL use 64-bit `Fnv1a64` hashes, and `class Environment` SHALL maintain identical data-member layout across Debug and Release builds so modules attached via `Environment::Attach` stay ABI-compatible.

#### Scenario: RuntimeTypeId is 64-bit and distinct across types

- **WHEN** `RuntimeTypeId<T>()` is evaluated for two distinct types
- **THEN** the key width SHALL be 64 bits and the resulting identifiers SHALL differ

### Requirement: Strict type safety, alignment, and structural equality in Any

`Any::GetAsConst<T>()` SHALL require matching `TypeInfoRT` identity or matching non-empty `registeredId` (never matching distinct unregistered types or bypassing checks for enums). `Any` SHALL honor over-aligned types (`alignof(T) > alignof(void*)`) without throwing C++ exceptions, and `Any::Equals` SHALL compare reflected structs and composite containers structurally without raw-padding `memcmp` artifacts.

#### Scenario: Unregistered and enum types do not cross-match

- **WHEN** an `Any` holds an unregistered struct or enum value
- **THEN** `GetAsConst<OtherType>()` SHALL return `nullptr`

#### Scenario: Over-aligned values preserve alignment

- **WHEN** an `Any` stores a type with `alignof(T) > alignof(void*)`
- **THEN** `Data()` SHALL be aligned to at least `alignof(T)` while keeping `sizeof(Any) == 32`

#### Scenario: Structural equality ignores struct padding

- **WHEN** two reflected struct instances have identical member values and differing padding bytes
- **THEN** `Any::Equals` SHALL return `true`

### Requirement: Insertion-ordered owned metadata and single-owner registration

`TypeNode` member, enum, and function tables SHALL preserve registration order and own their string key storage. `SerializationContext::Register` SHALL enforce a single metadata owner per type ID and name without silently masking duplicate registrations.

#### Scenario: Temporary registration keys remain valid and ordered

- **WHEN** members are registered using temporary `std::string` keys in a non-alphabetical order
- **THEN** iterating `TypeNode::members` SHALL preserve registration order with valid null-terminated keys after the temporaries expire

#### Scenario: Aggregate member completeness check

- **WHEN** `VerifyAllMembersRegistered()` is invoked on an aggregate `TypeFactory` missing a non-static field
- **THEN** `GetStatus().code` SHALL report `RegistrationError::INCOMPLETE_MEMBERS`

### Requirement: Composite container views and safe archive round-trips

Reflection SHALL distinguish `std::basic_string` from sequence containers, resolve container element/key types dynamically regardless of registration order, and provide runtime views for sequences, `std::array`, `std::optional`, and associative maps/sets (without exposing mutable key pointers for sets). `BinaryArchive` and `JsonArchive` SHALL round-trip nested composite containers, enforce `[first, end)` `EnumRange` bounds using aligned scratch storage without overwriting destinations on failure, validate binary container counts against remaining stream bytes, and reject invalid JSON `std::optional` payloads such as empty arrays for fixed-width types.

#### Scenario: Nested composite containers round-trip through JSON and Binary archives

- **WHEN** a reflected struct contains nested containers such as `std::map<std::string, std::vector<T>>`, `std::optional<std::vector<T>>`, `std::vector<std::optional<T>>`, or `std::vector<std::array<T, N>>`
- **THEN** both JSON and Binary archives SHALL round-trip the values identically

#### Scenario: Corrupt binary container count fails without over-allocation

- **WHEN** `BinaryInputArchive` reads a container count exceeding remaining stream bytes or element limits
- **THEN** the archive SHALL mark itself invalid without reserving the oversized count

#### Scenario: EnumRange rejects END without mutating destination

- **WHEN** a JSON or Binary archive reads a value equal to or beyond an enum's exclusive `END` bound
- **THEN** deserialization SHALL fail and leave the destination variable unchanged
