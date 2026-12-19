## ADDED Requirements

### Requirement: Transparent sprite medium response
Particle rendering SHALL consume the scene's renderer-owned analytic medium at each sprite fragment's world position. Alpha/premultiplied and additive blend modes SHALL preserve their compositing semantics, with no Weather implementation dependency.

#### Scenario: Particle in front of fogged geometry
- **WHEN** a sprite is closer than the opaque surface behind it
- **THEN** sprite extinction and in-scattering use the sprite distance rather than the opaque depth

#### Scenario: Additive emission
- **WHEN** an additive sprite is inside fog
- **THEN** its emitted radiance is attenuated without adding fog in-scattering a second time
