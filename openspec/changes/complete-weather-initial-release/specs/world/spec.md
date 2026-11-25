## ADDED Requirements

### Requirement: Explicit persisted enum bounds and field defaults
World source cook and product decoding SHALL honor opt-in reflected enum boundaries before publishing values. Newly introduced fields MAY declare explicit persistence defaults; missing other required fields, unknown fields and malformed supplied values SHALL remain errors.

#### Scenario: Legacy lighting source cook
- **WHEN** a World source predates the explicit lighting unit and exposure-mode fields
- **THEN** only those explicitly defaulted fields receive their legacy values during cook
- **AND** provided invalid values are rejected rather than replaced with defaults

#### Scenario: Invalid physical unit in source or product
- **WHEN** a supplied unit equals END, exceeds its exclusive boundary or has an incompatible JSON representation
- **THEN** source cook or product validation fails before the enum is published
- **AND** a failed World instantiation preserves the caller's existing World

### Requirement: Pure component persistence validation
World persistence SHALL support optional component-domain validation using the registered data schema without constructing a runtime component, World or renderer. Source cook, capture and binary validation SHALL reject invalid data before publishing an asset. A failed cook or capture SHALL preserve the caller's prior valid output.

#### Scenario: Invalid authored environment or precipitation
- **WHEN** a structurally valid component contains out-of-domain environment or precipitation values
- **THEN** its registered pure-data validator rejects source cook and binary validation
- **AND** offline validation does not require attachment or rendering services

#### Scenario: Metadata-only domain validation
- **WHEN** a metadata owner registers persistence validation without a runtime component factory
- **THEN** cook and binary decoding enforce that validation using a temporary data object
- **AND** unvalidated component schemas retain their existing structural validation behavior

### Requirement: Component removal preserves sibling constraints
Actor SHALL allow surviving components to reject individual component removal before lifecycle callbacks or ownership transfer. Rejection SHALL return an explicit failure and preserve the actor's components and registrations. Full actor teardown SHALL release all components normally.

#### Scenario: Directional light required by a celestial binding
- **WHEN** removal targets a directional light while its celestial binding remains on the actor
- **THEN** removal fails with a diagnostic and the original light and celestial role remain valid
- **AND** removing the celestial binding first permits light removal and a subsequent save/load cycle
- **AND** Framework dispatches a generic component contract without depending on Weather
