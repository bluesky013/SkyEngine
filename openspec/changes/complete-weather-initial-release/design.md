## Context

The selected scope is a runnable initial Weather release: sky, atmosphere, height fog, volumetric
fog/clouds, precipitation and celestial lighting, integrated with existing World, editor and
Windows rendering paths. The user requires an engine subsystem, physical lighting, a core that
survives renderer refactoring, and measured cost/quality comparison against UE. This comparison
supersedes the earlier 2–3 ms target. Regional weather and networking are outside this release.

This document records final architectural choices. The maintained implementation contracts are
in the [Weather design](../../../docs/features/weather-system-design.md) and
[Aurora environment design](../../../docs/aurora/environment-rendering-design.md). Iteration-specific
test results, captures and measurements remain in [verification.md](verification.md), with delivery
state in [tasks.md](tasks.md); they are not duplicated as a design timeline here.

## Decisions

1. **Keep the subsystem in `engine/weather`.** Core values, interfaces and pure evaluators link
   only Core through `Weather.Interface`; concrete simulation is a separate `Weather` target.
   Assets, World integration, rendering and Particle adapters have separate targets. Adapters
   belong to `engine/weather/adaptor`, not a plugin or a renderer-owned simulation module.
   Generic optical contracts and lighting resources remain in existing Aurora targets.

2. **Publish values across integration boundaries.** A World session advances at pre-actor fixed
   steps and atomically publishes owning snapshots. Generation/revision/clock stamps identify
   replacement and discontinuity. Render extraction pins a snapshot per World and produces
   copied packets; render code never retains a live World/session pointer. Headless simulation
   and static authored rendering are both supported.

3. **Use one environment authority and existing authoring infrastructure.** A Weather environment
   component supplies authored settings with explicit optional simulation bindings. Required-source
   failure is distinct from authored fallback. Reflected configuration/inspectors provide undo,
   validation and persistence. Metadata has one owner per type; no separate hand-built Weather
   settings editor or empty builder/editor target is added.

4. **Reuse Particle for precipitation.** Weather implements Particle-owned rate, exposure, wind,
   pause and source-identity inputs. Camera-relative precipitation uses independent WORLD-space
   view storage under one World budget. Weather does not own a duplicate emitter schema or
   particle renderer. Shelter/collision and persistent surface accumulation remain extensions.

5. **Use explicit physical units through the display pipeline.** Physical directional and
   celestial lights use lux, punctual lights use candela, and HDR radiance uses a shared numerical
   scale. EV100/lens transmission, tone mapping and one sRGB conversion remain camera/render
   responsibilities. Legacy relative units and serialized exposure defaults remain compatible;
   the physical sample explicitly selects its calibration settings.

6. **Share medium transport and illumination.** Co-located air/fog/cloud source and extinction
   integrate into RGB scattering/transmittance. Aurora generates atmospheric transmission and
   approximate multiple-scattering incident LUTs, shared below-cloud column transmission, and
   diffuse/specular sky IBL. Air, volumetric fog and clouds sample the local incident field;
   analytic height fog samples distant-sky incident light at 6 km. Weather
   composes after opaque and before medium-aware Particle, exposure and display conversion.

7. **Separate spatial quality from physics.** Runtime evaluates quarter-width/height transport
   with compatible-depth reconstruction and exact fallbacks; reference mode performs full-
   resolution direct view integration. The MS setting applies to both. LUT reuse has explicit
   domain/precision checks, and whole cloud columns never substitute for arbitrary partial
   heterogeneous paths. GPU transport uses FP32; offline FP64 validation does not impose a
   device feature or change existing CPU double-precision clocks.

8. **Retain renderer lifetime ownership.** FrameGraph resources and extension retirement remain
   in Aurora. Typed production pass declarations and cooked shader resources avoid duplicate
   binding layouts. Atmospheric transmission/incident and cloud-scattering LUTs use exact-key
   renderer-owned LRU caches (by default four entries per producer); DFG defaults to one device-local entry.
   Graph imports use accepted submission state, and frozen graphs retain all image/tracking
   owners through retirement. Persistent-cache producer reuse stores only the graph ID across calls.
   Cloud columns share identical inputs within one graph; probes/transport remain per-view/per-frame.

9. **Reuse packet evaluation without introducing core state.** The render adaptor shares a
   packet-scoped evaluator across celestial lights and environment output. It freezes successful,
   failed and absent World bindings, releases them before submit retries, and preserves source-owned
   motion history. Shader code decodes the unchanged 16-vector ABI into named fields without
   changing physics, units, precision or arithmetic order.

## Trade-offs and acceptance boundaries

The spatial path reduces view work while retaining a direct fallback, but nested light sampling,
probe generation and per-view resource regeneration remain expensive. Performance acceptance now
compares complete warm Release/standalone GPU cost against UE under matched conditions, including
lighting resources, probes, composition and precipitation. This supersedes the earlier 2–3 ms hard
target. Renderer-only reuse and temporal work must preserve physical and core-decoupling contracts.

Atmospheric MS uses an isotropic local closure with black ground and no coupled cloud feedback.
Cloud higher-order scattering uses a locally homogeneous hemisphere closure with residual-energy
normalization; independent DOM validation exposes up to 10.574 percentage points of R/T
distribution error in the tested cases. Shadowed mean-ground reflection is a separate single
contribution; coupled ground/cloud GI is not implemented. Exposure or authored ambient fill
must not conceal these limits. Arbitrary
transparency, opaque-mesh shadows in volumes and local punctual volume lights are also outside
the current integration.

The cloud residual now has a positive, ring-normalized azimuthal response derived from an
approximate scattering-order moment; it preserves the hemisphere energy budget while reducing
back-view over-brightness. It does not repair thick-slab transmission error. The opt-in calibrated
display curve uses the reference's fixed AP1 colour chain, validated against captured UE LUT
anchors; the rejected equal-luminance gamut contraction is removed. Both changes belong to
Aurora shaders; Weather core and physical exposure remain
independent. Derivations and sampled accuracy limits are in the environment rendering design.

The latest atmospheric MS work passes independent-reference and limiting-case checks. The combined
Windows regression and unchanged cleanup captures pass. Release pass profiles, the Windows motion/
update matrix and UE comparisons with calibrated physical inputs are recorded. Cloud density fields,
scene GI and quality policies still differ, so these comparisons do not certify visual or performance
parity. Earlier successful matrices retain their original revision scope. See the maintained
[follow-up backlog](../../../docs/features/weather-system-design.md#current-follow-up-backlog)
and [render acceptance contract](../../../docs/aurora/environment-rendering-design.md#performance-and-acceptance).

## Project delivery and atomic component mutation

Project shader discovery includes the Weather resource inventory alongside Aurora and Particle.
Its requests and development/shipping staging are tested through the Python project pipeline;
CMake resource deployment alone is not evidence for project delivery.
The sample defaultScene uses an asset-root-relative reference, shared by product lookup and
packaging roots; the editor's broader --world path handling does not change that descriptor contract.

Precipitation edits validate complete candidates. All three Weather component JSON readers decode
temporary data before committing; celestial role changes also check the attached registry, excluding
the component itself. A rejected edit preserves valid state and existing bindings. Cross-actor role
uniqueness remains an attachment/edit contract, not an offline World instantiation requirement.

ComponentFactory extends its existing persistence registration with an optional pure-data validator.
WorldAsset validation first verifies the registered schema, then decodes a temporary data object for
that validator. Metadata-only registrations take precedence when they provide a validator; otherwise
the component metadata registration supplies it. Cook, capture, save and binary load reuse this path
without constructing components or Worlds. Weather registers its existing Environment/Precipitation
validators; Framework gains no Weather dependency. Components without validators retain structural
validation without additional object construction. Physical transport and Weather core are unchanged.

## Optional numeric authoring bounds

The generic editor preserves independent minimum, maximum and step metadata. Missing bounds
do not imply zero or one; only a valid finite two-sided interval selects a slider. Quantization
uses the declared minimum as its origin, or zero without a minimum. Invalid metadata and
non-finite input or unrepresentable constrained values fail before mutation. Preferences persistence validates
only declared bounds and does not quantize stored values.

Scalar text confirmation skips commands when the validated typed value is unchanged, preserving
dirty state and redo history. Real Particle rateScale authoring covers the original min-only
case, alongside generic widget and core tests. This repairs the shared editor path without
Particle-specific controls or changes to physical lighting, Weather core or renderer quality.

## Shared contracts and renderer quality

Weather publishes its own domain limits; Particle publishes rate, advection, view and spawn-region
capabilities. The Weather-to-Particle adaptor validates the complete consumer batch. A valid Weather
wind may exceed Particle capabilities: this remains an explicit atomic error, never a velocity clamp.
Weather core does not include Particle or Aurora. Its cosmetic cloud-motion period remains a core
contract, with compatibility against Aurora's shader period checked at the render boundary.

Aurora's SceneMediumLayout.h owns the sixteen-vector slot names and exported shader constants.
Shared pass declarations reference that count; the exporter accepts a restricted uint32 literal
grammar and resolves imports only from declared resource dependencies. Engine inventories are
discovered from top-level engine/*/resources.json by both CMake and project packaging. Host extension
IDs are named in Aurora, and the host supplies the same ShaderResources context to scene and extension
features. A context cannot be silently replaced within one render session; frozen feature owners
retain their resource context through retirement.

SceneEnvironmentQuality belongs to Aurora Pipeline and is copied at feature construction. Its
defaults retain the existing LUT/probe dimensions, sample counts, cache capacities and quarter-linear
transport resolution. Cache use and transport resolution are independent; referenceMedium still
forces uncached full-resolution transport. Invalid quality is rejected before registration or prepare.
Changing quality requires replacing the scene feature, not mutating Weather state or persisted data.
No per-setting editor UI or additional target is introduced.

Persistent cache matching includes the image storage descriptor and producer sample settings; the
atmospheric incident key also includes the transmission LUT dimensions and samples it consumes.
Per-graph cloud-column reuse includes dimensions. Cache capacity changes do not change light units,
and eviction retains accepted-submission and frozen-graph lifetime rules. Reconstruction tolerances
are passed in the typed Environment declaration. Fixed quadrature coefficients, colour matrices,
GGX floors and optical-domain constants remain named numerical/model contracts, not quality sliders.

## Boundary corrections after independent review

The game template carries the same optional Weather module declarations as the engine startup
configuration. Project overrides retain precedence. Delivery validation starts with the real create
command so the template's own configuration participates in development and shipping staging.

AssetDataBase parses assets.db into unpublished candidates. Directory planning obtains fresh manifest
snapshots under the existing writable-directory locks. Authoritative identities precede cached UUIDs,
and matching cache records preserve their names, dependencies and legacy mount resolution. Planning
lock failure precedes publication. Existing directory-level repair and partial-success rules continue
to govern malformed directories and manifest write failures.

Framework exposes a read-only component removal check. Actor runs it before detachment, and Weather's
render adaptor rejects removal of a directional light required by a surviving celestial binding.
Removal failures propagate through editor commands and replication callers. Full actor teardown
continues to release every component. Weather core remains independent of Framework and Aurora.

Aurora preserves the content intervals already computed by graph analysis and transfers them through
compiled plans into accepted/completed resource snapshots. This extends the earlier layout-only
tracking contract for persistent image imports. Initialization comes from known valid texel coverage.
Submission failure preserves prior coverage, and discard removes only the affected range. External
resources with unspecified content retain their explicit import declarations. Layout and content
remain distinct. ResourceUploader owns residency publication, and existing queue synchronization
orders GPU accesses.

Physical sky mode uses scattering and celestial disks even when atmosphere density reaches zero.
The authored gradient remains in the zero-step compatibility path. The native vacuum regression
checks visible sky and Lit surface illumination, while cloud transmission tests sample transport
directly so background colour cannot mask their assertions.

Weather Advance prepares controls before a separate time candidate and commits at most one snapshot.
Valid controls complete even when the elapsed increment exceeds the time limit. The returned status
then reports the rejected time increment, while completed controls and their debt semantics remain
visible. Invalid elapsed arguments still fail before control application. Capacity-one recovery
requires draining the completed command before enqueueing another command.
