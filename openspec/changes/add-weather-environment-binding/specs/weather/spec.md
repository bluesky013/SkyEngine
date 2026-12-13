## ADDED Requirements

### Requirement: Pure committed weather presentation mapping
Weather SHALL map selected cloud coverage, cloud wind and fog extinction channels from one committed snapshot into owned renderer-neutral values. Authored data and the simulation SHALL NOT be mutated by presentation evaluation. Disabled bindings SHALL preserve authored behavior without requiring a Weather provider.

#### Scenario: Transition shared by multiple views
- **WHEN** two views of one World are appended while its weather transitions
- **THEN** both receive values and the same source stamp from one snapshot acquisition for that packet
- **AND** already queued packets retain their original values after later author edits or simulation steps

### Requirement: Explicit environment source readiness
Environment bindings SHALL distinguish authored fallback from required-source failure. Missing/stopped optional sources SHALL produce authored values and observable diagnostics. Required-source failure or invalid snapshot identity/data SHALL preserve the packet and prior visual-motion state.

#### Scenario: Weather subsystem removed
- **WHEN** a driven environment loses its optional Weather source
- **THEN** its next packet uses authored settings and reports the fallback without retaining the stopped session

#### Scenario: Required source unavailable
- **WHEN** a required Weather source cannot be resolved
- **THEN** append fails explicitly without partially registering features or adding any view payload

### Requirement: Independent presentation clock and lifecycle
Environment animation SHALL support the committed simulation clock. Pausing that clock SHALL stop cloud translation, and clock discontinuities SHALL reset cosmetic motion deterministically. Presentation SHALL NOT advance Weather, mutate commands/checkpoints or stop the simulation when a render feature retires.

#### Scenario: Pause and seek
- **WHEN** weather pauses and host frame time continues
- **THEN** simulation-clock-driven cloud phase remains stable
- **AND WHEN** a seek changes clock revision
- **THEN** presentation re-anchors to the new simulation time without integrating the discontinuity as wind travel

#### Scenario: Renderer replacement
- **WHEN** a render source rebinds to a new renderer host/device epoch while its World remains active
- **THEN** it registers the feature for that renderer and consumes the current weather snapshot without changing the Weather session
