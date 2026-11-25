## ADDED Requirements

### Requirement: Shared finite-distance medium transport
Aurora SHALL validate renderer-neutral medium inputs and expose the same radiance/transmittance convention to environment and transparent consumers without linking Weather. Unsupported or invalid descriptions SHALL fail before frame publication.

#### Scenario: Consistent transparent response
- **WHEN** alpha, premultiplied or additive sprites lie within a described medium
- **THEN** attenuation uses their own depth and blend-specific scattering avoids adding medium radiance twice

### Requirement: Explicit scene light input provider
The scene extraction owner SHALL define an optional light override interface. Overrides SHALL be frozen into scene packets, validated, and SHALL NOT mutate authored components or create a second render submission owner.

#### Scenario: Missing or invalid light override
- **WHEN** no override is bound or a provider returns invalid data
- **THEN** authored lighting is preserved for the former and extraction reports an explicit error for the latter

#### Scenario: Invalid live authoring retains valid state
- **WHEN** an existing light override or environment exposure becomes invalid
- **THEN** extraction reports the error and retains the last valid state of that World/component
- **AND** component removal or World replacement clears retained environment settings, while image UUIDs are resolved against current resource versions

### Requirement: Explicit physical surface lighting and exposure
Aurora SHALL support explicit photometric light units and EV100 exposure alongside declared legacy modes. Physical direct lighting SHALL evaluate a dielectric/metallic microfacet BRDF with its diffuse normalization exactly once and inverse-square punctual attenuation. Invalid unit modes and nonfinite values SHALL fail before publication.

#### Scenario: Physical illumination and exposure remain independent
- **WHEN** a physical light's intensity doubles and EV100 increases by one
- **THEN** the linear display input remains equal within numerical tolerance
- **AND** changing exposure does not mutate weather state, material reflectance or light intensity

#### Scenario: Legacy asset decoding
- **WHEN** a light or view omits newly introduced unit/mode fields
- **THEN** its explicitly documented legacy mode is selected without reinterpreting stored values as lux or EV100

#### Scenario: Solar radiance exceeds half-float range
- **WHEN** an HDR view with relative or EV100 exposure contains a physical solar disk above the half-float maximum
- **THEN** scene HDR and physical probes preserve the value in supported single-sample RGBA32F attachments through sampling and tone mapping
- **AND** graph copy ranges and transient budgets account for sixteen bytes per texel, with unsupported device capabilities rejected explicitly

#### Scenario: Optional FP32 operations
- **WHEN** a live draw blends into FP32 color or filters an FP32 sampled image
- **THEN** the native compiler checks the actual operation's format capability before allocating frame resources
- **AND** unsupported filtering or blending fails explicitly without treating image creation support as sufficient

### Requirement: Explicit compatible exposure and display transform
Aurora SHALL own lens transmittance and the display transform independently of Weather. EV100 SHALL apply linear gain `PHYSICAL_LUMINANCE_SCALE * q / (0.78 * 2^EV100)`, with q in [0.01,1]. Relative exposure SHALL remain independent of q. Existing content SHALL default to q=0.65 and Reinhard; ACES fitted SHALL be opt-in and SHALL require HDR without a hidden exposure bias.

An opt-in calibrated filmic mode SHALL map exposed neutral 0.18 to display-linear 0.18 without modifying physical HDR, EV100 or lens gain. It SHALL require HDR, preserve existing serialized tone-mode values, reject END/out-of-range values transactionally, and use the existing single SDR encoding path. Neutral brightness calibration SHALL NOT imply UE color-grading or scene-GI parity.

#### Scenario: Calibrated neutral display anchors
- **WHEN** calibrated filmic maps exposed neutral inputs 0.05, 0.18, 0.3, 1 and 3 to SDR
- **THEN** the sRGB8 output is approximately 44, 118, 157, 221 and 245
- **AND** black remains black and extreme finite HDR remains bounded
- **AND** UNORM shader encoding and sRGB attachment encoding agree without double encoding.

#### Scenario: Reused component loads older content
- **WHEN** an already edited environment component loads JSON without the new display fields
- **THEN** omitted fields restore compatibility defaults instead of retaining edited values
- **AND** malformed input does not publish partially loaded component data

#### Scenario: Saturated calibrated highlights
- **WHEN** calibrated filmic processes a saturated linear Rec.709 colour across exposure
- **THEN** it applies the documented fixed AP1 film colour chain and is checked against independent colour anchors from the UE reference LUT
- **AND** orange, RGB primaries, cyan and magenta are verified alongside neutral anchors and single SDR encoding
- **AND** no per-material colour correction or hidden exposure gain is introduced

#### Scenario: Lens convention preserves exposure reciprocity
- **WHEN** q changes from 0.65 to 0.78 at fixed EV100
- **THEN** the pre-transform linear signal increases by 1.2
- **AND** increasing EV100 by `log2(1.2)` restores the original output without changing light or weather state

#### Scenario: One display encoding across output formats
- **WHEN** ACES fitted maps exposed linear Rec.709 neutral inputs 0.01, 0.18, 1 and 10 to an SDR output
- **THEN** independent sRGB8 reference values are 3, 91, 206 and 252 within rounding tolerance
- **AND** UNORM shader encoding and sRGB hardware encoding each apply the transfer exactly once
- **AND** offscreen readback retains the actual RGBA8 UNORM or sRGB format while returning its encoded bytes

### Requirement: Renderer-owned dynamic sky surface illumination
For a physical medium without an authored IBL override, the scene renderer SHALL derive directional diffuse and roughness-dependent specular environment lighting from frozen per-view sky data. Celestial disks SHALL NOT be counted both in the probe and direct lights; cloud optical depth SHALL attenuate directional surface light.

#### Scenario: Cloud changes reach opaque surfaces
- **WHEN** cloud optical thickness changes above a lit surface
- **THEN** direct surface transmission and sky reflection respond through the production material path
- **AND** sampling remains bounded and does not add renderer dependencies to Weather core

#### Scenario: Multiple view probe ownership
- **WHEN** views use different environments or one view is removed while frames remain in flight
- **THEN** each view retains its own frozen sky resources until normal graph retirement without stale reuse

#### Scenario: Authored specular lighting without Weather
- **WHEN** an authored specular environment is available without a usable authored BRDF integration texture
- **THEN** the renderer generates the missing DFG independently of Weather and bounds finite-sample white-conductor energy
- **AND** an available explicitly authored integration texture takes precedence

### Requirement: Renderer-owned bounded medium optimization
The runtime medium path SHALL share atmospheric transmission lookup between renderer consumers and reconstruct reduced-resolution scattering and RGB transmission against scene depth. The renderer SHALL retain a selectable direct-integration reference without exposing renderer cache policy to Weather core or its persisted state.

#### Scenario: Physical composition at depth discontinuities
- **WHEN** low-resolution medium samples disagree with a foreground object's depth
- **THEN** reconstruction rejects incompatible samples and uses direct integration when no compatible sample exists
- **AND** colored transmission multiplies scene radiance before scattering is added, while solar/lunar disks retain full output resolution and physical normalization

#### Scenario: Fresh per-view lookup ownership
- **WHEN** camera, viewport extent or physical coefficients change
- **THEN** the next frame uses images derived from that frame's frozen inputs and each view's own graph resources
- **AND** graph handles are never reused as persistent history across frames or device epochs

#### Scenario: Paired weather cost measurement
- **WHEN** runtime weather performance is compared against UE
- **THEN** weather-on/off pairs retain identical camera, ordinary lights, material versions, physical exposure and HDR format
- **AND** reported increment percentiles are computed from per-pair GPU-time differences, include all weather consumers and are accompanied by fixed-exposure reference comparisons
- **AND** matched hardware, resolution, quality settings, cache update frequency and asynchronous queue overlap are recorded, with steady and invalidation frames evaluated separately

### Requirement: Shared atmospheric multiple-scattering illumination
Aurora SHALL derive a per-view clear-air incident-radiance lookup for unit directional illumination, independently of exposure and the direct-integration reference switch. Sky and participating-media consumers SHALL scale it by current sun/moon illumination and local scattering coefficients. The isotropic closure SHALL use a black ground and be limited to the atmosphere's height domain; it SHALL NOT claim ground bounce or cloud occlusion of the incident field.

#### Scenario: One incident source across consumers
- **WHEN** atmospheric multiple scattering is enabled
- **THEN** air receives the higher-order incident contribution and fog, cloud and particle transport replace the legacy CPU sky fill with that same incident field
- **AND** the lookup changes scattering without changing extinction or multiplying illumination twice

#### Scenario: Bounded unlit and out-of-domain response
- **WHEN** the medium has no scattering, both celestial beams are zero, or a sample lies outside the atmosphere
- **THEN** the new incident contribution is zero
- **AND** disabling the feature preserves the legacy sky-fill path for explicit comparison

#### Scenario: Independent numerical reference
- **WHEN** the lookup is validated
- **THEN** unit-beam, density, height, light-swap and thin-medium cases are compared against an independent numerical reference
- **AND** offline double precision does not introduce a double-precision GPU or runtime dependency

### Requirement: Renderer-owned cloud higher-order and ground illumination
Aurora SHALL expose per-view cloud multiple scattering and linear mean-ground albedo independently of exposure, atmospheric multiple scattering and spatial-quality policy. Higher-order cloud illumination SHALL retain real extinction and single scattering, use a documented local hemisphere approximation, and report its independent angular-transport error separately from LUT precision. Weather core SHALL NOT depend on these renderer controls or resources.

#### Scenario: Sun-relative cloud higher-order direction
- **WHEN** the hemisphere approximation redistributes its residual source by light/view azimuth
- **THEN** the angular factor is positive, finite, has mean one around each zenith ring, and becomes one for isotropic scattering or a pole
- **AND** visible media and sky probes share it without changing extinction, direct illumination, ground reflection or exposure
- **AND** independent angular transport error remains documented separately from preservation of the hemisphere energy budget

#### Scenario: Non-scattering and thin cloud limits
- **WHEN** effective cloud albedo, local cloud density or illumination is zero
- **THEN** the new higher-order cloud source is zero without modifying transmission
- **AND** finite-ray thin-density validation checks that the added source starts beyond single scattering

#### Scenario: Shadowed mean-ground contribution
- **WHEN** mean-ground albedo is nonzero
- **THEN** sun and moon illuminate the ground with their own positive surface cosine and atmosphere/fog/cloud visibility
- **AND** ground-to-cloud transport applies return attenuation, the phase-weighted hemisphere response and Lambert normalization exactly once
- **AND** black ground produces zero contribution and disabling cloud higher-order scattering does not implicitly disable ground reflection

#### Scenario: Thick and ground-crossing cloud columns
- **WHEN** a cloud crosses the ground or its optical thickness exceeds a transmission exponent cutoff
- **THEN** column integration excludes underground medium and retains actual upper/lower optical depths for the layer solution
- **AND** the normalization lookup's validated domain and its boundary extension are documented without claiming strict energy accuracy outside that domain

#### Scenario: Physical model and implementation validation
- **WHEN** the closure and lookup are accepted
- **THEN** independent slab references quantify reflection, transmission and absorption errors, while native numerical probes verify the shader implementation and resource plumbing
- **AND** steady and regeneration costs include the cloud-scattering lookup rather than hiding its work outside the weather total

### Requirement: Renderer-owned invariant lighting cache
Aurora SHALL reuse invariant atmospheric transmission, atmospheric incident, cloud scattering and DFG contents using bounded renderer-owned storage and exact producer inputs. Cache ownership SHALL preserve physical light units and remain outside Weather core.

#### Scenario: Accepted initialization and safe retirement
- **WHEN** a cached image is imported into a new frame graph
- **THEN** the graph receives fresh handles and retains its image and tracking owner through retirement
- **AND** only accepted submission publishes cross-frame initialization; failed or discarded initialization leaves new contents uninitialized without invalidating previously accepted entries
- **AND** eviction does not release an in-flight resource prematurely

#### Scenario: Exact invalidation and multi-view reuse
- **WHEN** producer inputs match a resident entry initialized by an accepted submission or scheduled for initialization in the same graph
- **THEN** invariant LUTs and DFG are not regenerated
- **AND** edits to actual producer inputs rebuild the affected lookups without quantizing physical parameters
- **AND** cloud columns share matching inputs within one graph while continuously changing view/flow keys remain transient across frames

#### Scenario: Persistent image contents after discard
- **WHEN** accepted work discards a previously defined image range
- **THEN** a later graph import preserves only the surviving valid texel ranges
- **AND** LOAD, sampling and export reject undefined ranges before execution
- **AND** failed encoding, rejected submission and unsubmitted cancellation preserve the prior accepted contents

### Requirement: Physical sky boundary continuity
Physical sky mode SHALL retain its boundary conditions as atmospheric coefficients reach zero. Authored gradient backgrounds SHALL belong to the zero-step compatibility mode.

#### Scenario: Vacuum background and environment lighting
- **WHEN** physical mode has zero medium density and zero illumination
- **THEN** the visible sky and generated environment illumination are zero regardless of authored gradient colours
- **AND** enabling celestial lights can display their direct disks while generated IBL continues to exclude those disks
- **AND** switching explicitly to compatibility mode restores the authored gradient

### Requirement: Validated renderer-owned environment quality
Aurora SHALL own immutable per-feature environment quality, including lookup/probe dimensions, integration samples, cache capacities and medium reconstruction settings. Defaults SHALL preserve the existing physical model and precision. Invalid settings SHALL fail before registration or preparation, without replacing valid packet state.

#### Scenario: Independent lookup and resolution policy
- **WHEN** the host disables cached lighting while selecting reduced-resolution transport, or enables cached lighting with full-resolution transport
- **THEN** the two choices are honored independently
- **AND** referenceMedium overrides both to direct full-resolution transport without mutating Weather state

#### Scenario: Quality-safe cached resources
- **WHEN** a producer's sample settings or image dimensions differ
- **THEN** cache matching includes those settings, the complete storage descriptor and relevant upstream lookup settings
- **AND** changing per-feature quality requires feature replacement with normal resource retirement

### Requirement: Shared medium layout and shader context
Aurora SHALL own medium slot/count constants consumed by both CPU packing and exported shader declarations. Render extension sources SHALL consume the host's shader context instead of resolving a global platform bundle.

#### Scenario: Resource context cannot drift within a host session
- **WHEN** an extension source receives a missing or different shader context for its active host
- **THEN** it reports an explicit error and preserves its valid feature and frozen resource owners
- **AND** a different host receives its own feature with that host's context
