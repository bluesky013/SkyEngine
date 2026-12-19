## ADDED Requirements

### Requirement: Explicit scene depth sampling
Scene extensions SHALL declare sampled-depth needs independently of selection and depth testing. The scene feature SHALL allocate sampleable depth whenever an active output extension requires it.

#### Scenario: Sampling without selection
- **WHEN** an active scene extension requests sampled depth in an unselected scene
- **THEN** depth is created with depth/stencil and sampled usage and is available to that output's extensions

### Requirement: Per-view medium contract
Aurora SHALL own the renderer-facing analytic height-medium contract. Scene composition SHALL validate at most one provider per view and expose immutable values to extensions, without depending on concrete Weather types.

#### Scenario: Conflicting providers
- **WHEN** two active payloads provide a medium for one view
- **THEN** composition fails explicitly rather than selecting an arbitrary provider
