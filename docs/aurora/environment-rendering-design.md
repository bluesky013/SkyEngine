---
title: "Aurora Environment Rendering Design"
description: "Current physical atmosphere, fog and cloud transport, lighting resources, display pipeline and performance contract."
module: "aurora"
updated: "2026-11-17"
---

## Ownership and scope

Weather is an engine subsystem, not a plugin. Its CPU state and pure evaluation depend only on
Core. The [Weather design](../features/weather-system-design.md#module-ownership-and-dependencies)
owns simulation, World lifecycle, authoring and precipitation integration. This document owns
the rendering contract and records implemented behavior rather than a second delivery timeline.

Aurora Core defines generic medium/lighting values and shared transport helpers. Aurora Pipeline's
`SceneEnvironmentRenderer` generates atmosphere/cloud lighting lookups and sky IBL; its scene
feature routes resources to opaque materials, Weather and Particle. `Weather.Render.Static` owns
the Weather background and medium-composition extension. World discovery and frozen payload
assembly belong to `engine/weather/adaptor/render`. Aurora does not depend on Weather simulation.

`physical.steps == 0` retains the authored gradient sky, procedural cloud layer and analytic fog
compatibility path. Nonzero steps enable physical spherical atmosphere/cloud transport and
atmosphere-lit analytic height fog. `physical.volumetricFog` explicitly selects sampled fog,
including its noise/albedo/phase controls. A single view uses a common medium description across sky,
opaque lighting, environment probes and participating Particle sprites.

Physical mode retains its boundary conditions at zero atmosphere density. Its visible background
contains transported scattering and celestial disks. The authored gradient belongs to the zero-step
compatibility path. With no medium or illumination, both the physical sky background and generated
IBL are black. Density approaching zero cannot switch the view back to an authored gradient.

## Units, coordinates and display

World positions and path distances are metres, Y is up, and the planet centre is `(0, -R, 0)`.
Air/cloud altitude is radial distance from the spherical surface; exponential height fog uses
world Y. Ground visibility uses actual ray/planet intersection. A negative world-Y ray from a
high camera is not automatically below the planetary horizon.

| Quantity | Contract |
|---|---|
| Extinction / scattering coefficients | 1/m; absorption contributes to extinction but not scattering |
| Density scale heights / cloud thickness | Metres |
| Albedo / coverage | Dimensionless fractions |
| Sun/moon input | Beam illuminance before atmospheric attenuation; physical mode uses lux with unit-luminance RGB chromaticity |
| Directional / point / spot lights | Explicit lux / candela modes; legacy relative mode remains available |
| Scene-linear physical radiance | Numerical scale of 10,000 cd/m² per unit, shared by surfaces, sky, media and IBL |
| Wind | World-space m/s; cloud offsets are periodic cosmetic coordinates |

Direct celestial disk radiance divides beam illuminance by the disk's projected solid angle.
Surface Lambert diffuse divides irradiance by π once. Production Lit uses GGX, Smith visibility
and Schlick Fresnel, with inverse-square attenuation for physical punctual lights. An environment
texture and a direct light must not both contribute the same unresolved solar/lunar disk.

HDR scene radiance is exposed before tone mapping. With physical EV100 and lens transmission `q`,
the scene-linear multiplier is:

```text
gain = 10000 * q / (0.78 * 2^EV100)
```

Relative exposure remains a separate compatibility mode. Old serialized settings retain their
Reinhard and `q = 0.65` defaults; the editor sample explicitly uses `q = 0.78`, EV100 14 and a
120,000 lux noon sun. The native fixed calibration uses EV100 15. Missing fields retain their
documented compatibility defaults.
Exposure is camera policy, not a Weather simulation channel or an artistic correction to
incorrect light units.

The selectable filmic curve is the Stephen Hill/BakingLab ACES fit with its input/output colour
matrices and no hidden exposure bias. It is not an exact implementation of UE's entire colour
pipeline. Tone mapping produces display-linear Rec.709, followed by exactly one sRGB conversion:
the shader encodes UNORM outputs and the attachment encodes SRGB outputs. Sending linear values
directly to a UNORM display or encoding twice is a pipeline error.

Physical HDR targets, sky radiance/probes and reduced-resolution RGB transport use RGBA32F where
required: the finite solar disk can exceed FP16 even with the radiance scale above. GPU transport
arithmetic remains FP32. The new FP64 atmospheric integration is an offline independent reference,
not a GPU capability requirement; existing CPU double-precision clocks remain unchanged. Required
format operations are checked explicitly.

## Transport and composition

For a segment, the common representation is RGB in-scattering `S` and RGB transmittance `T`:

```text
Lout = S + T * Lin
T = exp(-integral(extinction, distance))
```

Air, sampled volumetric fog and cloud extinction/source terms are summed before integration
to preserve overlap and coloured transmission. Analytic height fog instead uses the independent
scene composition described below. Both fog modes use exponential density above and below base
height; only volumetric fog applies procedural noise. Its maximum distance cuts the fog
contribution, while cloud and atmosphere boundaries remain spherical.

The sampled depth/planet-clipped volume path is split at cloud-shell intersections and, when
volumetric fog is enabled, its distance limit into at most six nonempty intervals; atmospheric
density is masked at each sample's altitude.
Cloud cells are uniformly spaced; clear-air cells use quadratic distance spacing. A fractional
per-interval budget avoids abrupt sample-location changes. `steps` is a quality budget, not an
exact total ray count: interval minimums can add work. Light paths have their own budget, and
cell footprints filter procedural cloud noise. The reference path still has finite
sampling error; it is not an analytic truth for arbitrary heterogeneous density.

The frame order is:

```text
T / atmospheric MS / cloud-column / cloud-scattering lookups -> sky IBL
-> opaque lighting -> Weather transport/composition -> Particle -> exposure/tonemap -> display
```

Weather performs ordered destination multiplication by RGB `T`, then adds `S` and the background.
This avoids colour-attachment feedback and avoids replacing coloured transmission with a scalar
alpha. Particle alpha and premultiplied sprites evaluate medium transport to their own depth;
additive sprites apply transmission without adding another copy of path scattering. Arbitrary
transparent/refractive materials are not automatically covered by this integration.

## Lighting resources and reuse

The table gives the defaults of Aurora Pipeline's `SceneEnvironmentQuality`, copied at scene-feature
construction. Hosts may supply validated dimensions, integration counts, cache capacities and medium
reconstruction settings to `RegisterScenePass` or `CreateSceneRenderFeature`. Quality changes replace
the feature through normal retirement; they do not mutate Weather settings. Graph handles remain
frame-local even when their backing images are cached.

| Resource | Current representation and consumer |
|---|---|
| Atmospheric transmission | 256 × 64 RGBA16F optical-depth LUT; opaque light paths, media, MS and sky probes |
| Atmospheric incident/MS | 32 × 32 RGBA32F unit incident-radiance response indexed by altitude and light zenith; air, fog, cloud and probes |
| Cloud column | 256 × 256 RGBA16F; sun/moon full-column optical depth plus conservative sampling metadata; valid below-cloud light paths |
| Cloud scattering | 64 × 64 RGBA32F; RGB residual-energy normalization K and phase-weighted hemisphere transmission H; row zero stores hemisphere retention |
| Weather transport | Quarter width and quarter height, rounded up; separate RGBA32F `S` and `T` with depth/background guides |
| Raw sky radiance | 128 × 64, with celestial disks excluded |
| Diffuse sky | 32 × 16, 64 integration directions |
| Rough specular sky | Six mips from 128 × 64 to 4 × 2, 64 directions per filtered sample |
| BRDF integration | 64 × 64 DFG, 128 samples |

Inactive lighting lookups receive explicit 1 × 1 initialized resources. The scene renderer owns
by default up to four exact parameter variants each of atmospheric transmission, atmospheric incident
and cloud scattering, plus one DFG. LRU eviction drops the renderer's owner; frozen graphs retain
image/tracking owners until their work retires. Each graph imports the image anew. Initialization
becomes reusable only after an accepted submission, using the graphics queue's tracked boundary
state; recording, graph construction or export alone does not publish cross-frame readiness.

Transmission keys contain air coefficients, density scale heights, planetary dimensions and integration
sample count. Matching also checks the complete image storage descriptor. Incident keys include
light-step count for thin-layer fallback, their own samples, and upstream transmission dimensions and
samples. Cloud-scattering keys contain
anisotropy, RGB scattering albedo and the multiple-scattering switch. Sun intensity/direction,
camera position, fog and exposure do not invalidate these unit-response LUTs. DFG is device-local
and keyed by its integration samples and storage descriptor, independently of scene parameters.
No physical parameter is quantized for cache hits.

Cloud columns share only within the same graph when their full producer inputs match, including
camera origin, wind offset, light directions and dimensions. They remain transient across frames to avoid
creating persistent images for continuously moving keys. Raw/diffuse/specular sky probes and
view transport still rebuild per view. No temporal history, froxel volume or persistent sky-view
cache is implemented.

`SceneMediumLayout.h` owns the slot names, vector count and shared shader constants. Exported pass
declarations and `MediumParameters.slang` consume the same constants; the latter remains the sole
decoder. The 16-vector ABI and physical units are unchanged. Weather keeps an independent cosmetic
motion-period contract, with compatibility checked at its Aurora boundary.

`cachedLighting` and `medium.resolutionDivisor` independently select lookup use and transport size.
The reference view mode forces direct full-resolution transport. Default reconstruction tolerances
remain 2% continuity, 4% depth and 0.01 optical-depth error; they are typed shader parameters.
Image sizes, mip endpoints, positive sample/cache budgets and finite tolerances are validated before
registration/prepare. Dimensions retain both sky hemispheres and the cloud lookup's reserved row.
Fixed angular quadrature, colour transforms, GGX floors, cloud optical domain and precision choices
are numerical/model contracts rather than arbitrary quality controls.

### Atmospheric transmission

The LUT uses the Bruneton distance/rho mapping to preserve horizon resolution. It stores RGB
optical depth; manual bilinear texel loads interpolate optical depth before `exp(-tau)`. Planet
occlusion remains an exact geometric decision. Queries outside the supported atmosphere or
with active density scale heights below the LUT's resolution guard fall back to direct
integration. The cache does not redefine physical density or the light units.

### Atmospheric multiple scattering

The default-enabled `SceneViewSettings.atmosphereMultipleScattering` selects a Hillaire-style
local, isotropic incident-radiance closure. The LUT stores the response to unit beam illumination,
using quadratic altitude mapping and a signed square-root light-zenith coordinate to allocate
resolution near the ground and horizon. It integrates air scattering and feedback, then applies
the geometric-series closure. The current FP32 quadrature splits the planetary horizon and uses
32 angular rays with `atmosphereIncidentSamples` quadratic distance cells per ray (24 by default).

Each shading position queries its local altitude and radial up vector. Sun and moon responses
are multiplied by their actual RGB beam illuminance and summed. The same incident field lights
fog and cloud; air adds `(RayleighScattering + MieScattering) * incident` to its source. Thus the
added air source has the expected quadratic thin-density limit. It vanishes with zero scattering
or zero light and scales linearly with illumination.

This local incident field is defined only for radial heights in `[0, atmosphereHeight]`.
Out-of-domain queries and inactive 1 × 1 lookups return zero; enabled MS does not fall back to
the CPU sky fill or a direct incident-field integral.

The LUT assumes a black planetary boundary and horizontally homogeneous air. It excludes ground
bounce, cloud feedback and a fully resolved cloud-shadowed diffuse field. It is a multiple-
scattering approximation, not a complete coupled atmosphere/cloud/terrain solution. The authored
ambient term remains an explicit artistic setting; physical calibration uses zero ambient.

When MS is disabled, compatibility fog/cloud fill uses the earlier CPU sky estimate. Enabled MS
replaces that fill; it is not added on top of it. `referenceMedium` changes view integration and
spatial reuse, not this physics switch. Both runtime and reference views use the selected MS
model, and the MS producer can use transmission lookup data in either mode.

Native numerical checks cover zero-source/non-scattering media, an independent RGB
ground/zenith anchor, illumination scaling, sun/moon response, altitude/density updates and the
thin-medium quadratic source limit across the Windows backends. The combined regression and
matched cleanup captures pass; matched UE performance and visual acceptance remain open.

### Cloud columns and fog light paths

The cloud lookup stores whole-column optical depth for each celestial light on view-centred,
direction-aligned planes. Their half extent is clamped between 64 and 2048 m. Reuse requires a
point below cloud base at nonnegative spherical altitude, coverage by the matching light plane,
valid metadata in all four neighbours, sufficient texel density and a footprint no larger than
the conservative integration-step bound. Volumetric fog's distance boundary must not cut through the reused cloud column.

With both celestial lights off, the cloud-column lookup uses the existing 1x1 invalid sentinel
rather than rendering a full texture of invalid entries. Queries for other scene lights still
fall back to direct integration.

Cloud-interior, above-cloud, uncovered or insufficiently resolved queries integrate directly.
A whole column is never scaled to invent transmission through a partial heterogeneous cloud.
The same light-transmission convention drives opaque ground shadows and volume lighting.

Height fog defaults to an analytic scene composition, independent of the air/cloud march.
Density is exponential on both sides of base height; log-domain integration bounds deep downward
rays without flattening density. `physical.volumetricFog` explicitly opts into the existing
sampled fog medium (including noise/albedo/HG and light-path extinction). Zero noise strength
does not change the selected model. Analytic fog does not shadow surface direct lights.

Analytic fog samples the renderer's atmosphere incident-radiance LUT at 6 km for ambient light,
and uses atmosphere-transmitted celestial irradiance at ground with
`pow(saturate(dot(view,light)), directionalExponent)/(4*pi)` for directional inscattering.
The default exponent is 4 and directional start distance is 100 m, matching RefProj.
`fog.color` remains an incident-light tint; `physical.ambient` remains explicit compatibility
fill (zero in the physical comparison). Volume albedo/noise/anisotropy apply only to volumetric
fog. Physical radiance units and the HDR/display transform are unchanged.

Composition is `S = S_fog + T_fog*S_air_cloud`, `T = T_fog*T_air_cloud`; opaque depth and
transparent-particle depth use the same function. Background fog reaches `fog.maxDistance`
without the virtual-planet cutoff; only atmosphere/cloud transport retains that boundary.
The SkyLight capture retains its existing boundary policy; this change adds no lower-hemisphere
fill/override and does not claim local scene/GI capture or full UE volumetric-fog equivalence.

Reconstruction depth tolerance uses the shared exponential density evaluator at the lowest
height of the current camera segment; base extinction alone is not an upper bound below base.
Noise amplitude contributes only for volumetric fog. This repairs the local depth-tolerance
estimate, not a global error bound over neighboring rays, light visibility and density gradients.

### Cloud multiple scattering and ground reflection

`SceneViewSettings.cloudMultipleScattering` defaults to enabled. The former reduced-extinction
extra octave is replaced by a local, plane-parallel, two-hemisphere closure. Single scattering
retains the actual extinction, Henyey-Greenstein phase and shadowed direct beam. The higher-order
source scatters the beam-driven diffuse incident field once more; it does not add another copy
of single scattering or change view transmission. Effective cloud albedo is the scalar albedo
times linear RGB cloud colour, bounded to [0,1].

The closure uses actual upward/downward cloud optical depths and positive hemisphere phase
probabilities. Its residual normalization K accounts for energy entering a second collision,
higher-order escape and absorption in a homogeneous black-boundary slab. K is derived from that
budget, not an artist brightness multiplier, and can exceed one. Zero scattering or illumination
produces zero higher-order source. Its bounded angular quadrature has a quadratic finite-ray
thin limit; the singular grazing limit of an infinite slab is not claimed as exact.

The residual source also retains an approximate azimuthal response relative to the sun/moon.
For total optical thickness tau and effective RGB albedo w, use continuation probability
`q = w * tau / (1 + tau)` and the geometric scattering-order moment
`h = g^2 * (1 - q) / (1 - q*g)`. This escape-probability closure represents orders two and
higher, not a fitted global brightness scale. Given light/view zenith cosines u/v, set
`a = 1 + h^2 - 2*h*u*v` and `r = 1.5*h*sqrt((1-u^2)*(1-v^2))/a`.
The positive Poisson-circle kernel `(1-r^2)/(1+r^2-2*r*cos(phi))` has azimuthal mean one.
Its first angular variation approximates HG; r is bounded by 0.75. It redistributes the
hemisphere closure's energy without changing its ring integral, direct beam, extinction,
ground-return term or exposure. At isotropic scattering or a pole it is exactly one.
Both view integration and sky probes consume this shared renderer function.

This angular approximation reduces the loss of sun-relative direction in the earlier
hemisphere-only model. It is not an exact angular transport solution: independent photon
transport at tau=1.65, w=.99, g=.7 and solar elevation 55 degrees reduces relative RMS
error over nine sampled lower-boundary directions from 48.5% to 8.2%; tau=16 remains about
42.8% because the underlying hemisphere transmission allocation is still approximate.
These are sampled homogeneous-slab results, not whole-scene error bounds or UE parity.

K and H use fourth-root total-optical-depth and signed square-root cosine coordinates. The
producer domain is total tau [0,160], with a minimum beam cosine of .001. Actual layer depths
are never truncated to the transmission exponent cutoff. Beyond total tau 160, K uses its
boundary value while the layer solution retains the real depths; this extension has no strict
energy-accuracy guarantee. Integration stops at the planetary surface when a cloud crosses it.

This is an energy-budget approximation, not an accurate angular RTE solution or a copy of UE's
octaves. Independent true-HG discrete-ordinate validation at g=.7, albedo=1, tau=4 and vertical
incidence gives reflection/transmission .361742/.638258; the closure gives .467481/.532519.
The 10.574 percentage-point distribution error is a model error, distinct from the roughly
.305 percentage-point LUT residual-energy interpolation error in the tested domain. Raising
LUT resolution does not fix the angular closure. Highly anisotropic g=.95 accuracy and arbitrary
heterogeneous clouds remain unqualified.

`SceneViewSettings.groundAlbedo` is linear RGB [0,1], default black, and belongs to Aurora's
environment component. It describes a mean Lambert ground, not the terrain material. Sun and
moon each contribute their own cosine-weighted, atmosphere/fog/cloud-shadowed ground irradiance.
The return path uses downward cloud optical depth, air/fog attenuation and phase-weighted H,
then applies ground albedo / pi and local cloud scattering. This is one ground contribution;
sky-lit ground, repeated ground/cloud exchange and local terrain GI are not implemented.
Ground reflection remains available when cloud higher-order scattering is disabled.

Both controls are per-view renderer policy, independent of exposure, atmospheric MS and the
runtime/reference spatial-quality switch. The same resources reach sky probes, Weather and
Particle; Weather core and persisted simulation state do not acquire renderer dependencies.

### Reduced-resolution transport and IBL

The runtime path reconstructs low-resolution `S` and `T` with full-resolution depth, background
and planetary-boundary compatibility. Thin foregrounds with no compatible neighbours fall back
to direct evaluation. Solar/lunar masks and their transmitting path are evaluated at full
resolution so a bright subpixel disk is not lost in the coarse buffer. The debug/reference
switch evaluates full-resolution direct transport and bypasses spatial air/cloud reuse.

Generated IBL integrates the same physical sky/cloud model used by the view, excludes direct
celestial disks and supplies diffuse irradiance, roughness-filtered specular and DFG to Lit.
Explicit authored diffuse/specular environment resources take precedence. Authored specular
without a DFG can still receive a generated DFG; this does not require a Weather session.
The probe set costs `2 + specularMipLevels` passes plus a DFG pass on cache miss, independently of
the separate lighting lookups: nine default cold-frame passes and eight after DFG initialization.

Aurora's environment `enabled` flag maps to `SceneViewSettings.environmentEnabled` and controls
surface IBL, including authored inputs and generated sky probes/DFG. Disabling it does not change
the visible sky, participating media, their lighting lookups or direct-light evaluation. It skips
probe/DFG generation; initialized binding placeholders may remain. With IBL enabled, generated
physical probes retain a multiplier of one in the shared radiance units; `environmentIntensity`
scales authored environment textures only. Mode selection follows the current authored inputs
each frame, so disabling authored IBL cannot implicitly select dynamic physical IBL.

## Surface-lighting comparison with RefProj

The 2026-11-15 default-level comparison exposes surface-lighting differences in addition to
weather transport. Current Lit evaluates direct lights plus a global diffuse/specular sky probe;
it has no geometry-to-geometry diffuse transport or local scene reflections. RefProj enables
Lumen GI/reflections and Substrate. Matching sky backgrounds alone cannot match the resulting
surface illumination, especially on vertical, occluded and back-facing surfaces.

The generated sky probe terminates downward rays at the planetary boundary and stores only
medium scattering. `groundAlbedo` currently contributes to cloud lighting, not a visible ground
boundary or surface GI. This does **not** establish a missing-ground-reflection diagnosis for
RefProj's black background: UE's visible `RenderSkyViewLutCS` also selects `Ground=false`.
UE enables ground reflection in its atmosphere multiple-scattering LUT, a different path.
RefProj's actual SkyLight separately replaces its captured lower hemisphere with black; this
does not blacken the main view. Its Lumen surface bounce is another separate capability.

An actual same-process RefProj fog-on/off capture confirms the visible distinction: switching
only `r.Fog 0` makes UE's below-horizon background black too. RefProj has ExponentialHeightFog
density .0436, falloff .2 and actor height -68.5 m. A read-only component audit confirms
volumetric fog is disabled, ambient/directional authored luminance is black, sky ambient scale
is white, exponent is 4 and directional start is 100 m. The old imported Sky World had fog
extinction zero and its shared transport clipped fog at the virtual planet.

The import now converts UE's centimeter/exp2 convention to SI/natural exponential:
`extinction = density * 0.1 * ln(2)^2` and
`scaleHeight = 1 / (falloff * 0.1 * ln(2))`, giving about 0.002094775 /m and 72.13475 m.
Both ln(2) factors are required: UE's line-integral horizontal limit contains one, and its
final exp2 transmittance contains the other. Base height remains -68.5 m. The comparison uses
white incident tint, analytic fog, and unchanged material, sun, exposure and display settings.
No ground-reflection surface or coloured lower-hemisphere fill is added.

The existing atmosphere LUT supplies an approximate sphere-mean ambient response; its black
ground closure differs from UE's full distant-sky integration and atmospheric ground feedback.
Matching the fog parameter/integration convention does not imply pixel-identical sky lighting.

Static Lit currently derives geometric face normals from screen-space derivatives rather than
interpolating authored vertex normals; curved imports therefore differ from UE even with equal
base color and roughness. The direct model uses GGX/Smith/Schlick and a transmission-weighted
Lambert diffuse term, not an exact implementation of RefProj's Substrate material path.

The earlier display diagnosis compared UE Film's neutral .18-to-.18 response with the then-selected
Hill fit's approximately .10559 response (sRGB8 approximately 118 versus 91). Those historical
source-mathematics anchors do not describe the current RefProj import, which uses
`FILMIC_CALIBRATED` with the fixed AP1 colour chain. The original UE level retains histogram/local
exposure; the separate physical-input-calibrated UE comparison uses fixed EV14, lens attenuation
.78 and local exposure off, matching Sky's exposure settings. UE's full grading/postprocess, cloud
material and scene GI still differ; current comparisons do not certify visual parity. Changing light
power cannot substitute for missing transport or a different display transform.

Validation must separate direct-only, sky-only, and ground/geometry-indirect terms with identical
materials, camera, light units, exposure and display response. Horizontal and vertical gray cards
need absolute HDR references; exposure reciprocity alone does not certify complete illumination.
Weather core continues to supply weather/celestial state. Surface BRDFs, probe visibility, GI,
reflection and display policy remain Aurora responsibilities rather than Weather dependencies.

## Resources, shaders and failure boundaries

Frame packets carry copied medium values and exact resource keys. Generic resource handles are
declared in typed pass bindings and routed through the FrameGraph; feature code does not submit
private GPU queues or retain mutable World objects. Source removal requests extension retirement;
submitted frames and GPU resources finish under Aurora's normal retirement contract.

Production shaders live under `engine/aurora/assets/shaders/aurora` for generic transport and
pipeline work, and `engine/weather/assets/shaders/weather` for Weather composition. Typed C++
pass declarations generate matching Slang headers and use the existing resource inventory/cook
path. Production passes do not inject ad hoc shader strings or hand-maintain duplicate native
constant-buffer offsets.

Invalid medium/settings, missing required sources, unsupported resource operations and shader
preparation failure return explicit errors. A renderer failure cannot alter Weather simulation
time or checkpoint state. Reset/rebind is keyed by scene, host/device epoch and extension identity;
multi-view data is not stored in process-global mutable render state.

## Performance and acceptance

Performance is evaluated against UE on the same hardware, resolution and comparable visual quality.
The user replaced the earlier 2–3 ms hard target with this comparison. Measure the complete weather
contribution, not only the final fullscreen pass; earlier timing records retain their original
revision and measurement conditions in the
[verification record](../../openspec/changes/complete-weather-initial-release/verification.md).

The main steady-frame costs are nested cloud/fog light integration, repeated view transport,
sky probe integration/filtering and cloud-column generation. Atmosphere/cloud LUT updates add
nontrivial integration passes on misses. Particle can still evaluate endpoint transport directly, so lowering
the Weather buffer alone does not remove all medium work.

The cloud K producer performs substantial angular/optical quadrature despite its small image;
`scene.cloud.scattering` must be counted explicitly. Its contents depend on cloud albedo/colour
and anisotropy, not wind, light intensity or camera position. Persistent ownership and accepted
submission tracking now remove this producer from steady frames with unchanged inputs.

The post-cache Release RefProj measurement at 1348x468 puts the cloud optical column near
0.024 ms, raw sky radiance near 0.37–0.39 ms and low-resolution scattering near 0.51–0.65 ms
(median, RTX 3080). LUT/DFG producers are absent in unchanged steady frames. These values apply
to that recorded camera/profile, not arbitrary cloud crossings or resolutions.

The next investigation order is:

1. Measure reconstruction acceptance and fallback frequency in the 1080p cloud-crossing stress
   profile. The full-resolution scattering scope becomes dominant there. Its shader can invoke
   the physical integrator when no compatible low-resolution depth guide exists, but a long pass
   interval alone is not a measured fallback ratio. Any change must retain the thin-foreground,
   below-fog-base and finite-depth reference bounds; merely loosening rejection is not acceptable.
2. Reuse raw sky radiance and filtered probes for exact matching renderer inputs, beginning with
   identical views in one graph. Then evaluate cross-frame exact-key reuse or explicit time slicing,
   with invalidation for camera position, cloud phase and illumination. UE's sliced capture cost
   must be compared with its update latency. A distant sky probe does not become geometry GI.
3. Investigate shared T/L integration after measuring reconstruction. Scattering already integrates
   transmission; eliminating the separate T draw only saves that draw, not half of total transport.
   A dual-output or compute path must use explicit renderer resource/attachment contracts.
4. Leave cloud-column micro-optimization behind the measured larger costs. Wind, position and light
   changes still require correct column updates; a static-scene hit rate cannot justify stale lighting.

These are measured follow-up decisions, not newly implemented caches or temporal reconstruction.
They must retain physical units, RGB transmission, correct zero/thin-medium limits and the CPU/render
dependency boundary. Cache keys, view ownership and GPU retirement remain Aurora responsibilities;
Weather's simulation and serialized state do not acquire backend or frame-history dependencies.

Acceptance uses warm Release/standalone runs with fixed hardware/backend, camera, exposure, weather
and quality settings. Paired enabled/disabled measurements report median and tail GPU time, not CPU
frame time or shader compilation. Include LUT/probe generation, opaque lighting changes, medium
composition and precipitation, and state whether rebuild frames are included. Compare matched
reference/runtime captures at noon, low sun, night, clear/cloudy, above/inside cloud and overlapping
fog, plus movement, resize and multiple views. Compare steady frames separately from atmosphere,
cloud-shadow and sky-probe update frames, recording temporal reconstruction and async overlap.
RenderDoc captures establish resource/pass structure and HDR values; uncaptured GPU profiling
provides timings. Different cloud density fields are visual comparisons, not pixel-error references.
Do not improve reported performance by changing exposure or excluding expensive enabled stages.

Current limitations also include opaque-mesh shadow reception by media, local punctual volume
lights, coupled ground GI and repeated ground/cloud exchange, arbitrary transparent materials, temporal stabilization,
and acceptance on Metal/mobile. The procedural cloud model is intentionally limited; neither a
more elaborate artist cloud material nor regional density volumes is implemented.

## Calibrated filmic display trial (2026-11-15)

`FILMIC_CALIBRATED` is an opt-in Aurora display mode. Existing Reinhard and ACES-fit
values keep their meaning. WeatherCompare uses the calibrated mode for new Present
captures; the offscreen comparison retains an ACES baseline and adds a calibrated image.
The display transform itself leaves physical HDR, solar lux, EV100 and lens transmission unchanged.

The fixed curve targets UE 5.8's default **neutral-axis** Film response: exposed linear
inputs 0.05 / 0.18 / 0.3 / 1 / 3 map to approximately 0.02484 / 0.18 / 0.33494 / 0.72336 /
0.91543 display linear. This fixed look does not reproduce UE's user colour grading,
local exposure or arbitrary grading LUTs. The original Rec.709 per-channel trial
omitted the colour transforms surrounding UE's film curve. A subsequent luminance-preserving
gamut contraction was rejected: it visibly turned saturated orange into pale pink-orange.
That implementation and its hue-invariance acceptance criterion were removed.

The corrected fixed look converts Rec.709/D65 to ACEScg/D60, applies saturation-dependent
wide-gamut expansion, blue correction, ACES glow/red shaping, AP1 pre-desaturation (.96),
the neutral-axis film curve, post-desaturation (.93), inverse blue correction and Rec.709
output conversion. The fixed blue-correction amount is .6 and expansion amount is 1, matching
the reference's defaults. Composed matrices avoid redundant basis changes; shader comments
identify their boundaries. Only final output is clamped to SDR; the AP1 shoulder can exceed
one before output conversion. Achromatic atan2 is explicitly avoided and chroma calculations
are normalized before squaring. There are no per-material corrections or exposure offsets.

The colour reference is the actual 32-cubed R10G10B10A2 CombineLUTs resource from the controlled
UE 5.8 RDC, including its verified log shaper and LUTMax=1.05. For exposed orange
(1,.332452,0), the reference produces RGB8 (233,169,0), versus analytic (234,169,0).
Gray, primaries, cyan and magenta are also compared across .05/.18/1/3 input scales. This
is a fixed default-look approximation, not arbitrary UE post-process setting or scene parity.
Aurora currently evaluates it analytically per pixel; UE bakes this work into its grading LUT.
No equivalence of display-pass cost is claimed.

Reference inspection uses UE 5.8's `TonemapCommon.ush::FilmToneMap`,
`PostProcessCombineLUTs.usf::CombineLUTsCommon/ComputeFilmColorNoGamma` and ACES basis data.
The composed transforms are `AP1toAP0 * blueCorrection(.6)` and
`AP1toRec709 * inverseBlueCorrection(.6)`; the remaining matrices implement standard basis
adaptation and the fixed expanded primaries. Colour-anchor values come from captured GPU LUT
data independently of Aurora's implementation, not from its own shader evaluated on the CPU.

The curve uses a straight segment of slope 0.88 in log10 exposure and bounded logistic
toe/shoulder segments with amplitudes 0.45/0.78, black offset 0 and upper offset 1.04.
Solving the toe against the 0.18 anchor gives log10 join -0.3902772321; matching the
shoulder gives -0.6061863230. Smoothstep blends their overlapping interval. Shader
constants are the corresponding log2 coordinates and sigmoid coefficients, avoiding
per-pixel parameter derivation. Zero stays black at output precision and high values
remain finite/bounded; there is no added exposure gain. SDR encoding still occurs once,
in the shader for UNORM targets or through the sRGB attachment conversion.

This trial addresses the measured middle-tone display deficit. It does not correct the
separate direct-light angular response or absent geometry GI. The cloud azimuthal correction
above changes transport independently of this display transform. None of these differences
may be hidden with a global lighting multiplier.

## Reference basis

The implementation adopts selected techniques, not feature or visual parity with Unreal Engine:

- [UE Sky Atmosphere](https://dev.epicgames.com/documentation/en-us/unreal-engine/sky-atmosphere-component-in-unreal-engine)
  and [Hillaire's reference implementation](https://github.com/sebh/UnrealEngineSkyAtmosphere):
  low-dimensional atmospheric LUTs and approximate multiple-scattering closure.
- [Bruneton atmospheric functions](https://ebruneton.github.io/precomputed_atmospheric_scattering/atmosphere/functions.glsl.html):
  transmittance parameterization and spherical boundary handling.
- [PBRT volume scattering](https://www.pbr-book.org/4ed/Volume_Scattering/Volume_Scattering_Processes):
  extinction, scattering and radiative-transfer conventions.
- [UE Volumetric Cloud](https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-cloud-component-in-unreal-engine)
  and [UE Volumetric Fog](https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-fog-in-unreal-engine):
  comparison points for separated quality budgets, cloud lighting and volumetric reuse.
- [UE exposure changes](https://www.unrealengine.com/tech-blog/how-epic-games-is-handling-auto-exposure-in-4-25):
  explicit lens-transmission/EV100 calibration; [BakingLab ACES fit](https://github.com/TheRealMJP/BakingLab/blob/master/BakingLab/ACES.hlsl)
  supplies the selected filmic fit.
