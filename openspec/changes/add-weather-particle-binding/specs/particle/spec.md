## ADDED Requirements

### Requirement: Consumer-owned external particle inputs
Particle SHALL expose renderer-independent batch input contracts for opted-in instances. Inputs SHALL validate rates, exposure, velocities and source stamps before applying controls or per-frame solver stepping. Missing, incomplete or invalid required inputs SHALL report failure and withdraw the World presentation without that frame's simulation step. Static components SHALL preserve existing behavior. Existing component/product reconciliation remains independent of this input transaction.

#### Scenario: Failed batch followed by recovery
- **WHEN** one input in a World batch is invalid and the provider subsequently recovers
- **THEN** no solver advances for the failed update and the next valid update uses the recovered inputs
- **AND** retained render snapshots remain immutable

### Requirement: Independent particle advection and source lifetime
Particle SHALL apply external world-space advection as displacement independent of authored velocity, convert local-space effects explicitly, freeze opted-in paused instances and reset live storage on source or clock discontinuities. Zero emission SHALL permit existing particles to age out.

#### Scenario: Pause and seek
- **WHEN** input pauses and later changes source clock revision
- **THEN** paused particles do not spawn or age and the new clock discards the previous cosmetic history before resuming
