## ADDED Requirements

### Requirement: Independent authored environment rendering
Weather rendering SHALL consume frozen renderer-neutral settings without linking the Weather simulation implementation or accessing a live World/session during execution. Authoring SHALL support a gradient sky, a procedural cloud layer and analytic height fog through separate engine render/adaptor targets.

#### Scenario: Static World
- **WHEN** a World has an enabled environment component and no Weather simulation subsystem
- **THEN** its views receive owned environment inputs and render the authored sky/fog/clouds

#### Scenario: Multiple views and queued input
- **WHEN** authoring changes or another World is rendered after a packet is assembled
- **THEN** existing packets keep their original values and each output uses its own World settings

### Requirement: Validated environment ownership
Environment authoring SHALL reject invalid values and duplicate World owners explicitly. Reflection SHALL have one definition owner; detach SHALL revoke World discovery, and module shutdown SHALL unregister the render source and retire features through the existing renderer lifecycle. Live World component ownership SHALL survive render-service restarts.

#### Scenario: Duplicate component
- **WHEN** a second environment component attaches to the same World
- **THEN** attachment fails without replacing the first owner's data

### Requirement: Depth-correct environment composition
Environment rendering SHALL preserve opaque geometry, compose before transparent sprites and tonemap, and use physical height-fog transmittance without scene-color feedback or duplicate fog application.

#### Scenario: Geometry against sky
- **WHEN** geometry occupies part of a view with no selection highlight
- **THEN** sky/clouds affect background pixels and fog attenuates geometry according to its reconstructed distance
