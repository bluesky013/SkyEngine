## ADDED Requirements

### Requirement: Generic Curve evaluation in Core
Core SHALL provide Curve data, validation, LINEAR/STEP/CUBIC interpolation and CLAMP/REPEAT/MIRROR/LINEAR wrapping without Framework, asset or editor dependencies. Existing channel, tangent and normalized-time behavior SHALL remain unchanged.

#### Scenario: Curve evaluation without assets
- **WHEN** a consumer links only Core
- **THEN** it SHALL construct, validate and evaluate curves without loading Content modules
