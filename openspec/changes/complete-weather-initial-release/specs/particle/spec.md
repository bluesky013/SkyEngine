## ADDED Requirements

### Requirement: Independent camera-relative emitter views
Particle SHALL support opaque view identities and independent camera-relative emitter instances. Each view-scoped snapshot SHALL render only to its matching output. Removing or replacing a view SHALL retire its simulation without affecting other views; global particle budgets SHALL remain bounded.

#### Scenario: Two moving views and one removal
- **WHEN** two cameras share a World and move independently
- **THEN** their spawn regions and live particle storage remain independent
- **AND WHEN** one view disappears
- **THEN** only its instances are pruned and no retained packet changes

#### Scenario: Older particle sources omit newly added input and view fields
- **WHEN** a valid older ParticleComponent source omits external inputs and camera-relative fields
- **THEN** source cooking and cold World instantiation use the declared persistence defaults for those new fields
- **AND** missing original required fields still fail explicitly without replacing an existing valid product

### Requirement: Explicit particle input capabilities
Particle SHALL publish independent rate, advection, view-count and spawn-region limits. Providers SHALL validate complete batches against consumer capabilities without clamping physical values or adding Particle dependencies to provider core logic.

#### Scenario: Valid Weather wind exceeds Particle advection capability
- **WHEN** Weather's wind and influence produce an unsupported Particle velocity
- **THEN** the complete World particle batch is rejected explicitly without advancing simulation or mutating previously published frames
- **AND** a subsequent valid batch recovers through the same interface
