## Why

The native City port needs reproducible namespace/name identities compatible with its existing Python UUID-v5 output. Core currently supplies random/seeded UUID creation and parsing, but no name-based v5 operation. The user explicitly requested completing v5 support.

## What Changes

- Add `Uuid::CreateNameV5(namespace, name)` to the existing Core Uuid API, following RFC 9562 namespace/name SHA-1 layout.
- Hash the exact supplied name bytes with canonical namespace octets; retain current parsing, formatting and v4/seeded behavior.
- Add standard, boundary, byte/text and CityLab compatibility vectors, and record verification.
- Update the native City design to mark v5 supplied, keeping SHA-256/RNG parity as separate work.

## Capabilities

### New Capabilities

None.

### Modified Capabilities

- `core`: deterministic UUID-v5 generation from a namespace UUID and a byte-preserving name.

## Impact

Existing Core implementation and CoreTest only; no new target/module, platform crypto dependency, Network/SHA-256 refactor or project UUID migration. The City generator and generated assets remain unchanged. The internal SHA-1 primitive is scoped to UUID compatibility, not a new general cryptographic API.
