## ADDED Requirements

### Requirement: Owned full-scene geometry inputs
Renderer extensions SHALL be able to request immutable unculled geometry and light inputs for a specific output. Inputs MUST preserve scene visibility masks, exact resource versions, submesh identity and frame retirement ownership, and MUST NOT depend on camera frustum visibility.

#### Scenario: Off-screen contributor
- **WHEN** an extension requests geometry and a scene instance is outside the camera frustum
- **THEN** the prepared scene inputs retain that instance and its lights while normal raster visibility remains unchanged

#### Scenario: No scene geometry request
- **WHEN** no extension requests full-scene geometry for an output
- **THEN** prepare does not emit its additional unculled geometry list

### Requirement: Validated immutable triangle geometry
Triangle decoding SHALL validate position format, stream/index/submesh ranges, base vertices and finite coordinates before publishing geometry. Unsupported layouts and malformed input MUST return explicit errors and preserve an existing valid output.

#### Scenario: Invalid index
- **WHEN** an index plus signed base vertex lies outside its vertex stream
- **THEN** decoding fails without publishing partial triangles

#### Scenario: Resource replacement
- **WHEN** a mesh version is replaced while an older frame is in flight
- **THEN** each frame retains the geometry matching its own exact mesh version

### Requirement: Generic scene geometry resolution
The renderer SHALL expose exact-version CPU geometry and unchanged material data through a generic scene geometry interface. It SHALL reuse Foundation Core TriangleMesh data, preserve immutable snapshot ownership after resource replacement and resolve without raster draw creation or GPU readiness. Graph infrastructure MUST NOT contain GI/Lit eligibility flags or interpretations.

#### Scenario: Independent CPU consumer
- **WHEN** a consumer resolves a selected mesh/material version without GPU backing
- **THEN** the resolver returns owned geometry and material data without interpreting the surface shader

#### Scenario: Unsupported GI material
- **WHEN** a custom material resolves successfully as scene data
- **THEN** Pipeline decides whether its surface contract supports GI without changing the generic resolver or graph

#### Scenario: Retention budget recovery for the same version
- **WHEN** CPU geometry retention fails for lack of capacity and the same version is explicitly supplied again after capacity is released
- **THEN** the cache can retain that version without requiring a new asset revision or replacing its resident GPU resource
- **AND** existing frozen resolvers retain their original result, successful retained entries are reused, and live frozen payloads continue to consume budget


### Requirement: Deferred generic geometry decoding
The scene geometry cache SHALL share immutable resource payloads and decode triangles only when a consumer requests them. Retained source and decoded geometry SHALL have a bounded byte reservation that includes frozen versions.

#### Scenario: Geometry consumer disabled
- **WHEN** resources arrive but no consumer requests triangle geometry
- **THEN** the cache performs no triangle decoding or material-data copy, and later queries can resolve those exact versions

#### Scenario: Concurrent frozen readers
- **WHEN** multiple frozen readers query the same retained mesh version
- **THEN** they share one immutable decoded result without duplicate decoding

### Requirement: Accepted feature submission notification
Renderer coordination SHALL notify participating features after a GPU submission is accepted. Rejected recordings/submissions and no-work frames SHALL NOT produce this notification. This callback SHALL carry generic sequence identity only and SHALL NOT imply GPU completion or change Graph semantics.

#### Scenario: Rejected submission
- **WHEN** encoding or submission rejects a proposed feature frame
- **THEN** the feature receives no accepted notification for that sequence and may retry from its previous committed state

### Requirement: Generic labelled buffer-copy profiling
The GPU profile SHALL expose an independent interval for each live buffer copy carrying an optional opaque profile label when profiling is enabled. Graph culling and resource lifetimes SHALL remain independent of profiling labels, and neither graph nor backends SHALL interpret GI-specific label strings.

#### Scenario: Culled and unlabelled copies
- **WHEN** a graph includes live labelled copies, unlabelled copies and dead labelled copies
- **THEN** only live labelled copies produce copy intervals, while actual copied bytes and culling remain unchanged

#### Scenario: Profiling disabled
- **WHEN** profiling is disabled for the frame context
- **THEN** labels do not create timestamp work and copy content and resource retirement behavior remain unchanged
