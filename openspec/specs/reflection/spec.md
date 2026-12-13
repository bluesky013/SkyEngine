# reflection Specification

## Purpose

Define process-owned reflection, metadata lifetime and reflected replication fields.

## Requirements

### Requirement: Per-member replication flag

The reflection metadata SHALL provide a `REPLICATED` flag on reflected component members, registrable inline with the member.

#### Scenario: Replication flag is queryable

- **WHEN** a member is registered with the replication flag
- **THEN** a query SHALL report that member as replicated

#### Scenario: Existing keys unchanged

- **WHEN** a member is registered with the existing asset-type or visibility keys
- **THEN** its behavior SHALL be unchanged

### Requirement: Single metadata source

The `REPLICATED` flag SHALL live on the component accessor member node, and the replication adapter SHALL read it from there rather than a separate store.

#### Scenario: Data node stays serialization-only

- **WHEN** a component's data struct node is inspected
- **THEN** it SHALL NOT be the source of replication flags

### Requirement: Stable identity is independent of metadata

Type/network identity SHALL derive from a stable type identifier, not from per-member metadata or runtime reflection.

#### Scenario: Identity is metadata-independent

- **WHEN** a type's identity is computed
- **THEN** it SHALL NOT depend on which members are marked replicated

### Requirement: Registered members bind to their declared fields

Runtime reflection SHALL expose each registered member with its declared type, and registration SHALL bind the
member to the field it names. A registered member SHALL read and write the same underlying field.

#### Scenario: Color alpha is reflected

- **WHEN** a `Color` value is accessed through reflection
- **THEN** the member named `a` SHALL read and write `Color::a`, and no member SHALL alias `Color::b` twice

#### Scenario: Editor scalar shows the declared value

- **WHEN** a reflected member of a numeric type is displayed in an editor widget
- **THEN** the widget SHALL read and display the value using that member's declared type

#### Scenario: Editor does not attach to unhandled members

- **WHEN** a member type has no editor widget
- **THEN** no widget SHALL be created and no signal SHALL be connected for that member

### Requirement: Any preserves value semantics safely

`Any` SHALL own and copy/move its contained value without leaking, double-freeing, or corrupting data, including
self-assignment and non-copyable small types.

#### Scenario: Copy assignment releases the previous value

- **WHEN** an `Any` holding a large value is copy-assigned
- **THEN** the previous value's storage SHALL be released before the new value is stored

#### Scenario: Self-assignment is safe

- **WHEN** an `Any` is assigned from itself
- **THEN** its value SHALL remain unchanged and valid

#### Scenario: Move does not leak

- **WHEN** an `Any` holding a large value is move-constructed or move-assigned
- **THEN** no intermediate allocation SHALL be left unreleased

### Requirement: Sequence containers round-trip through archives

Reflection SHALL report a valid element type for a sequence member, and sequence members SHALL survive a
serialize/deserialize round-trip through both the JSON and Binary archives.

#### Scenario: Element type of an empty container

- **WHEN** the element type of a sequence member is queried
- **THEN** it SHALL return the registered element type without dereferencing null container metadata

#### Scenario: Sequence round-trip

- **WHEN** a type with a sequence member is saved and loaded
- **THEN** the reloaded sequence SHALL contain the same elements in the same order

### Requirement: Binary archive supports enums and sequences

The Binary archive SHALL serialize enum members by their underlying type and SHALL serialize sequence members
symmetrically with the JSON archive, rather than silently skipping them.

#### Scenario: Enum binary round-trip

- **WHEN** a type with an enum member is saved and loaded through the Binary archive
- **THEN** the enum value SHALL be restored

#### Scenario: No silent data loss

- **WHEN** a reflected member cannot be serialized by an archive
- **THEN** the archive SHALL report the condition instead of silently omitting the member

### Requirement: Member function invocation validates arguments

Invoking a reflected member function SHALL verify that the supplied argument count and types match the function
before dispatching, and SHALL reject a mismatch.

#### Scenario: Argument mismatch is rejected

- **WHEN** a reflected member function is invoked with the wrong argument count or type
- **THEN** the invocation SHALL fail instead of dispatching with invalid arguments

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
