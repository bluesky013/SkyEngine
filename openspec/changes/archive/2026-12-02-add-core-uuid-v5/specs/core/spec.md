## ADDED Requirements

### Requirement: Deterministic namespace-based UUID v5
Core SHALL provide `Uuid::CreateNameV5(namespace, name)` compatible with RFC 9562 UUID version 5. It MUST hash the canonical 16 namespace octets followed by the exact name bytes using SHA-1, take the first 128 digest bits and set the version-5 and RFC variant fields. It SHALL preserve existing UUID storage, random/seeded creation, parsing and formatting contracts.

#### Scenario: Standard namespace and name
- **WHEN** the DNS namespace `6ba7b810-9dad-11d1-80b4-00c04fd430c8` and `www.example.com` are supplied
- **THEN** the UUID is `2ed6657d-e927-568b-95e1-2665a8aea6a2`, formatted using the existing uppercase formatter.

#### Scenario: Exact name bytes
- **WHEN** a name contains UTF-8, embedded NUL or arbitrary high-bit bytes, or is a substring view
- **THEN** all and only the supplied bytes participate without case/path/Unicode normalization or C-string truncation.

#### Scenario: Empty name and nil namespace
- **WHEN** a caller supplies an empty name or a nil namespace
- **THEN** the operation computes the corresponding v5 UUID deterministically rather than treating either input as an error.

#### Scenario: Padding and repeated invocation
- **WHEN** input crosses SHA-1 block/padding boundaries or is computed repeatedly/interleaved
- **THEN** output matches independent reference vectors, with no shared mutable state or input-size-proportional temporary allocation.

#### Scenario: Unsupported bit length
- **WHEN** the supplied namespace and name cannot be represented in SHA-1's 64-bit message-length field
- **THEN** the operation returns nil before reading the name or overflowing the length calculation.

#### Scenario: City namespace compatibility
- **WHEN** existing CityLab source and collision naming inputs are supplied
- **THEN** Core computes the same UUIDs as the current Python v5 generator without changing project sources or existing identities.
