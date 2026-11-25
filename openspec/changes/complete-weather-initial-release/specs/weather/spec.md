## ADDED Requirements

### Requirement: Controls complete at simulation time boundaries
Weather SHALL validate elapsed arguments before controls and publish at most one snapshot per Advance. A valid control batch SHALL complete even if the subsequent elapsed increment exceeds the simulation time limit. The returned error SHALL identify the rejected increment and preserve the control candidate's time debt.

#### Scenario: Capacity-one seek recovery
- **WHEN** a running session with capacity one accepts a seek to the maximum legal time and advances with a positive delta
- **THEN** the seek completes exactly once and the time increment fails explicitly
- **AND** after consuming completion the caller can enqueue a pause or seek back to supported time
- **AND** invalid elapsed arguments leave queued commands and published state untouched

### Requirement: Created project weather startup
The standard game project template SHALL include Weather metadata, World and render modules under the Weather build switch and the precipitation bridge under its combined build switch.

#### Scenario: Development and shipping game configuration
- **WHEN** a project is created from the standard template and staged for either development or shipping
- **THEN** the selected Weather modules and their dependencies remain in the game's startup configuration
- **AND** the project's explicit configuration overrides retain precedence

### Requirement: Runnable physical environment tier
Weather SHALL provide opt-in atmosphere scattering, volumetric height fog and bounded volumetric cloud density, with validated sampling budgets and static/analytic defaults. Joint medium integration SHALL clip to opaque depth and SHALL support cameras below, inside and above the cloud layer without double-counting height fog or atmosphere.

#### Scenario: Cloud and fog crossing geometry
- **WHEN** geometry or a transparent sprite intersects enabled media
- **THEN** its camera segment receives consistent attenuation/scattering once and foreground opaque depth prevents clouds behind it from leaking through

#### Scenario: Continuous medium edits cross an interval sample boundary
- **WHEN** a small continuous cloud-layer edit changes the rounded sample allocation for an interval
- **THEN** existing sample positions remain continuous and the added final cell starts with vanishing width
- **AND** the bounded sample budget and shared opaque/transparent transport remain valid

#### Scenario: Infinite-ground reference depth
- **WHEN** a perspective reference scene writes opaque depth from an analytic ground-plane intersection
- **THEN** ground pixels receive attenuation for their actual camera distance and clouds behind the ground cannot overwrite them
- **AND** upward rays retain the sky while 1080p captures expose horizon quality at declared sample budgets

#### Scenario: Distant cloud integration precision
- **WHEN** a cloud layer occupies a small fraction of the maximum camera distance
- **THEN** sampling accounts for its estimated optical importance within the bounded ray budget
- **AND** a fully covered vertical reference layer matches its independently integrated density profile within the native acceptance tolerance

#### Scenario: Cloud-shadowed air sampling
- **WHEN** a patchy cloud layer shadows an optically visible atmosphere interval before the cloud
- **THEN** the bounded ray budget also accounts for variation in that interval
- **AND** the fixed native reference view satisfies its banding and nonzero-radiance checks without changing vacuum or fully covered-cloud allocation

#### Scenario: Elevated observer below the horizontal
- **WHEN** a physical-sky ray points below world horizontal but misses the planet
- **THEN** background selection uses sky rather than authored ground radiance
- **AND** planetary celestial occlusion does not depend on the finite medium integration distance

#### Scenario: Lighting reference separates exposure from illumination
- **WHEN** the native reference compares brightness across exposure and diffuse-fill settings
- **THEN** a neutral gray input verifies the expected display response and lit ground tracks evaluated sun/moon inputs
- **AND** declared reflectance patches and authored sky-fill assumptions accompany captures without changing diagnostic baselines or global defaults

### Requirement: Independent atmosphere-lit analytic height fog
Height fog SHALL retain renderer-independent SI parameters and an exponential density profile above and below its base height. The renderer SHALL compose analytic height fog independently of atmosphere/cloud planetary bounds, using physical atmospheric incident light. An explicit volumetric-fog selection SHALL retain sampled-medium behavior without selecting the model implicitly from noise strength.

#### Scenario: RefProj exponential fog input conversion
- **WHEN** UE centimeter/exp2 fog parameters are translated for the reference scene
- **THEN** density, scale height and base height yield the same camera-ray transmittance under the native meter/exp convention
- **AND** upward, downward and horizontal rays agree with an independent UE formula while very deep downward rays remain finite

#### Scenario: Height fog fills an unobstructed below-horizon view
- **WHEN** an unobstructed background ray hits the virtual planet boundary with analytic height fog enabled
- **THEN** atmosphere/cloud integration retains its boundary and scene fog continues to its configured maximum distance
- **AND** fog ambient illumination uses distant-sky incident radiance independently of the local below-ground sample position, with no invented boundary radiance

#### Scenario: Geometry and transparent depth remain finite
- **WHEN** opaque geometry or a transparent surface lies in front of the background
- **THEN** shared transport composes fog once for that surface's camera segment
- **AND** analytic height fog does not add extinction to the surface's direct-light path

#### Scenario: Height-fog directional lighting
- **WHEN** atmosphere-lit analytic fog is enabled
- **THEN** atmospheric ground-transmitted light supplies a normalized directional lobe with validated exponent and start-distance controls
- **AND** no incident lighting and zero explicit ambient fill produce no fog emission

#### Scenario: Analytic fog remains independent of cloud light lookup selection
- **WHEN** only analytic height-fog range changes across the cloud layer
- **THEN** cloud light lookup eligibility and surface-light transmission remain unchanged
- **AND** volumetric fog retains its own light-path extinction and distance limits

#### Scenario: Reconstruction below the fog base
- **WHEN** the camera segment reaches below the fog base
- **THEN** reconstruction depth tolerance accounts for the actual exponential density along that segment rather than treating base extinction as its maximum
- **AND** equivalent density profiles retain consistent thin-foreground transport on reference and runtime paths

### Requirement: Explicit day-cycle celestial ownership
Weather SHALL evaluate finite celestial directions and illumination from authored or committed time, and SHALL provide explicit sun/moon scene-light bindings without modifying authored light/transform data. Duplicate bindings SHALL fail explicitly.

#### Scenario: Day night and pause
- **WHEN** time advances from noon through sunset to night, then pauses or seeks
- **THEN** sky and bound directional light inputs use consistent evaluated time and bounded radiance
- **AND** changing or detaching a binding preserves authored lighting data

### Requirement: Production lighting and quality acceptance
The physical initial tier SHALL supply a declared celestial-to-surface lighting convention, renderer-derived diffuse sky illumination, and bounded incident atmospheric transmission. Weather simulation SHALL remain independent of exposure, camera motion and GPU resource policy.

#### Scenario: Production lighting follows the environment
- **WHEN** a production lit surface and participating medium consume the same day-cycle environment
- **THEN** their directional lighting uses compatible units and their sky contribution changes consistently from day to night
- **AND** native gray/exposure and finite-depth tests constrain the result

#### Scenario: Continuous camera and distance edits
- **WHEN** a camera moves through cloud boundaries or the medium distance changes continuously
- **THEN** the rendering avoids a hard far-cloud cutoff and stale per-view state
- **AND** optical-depth and opaque/Particle composition regressions remain valid

#### Scenario: Reproducible Windows delivery
- **WHEN** the selected initial quality tier is accepted
- **THEN** actual GPU timestamp distributions, memory evidence and the reflected editor authoring/save/reload workflow are recorded for the final implementation
- **AND** dependency limitations and unsupported platform tiers are explicit

#### Scenario: Persisted precipitation authoring
- **WHEN** rain or snow effects and their World bindings are edited, undone/redone, saved and cooked
- **THEN** a cold product load and repeated Play restarts use those saved effects with camera-relative precipitation
- **AND** the offline World cook loads the existing metadata owners and includes the ParticleEffect dependencies without starting a renderer/device

#### Scenario: Optional subsystem configuration in a sample World
- **WHEN** an inline sample omits a typed subsystem configuration
- **THEN** loading uses that subsystem's registered default, consistently with offline World cook
- **AND** an unavailable or mismatched default returns an explicit load error instead of asserting on a missing JSON object

#### Scenario: Editor capture waits for rendered frames
- **WHEN** a sample World is launched with a requested viewport capture and automatic exit
- **THEN** capture waits for the requested number of completed GPU frames and exit follows readback/write
- **AND** an unavailable capture reports a wall-clock timeout instead of declaring failure after a short CPU-loop count

### Requirement: Photometric celestial authoring
Weather SHALL expose explicit photometric sun/moon authoring through the existing reflected component, with validated enum boundaries and persisted units. Physical values SHALL feed medium and scene lighting consistently through render adapters; Weather core SHALL remain independent of camera exposure and rendering resources.

#### Scenario: Physical reference delivery
- **WHEN** a physical-lighting reference is captured
- **THEN** its declared lux, EV100, reflectance cards and roughness/metalness spheres use production lighting
- **AND** numerical checks and Windows backend captures distinguish completed physical contracts from remaining rendering approximations

### Requirement: Consistent packet-scoped environment evaluation
The render adaptor SHALL share one environment evaluation per World across celestial lights and environment outputs during packet extraction, without introducing renderer state into Weather core.

#### Scenario: Shared snapshot and next-packet refresh
- **WHEN** sun, moon and multiple views consume one World within a packet
- **THEN** they observe the same authored settings, weather snapshot and evaluation result, including errors or missing bindings
- **AND** the next packet refreshes the evaluation while submit retries reuse the already extracted packet

#### Scenario: Failed extraction preserves motion history
- **WHEN** extraction fails or its provider is removed before the scope ends
- **THEN** owned extraction state is released safely and incomplete environment output does not advance source motion history

### Requirement: Atomic Weather authoring and packaged shader delivery
Weather component edits and JSON loads SHALL validate candidates before replacing valid state. Attached celestial bindings SHALL preserve one sun and one moon per World. Project resource discovery SHALL include the Weather shader inventory for development source staging and cooked product delivery.

#### Scenario: Rejected precipitation or celestial edit
- **WHEN** a reflected edit supplies invalid precipitation values or conflicts with another attached celestial role
- **THEN** the edit fails without changing live settings, bindings, dirty state or undo/redo stacks
- **AND** later legal edits remain undoable and redoable

#### Scenario: Failed component JSON load
- **WHEN** Environment, Precipitation or Celestial component loading encounters invalid values or an attached role conflict
- **THEN** loading reports an explicit error and preserves the component's prior valid data

#### Scenario: Project weather shader cook and staging
- **WHEN** a project discovers, cooks and stages its default engine shader inventories
- **THEN** Weather VSMain, FSMain, FSIntegrate and FSResolve are requested for each selected backend
- **AND** development staging includes their source while shipping staging retains resolvable products without development shader sources
- **AND** the sample default World is identified relative to the asset root and remains selected in both staged startup configurations

#### Scenario: Precipitation particle authoring with an optional numeric bound
- **WHEN** a reflected numeric property such as Particle rateScale declares only a minimum, only a maximum, or only a step
- **THEN** editing enforces the declared constraints without inventing the missing bound
- **AND** unchanged scalar numeric confirmation preserves values, dirty state and undo/redo history, while accepted changes remain undoable and redoable
- **AND** only a valid finite two-sided interval selects a slider; invalid numeric metadata, non-finite input or unrepresentable constrained values fail before mutation
