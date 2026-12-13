# Initial Weather release verification

Date: 2026-11-11. Scope: the user-selected runnable initial release, not the optimized E2 tiers.
No commit or OpenSpec archive has been performed.

## Delivered boundary

- Core-only Weather.Interface owns celestial/physical values, validation and pure evaluation. Weather
  simulation publishes the actual day duration. No Aurora, Framework or Particle includes enter core.
- Existing Weather render/adaptor owners map frozen values to Aurora's generic medium and consumer-owned
  scene-light override interface. No new Aurora target, plugin, directory move or secondary frame owner.
- Camera-relative Particle instances have opaque per-view identities, independent world-space storage,
  bounded spawn boxes and view-filtered render payloads. Removed/replaced views prune their own history;
  the World budget covers all views. Source acquisition remains one batch snapshot per World.
- Sun/moon bindings leave authored component values unchanged; duplicate roles fail. Module sessions
  register/unregister their provider symmetrically, and process metadata survives manager replacement.
- Physical sky is spherical single scattering. Height/3D-noise fog and bounded 3D clouds add coefficients
  before integration. The shared shader returns RGB scattering/transmittance to opaque/background and
  Particle consumers. Ordered multiplicative/additive draws avoid scalar-alpha color loss or feedback.
- Shader declarations export through the existing C++ owner. Weather.Render/Weather.NativeTest now
  depend on normal shader inventory staging, making targeted builds deploy the current bundle.

## Builds and CPU/integration evidence

VS 2022 Debug, existing cmake-build-debug cache and D:/Code/Engine/sky_3rd/Win32.
Actual Weather.Metadata, Weather.World, Weather.Render, Weather.Particle, Particle.World, Particle.Render,
Aurora.Render, SandboxModule and SandboxEditor were built, with the real implementation targets linked.
SandboxEditor --frames 8 exited 0. This is a startup smoke check, not a manual inspector walkthrough.

| Suite | Passed |
| --- | ---: |
| WeatherTest | 9 |
| Weather.InterfaceTest | 11 |
| Weather.AssetsTest | 4 |
| Weather.WorldTest | 6 |
| Weather.RenderTest | 4 |
| Weather.RenderAdaptorTest | 7 |
| Weather.ParticleTest | 7 |
| Weather.ParticleContractTest | 1 |
| Weather.ModuleTest | 1 |
| ParticleTest | 22 |
| Particle.WorldTest | 8 |
| Particle.RenderTest | 7 |
| Particle.EditorTest | 6 |
| Aurora.AdaptorTest | 91 |
| Aurora.PipelineTest | 51 |
| Total unique cases | 235 |

After the final medium tint/validation adjustment, the affected Weather interface/render/adaptor/module,
Particle render suites and the six SceneViewSettingsTest cases passed again. CMake source ownership:
26 passed. ShaderHeaders.Check passed. All five active Weather changes passed strict OpenSpec validation.
The worktree diff check passed. Test TEMP/TMP was scoped to weather-verification-temp in the build tree.

## Native evidence

All 63 native cases passed (21 cases per backend), with no skipped cases. Test device: NVIDIA GeForce
RTX 3080. Total suite wall time was 238.211 s including shader compilation, renderer/device creation and
readback; this is not a GPU frame-time measurement. The matrix covers
Vulkan dynamic rendering, Vulkan render-pass and DX12, with actual GPU image readback. Fixtures use 8x8
outputs and include legacy sky/height fog/HDR, perspective depth, separate outputs and retirement, three
Particle blending modes, physical homogeneous/vacuum transport, daylight scattering, cloud layer
below/inside/above, RGB attenuation and the dense-medium energy bound.

Logs are cmake-build-debug/weather-release-*.log and weather-initial-final-build.log. Early iterations
caught stale staged shader declarations and misuse of the one-draw Fullscreen helper; deployment
ownership and the two-draw raster path were corrected. The sky color test initially sampled the solar
disk and clipped in LDR; its view/light angle now isolates atmospheric scattering. A build attempted
before an earlier native process exited hit a loaded dxcompiler.dll copy lock; the later sequential
build passed. No catch/throw, RTTI downcast or source-ownership bypass was added.

## Environment preflight and limits

The full third_party.py --check is NOT green: existing metadata reports stale miniaudio/recast/enet/Slang
and absent build records for vulkan_headers/nanosvg/OpenSSL/CPython (8 entries, 0 output-missing).
These packages were not updated as part of Weather. All build/native claims refer to the installed
workspace toolchain, not successful reproduction from the currently pinned dependency metadata.
Third-party missing-PDB linker warnings remain unrelated to Weather source correctness.

No isolated per-pass GPU timing or 1080p/2 ms guarantee is claimed. Direct integration has bounded work
but no LUT, froxel cache, temporal reconstruction or multiple scattering. Other exclusions: local light
volumes, opaque-shadow reception, cloud shadows on surfaces, dynamic IBL, depth-based shelter, arbitrary
transparent-material integration, regional/replicated gameplay, and native Metal/mobile acceptance.
Authoring, units, sample limits and the exact remaining tiers are in docs/features/weather-system-design.md
and docs/aurora/environment-rendering-design.md.


## Full-resolution follow-through (2026-11-11)

The opt-in `DISABLED_PhysicalLandscape1080p` fixture now runs the actual environment path at 1920x1080,
with a perspective landscape camera at 100 m altitude and HDR composition. It captures clear sky, clouds,
noisy height fog, low sun and night. The historical `sunset` profile key uses authored 06:30 (morning
low sun); it does not validate an evening sun trajectory. This is an environment-only synthetic scene,
not a populated game level.
Each profile warms two submissions, then measures eight serial submissions without readback. Shader/device
initialization occurs before measurement; FrameCompleted must identify the exact sequence and a nonzero
GPU submission. Separate completed readbacks export PPM when WEATHER_CAPTURE_DIR is set.

| Profile | Vulkan dynamic before -> final (ms) | Vulkan render-pass before -> final (ms) | DX12 before -> final (ms) |
| --- | ---: | ---: | ---: |
| clear | 15.41 -> 22.99 | 15.59 -> 27.35 | 60.45 -> 60.37 |
| clouds | 33.88 -> 30.24 | 30.18 -> 40.82 | 60.34 -> 60.85 |
| fog | 50.76 -> 30.27 | 49.68 -> 30.61 | 76.10 -> 60.66 |
| sunset | 29.19 -> 17.92 | 29.48 -> 19.21 | 60.27 -> 45.46 |
| night | 29.95 -> 18.00 | 27.91 -> 19.17 | 60.15 -> 45.41 |

These are submission-to-completion wall-clock medians, not per-pass GPU timestamps. CPU work, worker
scheduling, event polling and enabled validation contribute. Eight samples are diagnostic, not a stable
p95/FPS guarantee. Clear-sky Vulkan measured slower in the later run; no across-the-board speedup is claimed.
The 1080p/2 ms goal is still unmet/unproven. Raw maxima and medians are in
cmake-build-debug/weather-1080-measurements.json; run logs are weather-1080-before/optimized/final.log.

The transmittance draw now skips incoming-light quadrature/source accumulation, and sky replacement
pixels return zero before transport. All 15 before/optimized captures were byte-identical in RGB.
The shared sampler and coefficients are unchanged, and Particle still requests full transport.

Full-size inspection revealed cloud sampling bands. One confirmed cause was rounding the fractional
sample budget before placing all samples. The final interval now clips its last cell, leaving previous
sample positions continuous across integer counts. The new CloudSampleBudgetBoundaryDoesNotJump test
failed on the old shader (104/151 became 103/152 in color channels after a 0.00002 m thickness change),
then passed on Vulkan dynamic/render-pass and DX12. This fix does not eliminate all low-budget distant
cloud banding: spatial/light quadrature aliasing remains visible and requires higher quality sampling
or the deferred reconstruction path. Final cloud images intentionally differ from the old quadrature.

Final 1080p fixtures: 3 passed; boundary fixtures: 3 passed. Full native regression: 66 passed across
Vulkan dynamic rendering, Vulkan render-pass and DX12 (weather-1080-regression.log). The three opt-in
1080p fixtures remain disabled in the default regression command and were run separately.
Artifacts: cmake-build-debug/weather-captures-before, weather-captures-optimized and weather-captures-final.
Use --gtest_also_run_disabled_tests --gtest_filter=*DISABLED_PhysicalLandscape1080p* to rerun captures;
set WEATHER_CAPTURE_DIR to an existing directory. Neither this fixture nor the optimization adds a
renderer target, persistent resource, plugin dependency or clock state to Weather core.

## Infinite-ground follow-through (2026-11-12)

The user requested a simulated infinite plane as the reference scene. `AddInfiniteGround` in the existing
native fixture reconstructs world-space rays from a near-plane proxy and intersects y=0 in its opaque
material. It writes the intersection's projected SV_Depth before Weather runs. A filtered 50 m checkerboard
provides scale; the normal far clip still bounds visibility. Ground radiance is deliberately constant
diagnostic material input: these captures do not validate directional surface lighting or cloud shadows.

`InfiniteGroundClipsCloudsAndMatchesFogDistance` verifies untouched sky, cloud coverage above the horizon,
unchanged opaque ground under clouds, and three ground distances against Beer-Lambert attenuation. It
passes on Vulkan dynamic/render-pass and DX12. The opt-in `DISABLED_InfiniteGround1080p` captures clear,
clouds-low (32/4), clouds-high (96/16), fog, sunset (17:30) and night at 1920x1080 and camera height 100 m.
The actual evening time replaces the earlier capture's misleading morning profile name for this fixture.

The low/high comparison revealed that length-only allocation left a 1 km cloud interval at the eight-sample
floor on a 100 km camera ray. The shared transport now reserves a smoothly varying optical-importance
share for the cloud interval; shares still sum to one and the `steps + 24` bound remains unchanged.
`DistantCloudMatchesIntegratedVerticalProfile` uses the exact integral of the cloud profile's disjoint
smoothstep edges. Before the fix, the old shader produced blue=93 against expected 94.752, failing the
one-code-value tolerance. The corrected shader passes on all three paths. The existing sample-boundary
regression also passes. This is a precision/budget fix, not proof that every cloud image improved.

Focused run: 12 passed (three boundary, three vertical-profile, three ground-depth and three opt-in
1080p fixtures). Full native regression: 72 passed across the three Windows paths (266.834 s including
setup/compilation/readback, not a frame-time measurement). Weather.Render, Particle.Render and
Weather.NativeTest built; ShaderHeaders.Check passed. No build organization or core contract changed.

Visual inspection still finds strong cloud bands close to the horizon, including the high-budget capture,
and an abrupt distant transition in the sunset view. Cloud shaping, low-angle lighting and finite-distance
sampling remain open visual work. All three clear-sky captures are byte-identical before/after allocation;
the ground-depth test isolates cloud occlusion independently of atmospheric sampling changes. No timing
benefit or 1080p/2 ms acceptance is inferred from this run.

Desktop GPU review: Risk. The cost driver remains bounded direct medium/light marching in the existing
environment draws and Particle consumers; this change adds no pass or persistent image. Evidence is the
shared MediumTransport.slang allocation, native readbacks and the low/high captures above. Remaining
correction is horizon sampling/lighting quality followed by isolated GPU profiling before accepting a
production quality/performance tier.

Reproduction: set WEATHER_CAPTURE_DIR to an existing output directory and run Weather.NativeTest.exe with
`--gtest_also_run_disabled_tests --gtest_filter=*InfiniteGround*:*DistantCloud*:*CloudSampleBudgetBoundary*`.
The default command excludes both 1080p fixture families. Evidence under cmake-build-debug:

- weather-plane-native.log: initial ground/capture checks (6 passed).
- weather-cloud-allocation-before.log: intentionally failing old-shader precision check.
- weather-plane-final-native.log: focused final checks (12 passed).
- weather-plane-final-build.log and weather-plane-regression.log: final build and full regression.
- weather-captures-plane and weather-captures-plane-final: 18 before/after PPM images each, with PNG copies.
- weather-plane-image-checks.json: clear-image invariance and descriptive low/high differences, not image-quality scores.

## Cloud-shadow and physical-horizon follow-through (2026-11-13)

The opt-in CloudDiagnostics fixture isolates nine profiles at 1024x576: density-only, fully covered
absorption, ambient scattering, direct cloud scattering, fully covered direct scattering, cloud-shadowed
air, fully covered cloud/air, a longer camera interval, and sunset atmosphere without clouds. Density-only
images have substantially smoother transitions than shadowed-air images. Increasing the maximum camera
distance moves the far cloud cutoff; that remaining boundary is distinct from the sampling defect.

The front air interval often received only eight samples while crossing multiple cloud shadows. It now
receives part of the cloud-reserved budget, continuously weighted by air scattering depth and patchiness.
No sample-budget increase, pass, persistent image, clock state, public layout or dependency was added.
The shared environment/Particle integrator retains its fractional-cell continuity and total upper bound.

`CloudShadowedAirAvoidsCoherentBands` measures mean absolute vertical second differences of blue in a
fixed 2-5 degree elevation region, excluding the far cutoff, and also requires positive radiance. The old
Vulkan dynamic shader failed at 3.4158; final values are 1.0431 (Vulkan dynamic/render-pass) and 1.0271
(DX12), below the 1.6 threshold. This is a scene-specific regression statistic, not a percentage improvement
in overall image quality. Seven Vulkan diagnostic controls are byte-identical before/after: density,
uniform, ambient, direct, uniform-direct, uniform-air and long-ray.

Physical sky previously substituted authored ground color whenever direction.y was negative. An elevated
observer can still see unobstructed atmosphere below horizontal. Background selection and solar/lunar
occlusion now use actual planet intersection instead of the horizontal direction or transport-distance
limit. A pure-absorption/no-light regression previously returned blue=244 instead of black; the corrected
output passes on all three Windows paths.

Focused verification: 12 passed (six new regression cases, three diagnostic fixtures and three infinite-
ground 1080p fixtures), producing 27 diagnostic and 18 ground captures. Weather.Render, Particle.Render,
Weather.NativeTest and ShaderHeaders.Check built/passed. Full native regression: 78 passed across all
three Windows paths (289.266 s including setup, compilation and readback). The default run excludes nine
opt-in fixture instances; the six current diagnostic/ground instances were run separately above.
No CPU schema or build organization changed; earlier CPU/source-ownership evidence is unchanged.

Desktop GPU review: Risk remains. The cost driver is direct ray/light quadrature with a redistributed but
unchanged maximum sample count. High-budget noon captures have weaker coherent bands; low-budget and
sunset captures still show artifacts, and the finite-distance cloud edge remains abrupt. No isolated GPU
timing, moving-camera stability or final visual-tier acceptance is claimed.

Evidence under cmake-build-debug: weather-quality-regression-before.log records both deliberate old-shader
failures; weather-quality-final-native.log records focused passes and banding metrics; weather-quality-
regression.log records the full run; weather-quality-final-build.log records module/shader verification.
weather-quality-before holds the Vulkan diagnostic baseline; weather-quality-final holds final PPM/PNG
captures for all three paths. weather-quality-image-checks.json records the unchanged diagnostic controls.
Use `--gtest_also_run_disabled_tests --gtest_filter=*DISABLED_CloudDiagnostics*:*DISABLED_InfiniteGround1080p*`
with WEATHER_CAPTURE_DIR set to an existing directory to reproduce captures.

## Lighting and exposure reference (2026-11-13)

This iteration changes the native fixture and its documentation, not production rendering defaults or
transport. The earlier plane intentionally emitted fixed surface radiance; physical fog/cloud ambient
was a constant 0.1. The HDR path already applies Reinhard and exactly one output sRGB conversion.
The new neutral-input regression verifies linear 0.18 through both opaque geometry and environment:
relative exposure -1/0/+1/+2 gives 8-bit values 81/109/141/173 (native tolerance 3). All three paths pass.

The lit plane consumes the existing SceneLightingPass with explicit sun/moon scene entities. Its upward
Lambert surface uses albedo times incident directional illumination divided by pi, plus authored diffuse
sky radiance. A second test verifies noon sunlight, sky-only night, zero-light black and moonlight while
updating the same scene/material through the normal command and resource-version retirement paths.
The reference is test-only and does not change the existing production Lit material's lighting convention.

LightingReference1080p captures eight profiles per backend: fixed-fill exposure 0/+1/+2; then +1 with
declared fill for noon clouds, clear sky, fog, sunset (17.5 h) and night (0 h). The camera is at 100 m with
the existing 60-degree projection, steps=96/lightSteps=16, sun intensity=10, latitude=35, cloud base=1500 m,
scale=3000 m, coverage=0.6 except clear. Ground albedo is (0.18,0.22,0.14); patches are 0.02/0.18/0.9.
Exposure brackets use ambient=0.1 and ground sky radiance=(0.07,0.085,0.1). The filled profiles use
ambient=0.35*max(sunDirection.y,0)+0.001*max(moonDirection.y,0), with ground RGB weights (0.7,0.85,1).
No lux/EV100 interpretation, dynamic sky convolution or multiple-scattering accuracy is claimed.

The Vulkan dynamic reference's upper-sky mean display luma is 102.07/132.93/165.42 for exposure 0/+1/+2;
at +1, increasing the declared fill changes it to 157.26. These are display-byte statistics, not physical
luminance or quality scores. The noon filled 18%/90% patch samples are RGB (188,187,185)/(235,235,234),
and no reference image contains a channel clipped at 255. The lit 18% reflectance patch is distinct from
the known linear-radiance 0.18 gray-input test. Night remains dark at the same +1 exposure and shows
the declared moonlight rather than the old fixed-radiance ground.

Verification: 9 focused assertion cases passed (6 new exposure/lighting and 3 existing optical-depth
cases), plus 6 capture fixture instances. Vulkan dynamic, Vulkan render-pass and DX12 all passed with
validation enabled on RTX 3080. There are 24 new lighting captures and 18 diagnostic baseline recaptures;
all 18 baseline images are byte-identical to weather-quality-final. Weather.NativeTest and
ShaderHeaders.Check built/passed; OpenSpec strict validation and diff whitespace checks passed.
This focused run does not replace the earlier 78-case full native regression. No production source,
shader declaration, target ownership, reflection owner or CPU schema changed in this iteration.

Remaining limits: authored fill only approximates diffuse illumination. The reference ground does not
receive atmospheric attenuation of incoming sunlight or cloud/scene shadows; camera-to-ground transport
does use production depth. The far cloud cutoff and horizon bands remain visible after brightening.
No new GPU pass/resource or production cost was introduced; prior GPU performance acceptance remains open.

Evidence under cmake-build-debug: weather-lighting-build.log, weather-lighting-focused.log (7 passed),
weather-lighting-backends.log (8 passed), weather-lighting-reference (42 PPM with lossless PNG copies),
and weather-lighting-image-checks.json (baseline invariance and descriptive display statistics).

## Authorized P0/P1 follow-through (2026-11-13)

This section supersedes the earlier lighting, cloud-distance and timing limitations where explicitly
covered below. The user authorized WQ-01 through WQ-08; P2 is excluded. No commit or archive was performed.

### Production behavior and boundaries

- Celestial incident beam values map to existing Aurora directional-light Lambert response through
  division by pi in Weather's render adaptor. Native production-ground fixtures call `ShadeLitSurface`,
  including real sky diffuse light and atmospheric incident transmission. Relative HDR exposure remains
  renderer-owned; +1 belongs to the reference fixture only. A vacuum beam of pi on 18% gray produces
  display value 109 after the existing tone map/sRGB conversion; zero moon at night produces black.
- Aurora computes a bounded hemisphere sky estimate from frozen medium values before opaque shading.
  The estimate is carried with the same packed medium used by environment and Particle. Tests cover
  finite/nonnegative output, incident-energy linearity, vacuum and night. Authored ambient and IBL remain
  explicit additive controls. No cloud feedback, sky LUT, ground bounce or lux/EV100 calibration is claimed.
- Incident atmospheric transmission integrates to the atmospheric shell independently of the fog range.
  An absorbing vertical column has an independently calculated surface response of 94/255 for both
  10 m and 100 km fog ranges. Cloud lighting uses one bounded extra scattering order, inspired by the
  approximation approach described in [Epic's cloud documentation](https://dev.epicgames.com/documentation/unreal-engine/volumetric-cloud-component-in-unreal-engine);
  it is not their implementation or a full multiple-scattering solution.
- Cloud geometry is spherical, including two possible shell crossings and stable near roots. Height fog
  alone retains its authored range. A near-horizontal opaque-cloud test remains black and byte-identical
  while inactive fog range changes from 1 km through 1000 km. Existing finite-depth, inside/above-cloud,
  planet-horizon and Particle alpha/premultiplied/additive tests constrain the shared transport.
- Cell-footprint filtering suppresses unresolved cloud/noise visibility, and uniform cloud stepping
  distributes samples over the layer. Three noise octaves and vertically compressed coordinates alter
  cloud structure. This is spatial filtering with a detail/accuracy tradeoff, not temporal reconstruction.
  The ray bound is `steps + 48`; local visibility is at most `6 * lightSteps`, plus a separate
  `max(8, lightSteps)` atmosphere march. Empty local-medium intervals skip their density work.
- All additions remain in existing Weather/Aurora targets. Weather core has no new include, dependency,
  frame resource, GPU history or lifecycle coupling. The only added editor dependency is in EditorShellTest.

### Quality and motion evidence

`weather-spherical-captures` is the unfiltered production baseline, `weather-filter-captures` isolates
the initial footprint filter, and `weather-p1-final` contains final production and diagnostic captures.
PNG files are lossless conversions of native PPM readbacks. The horizon cutoff is gone; distant clouds
are smoother. This does not establish photorealistic cloud shape or eliminate all low-budget bias.

For the fixed 1080p Vulkan view, mean absolute vertical second difference in the far-sky strip falls
from 4.246 to 0.376 display-code values. Low/high sky MAE increases from 1.378 to 5.145 (p95 17 codes),
because coarse integration filters more detail. Both facts are recorded in `weather-p1-image-metrics.json`;
the curvature statistic is a banding diagnostic, not a general image-quality score.

The new camera test publishes 13 translated views from 100 m to 4900 m, crossing both cloud boundaries.
Every frozen view is repeated and compared byte-for-byte; a night cut and 96x48 resize precede restoration
of the original 64x64 noon view, which must reproduce exactly. Existing two-view native isolation and
Weather.ParticleTest's independent rain/snow camera storage, pause/seek and World-reset cases remain part
of acceptance. These tests do not validate temporal history because this implementation has none.

### Native GPU measurements

Machine: NVIDIA GeForce RTX 3080, Windows/VS 2022 Debug build, 1920x1080 offscreen HDR reference,
3 prepare/encode workers. Each case warms 8 frames, then measures 120 frames without readback. The GPU
query reads occur only after frame fence completion; shader compilation, CPU sky evaluation and frame
preparation are outside these GPU intervals. Validation remains enabled. This is one machine/run, not
a shipping performance guarantee. Query methodology follows the native
[Vulkan query rules](https://docs.vulkan.org/spec/latest/chapters/queries.html) and
[DX12 timestamp/frequency contract](https://learn.microsoft.com/en-us/windows/win32/direct3d12/timing).

Total frame GPU milliseconds (p50 / p95):

| Case | Vulkan dynamic | Vulkan render-pass | DX12 |
|---|---:|---:|---:|
| Clear, 32/4 | 9.04 / 11.67 | 9.73 / 12.87 | 16.96 / 19.98 |
| Clouds, 32/4 | 16.26 / 17.59 | 15.58 / 17.10 | 20.29 / 24.72 |
| Clouds, 96/16 | 156.79 / 162.85 | 157.50 / 164.21 | 162.63 / 174.64 |
| Clouds, direct beams off, 32/4 | 1.66 / 4.60 | 1.69 / 5.00 | 6.91 / 11.75 |
| Clouds + fog, 32/4 | 19.54 / 20.45 | 19.40 / 20.42 | 23.52 / 24.36 |
| Clouds + 1024 sprites, 32/4 | 17.19 / 18.67 | 17.28 / 18.98 | 21.76 / 22.57 |

Sprite-pass p50/p95 is 1.216/1.222 ms, 1.222/1.226 ms and 1.416/1.448 ms respectively.
Per-pass T/S, opaque and tone-map values are in `weather-p1-gpu-metrics.json`. Direct-beam-off is an
ablation of direct scattering plus incoming visibility, not an independently timestamped inner shader
loop. It points to nested incident-light integration as the principal cost. Each physical composite now
has its own label/pass; Vulkan can still merge compatible render passes into subpasses.

The observed transient pool is 24,948,764 bytes (23.79 MiB), stable across these warmed cases. Query
payloads are 144 bytes Vulkan / 288 bytes DX12, rising to 176/352 bytes with sprites. These counts exclude
driver query allocation granularity, persistent shader/material assets and other allocations; they are
not whole-device VRAM totals. Query allocations retire with frame ownership and are off by default.

Selected tiers: 32/4 is a functional editor preview tier; 96/16 is an expensive reference tier. Neither
is accepted as a 1080p/2 ms production tier. The next optimization candidate is cached incident-air
transmission followed by reduced-resolution cloud scattering; implementing LUT/froxel/history systems
is not silently included in this P0/P1 delivery. The high tier got more expensive with added lighting
and density detail; no across-the-board speedup is claimed.

### Editor and reproducibility status

The checked-in `engine/weather/samples/weather.skyproj` and its serialized World load the environment,
sun and moon without external assets. The sample README records clear/cloud/fog/day-cycle controls,
simulation/precipitation setup and native infinite-ground captures. It is a sky sample, not a bundled
rain/snow ParticleEffect asset pack.

Two new EditorShellTest cases exercise actual ReflectedFormView bindings and CommandService: cloud/fog/
day-cycle editing, undo/redo, dirty state, WorldDocument save/load and two Play World restarts; Weather
World-config rain/snow rates, pause and time-scale persist after reload. The renderer-adaptor sample test
also saves through the engine serializer, reloads, and reattaches sun/moon/environment after two resets.
An actual 24-frame SandboxEditor run loaded this World, all four Weather modules and presented frames.

Desktop mouse walkthrough remains unverified: the computer-use JavaScript runtime failed to initialize
twice (including a reset) with `failed to write kernel assets: path not found`. Automatic form/document
tests are not reported as mouse interaction. The requested early viewport readback did not finish before
the 24-frame exit. WQ-07 therefore retains an explicit desktop/complete precipitation-authoring gate.

Dependency preflight still reports eight metadata discrepancies and zero missing checked outputs.
Disposition: miniaudio/recast/enet are unchanged, unrelated to weather transport; their metadata is not
rewritten to falsely certify a rebuild. Slang has stale build metadata but is the actual compiler used by
the native three-backend shader matrix. Vulkan headers/nanosvg/OpenSSL/CPython have no build records;
actual Vulkan/editor builds validate the first two for this checkout, while OpenSSL/CPython are outside
weather's rendering acceptance. No unrelated dependency upgrades or metadata fabrication were made.
This establishes this checkout's tested binaries, not a clean third-party bootstrap guarantee.

### Final checks

- Existing VS 2022 cache and `D:/Code/Engine/sky_3rd/Win32` preserved; base HEAD `d86d48e5` plus the
  uncommitted weather implementation. Actual Weather.World/Render/Particle, Particle.Render, Aurora
  backends/pipeline and SandboxModule/SandboxEditor build successfully (`weather-final-build.log`).
  No commit, archive, plugin conversion or existing directory move was performed.
- 268 CPU/integration/editor gtests pass across Weather's eight test executables, Weather.ModuleTest,
  Particle.RenderTest/WorldTest, Aurora.PipelineTest and EditorShellTest. The renderer contract executable
  also exits successfully. Logs are `final-<target>.log`; the two new editor cases also have a focused log.
- Final weather native run: **103/103 pass**, 581.7 s including setup/compilation and the two remaining
  backend benchmarks/capture fixtures. No `[ERROR]` messages. The preceding final Vulkan dynamic capture/
  benchmark run passed six tests. `weather-final-native.log`, `weather-p1-quality.log` and 63 final PPM/PNG
  artifacts record the evidence. Repeated OBS-hook API-version warnings are environmental validation
  warnings, not hidden errors.
- Aurora.RHITest: **177/177 pass**. Expanded frame/backend regression initially passed 166/170; four
  Vulkan cases exposed uninitialized compute `Shader::Descriptor` unions in existing test fixtures.
  The two descriptors are now value-initialized. Focused rerun passes **5/5**, including the DX12 caller
  of the shared fixture. These changes are test initialization only; no failing assertions were removed
  or weakened. Logs: `weather-final-rhi.log`, `weather-final-frame.log`, `weather-frame-repair-test.log`.
- Source ownership: **26/26 pass** with a writable test TEMP/TMP; final configure and ShaderHeaders.Check
  pass. OpenSpec strict validation passes. `git diff --check` has no whitespace errors (Git reports the
  repository's normal future LF-to-CRLF conversion notices for generated shader headers).
- The 180-frame editor retry also loads the sample and presents, but produces no viewport PNG before
  shutdown. This remains recorded as unsuccessful screenshot capture, alongside the independent native
  images; it is not presented as a desktop walkthrough. No operating-system mouse interaction succeeded.

P0 and WQ-04/05/06/08 have acceptance evidence. At this stage WQ-07's desktop/full
precipitation-authoring gate was explicitly open; the follow-up below completes its persisted asset path.
The current run does not claim all P0/P1 gates
are closed. The third-party preflight limitation above also remains visible.

## WQ-07 persisted precipitation follow-up (2026-11-13)

The sample now includes real `rain.particle` / `snow.particle` sources, stable asset UUIDs, cook settings
and engine-serialized `rain.world` / `snow.world`. Both use the existing CPU sprite renderer, 1024-particle
capacity, camera-relative spawning, 1.5 m/s wind and 0.003 kg/m2/s water-equivalent precipitation. These
are functional sprite effects; dedicated streaks, soft intersections and shelter remain P2. The sample
README includes build, cook, Play and regeneration commands. Products/cache remain generated artifacts.

Two parameterized EditorShellTest cases exercise ParticleDocument's real filesystem storage (no mock
storage or ParticlePreviewEffectRegistry): edit capacity, undo/redo, atomic save, queued editor cook,
product-only reload after resetting AssetManager, then restore/save/recook the original capacity. Actual
reflected forms author Weather, Particle and precipitation bindings; WorldDocument saves/reloads them,
and each rain/snow World starts Play twice from cold product state. Published particle frames contain
finite instances in the expected camera-relative volume with a Weather input stamp.

The real offline tool exposed missing Weather schema owners. AssetTool now loads Weather.World,
Weather.Render and Weather.Particle with their existing metadata dependencies, guarded by their existing
build targets. It does not initialize an Aurora renderer/device. No reflection duplication, new module
target, directory relocation or reverse dependency from Weather core was introduced.

A real editor Play run also exposed the inline World's missing Particle config: World::LoadJson entered
an absent `config` object and hit the legacy classId assertion. It now uses the registered default when
the config is omitted; absent/wrong-type defaults return an explicit error. Two Framework regressions
cover default success and both failure cases. ParticleWorldConfig reflection is reused from the existing
adaptor implementation, with Particle.World remaining its sole production metadata owner. The sample
generator now uses that production schema and saves the Particle config explicitly.

Final follow-up evidence:

- Existing VS cache configured successfully; Framework, real Weather/Particle modules, Particle.Editor,
  Particle.Builder, AssetTool, SandboxModule and SandboxEditor build. Logs:
  `weather-precip-configure.log`, `weather-precip-final-build.log`, `weather-assettool-build.log`.
- **451/451** gtests pass: FrameworkTest 283, EditorShellTest 152, Particle.WorldTest 8,
  Weather.ParticleTest 7 and Weather.ModuleTest 1. The new persisted rain/snow cases are included in 152;
  logs are `weather-precip-<target>.log`. The earlier 268-test count belongs to the preceding matrix.
- Source-ownership checks pass **26/26** after the test/tool link changes; OpenSpec strict validation
  and `git diff --check` pass. Logs: `weather-precip-ownership.log`, `weather-precip-openspec.log`,
  `weather-precip-diff-check.log`. Shader behavior is unchanged by this follow-up.
- Real `AssetTool --cook-all --platform windows` produces **10 products, 0 failures**, including the
  three sample Worlds, both effects and the deployed engine resources. A subsequent `--audit-products`
  verifies all three World roots and their dependency closure without source access. Logs:
  `weather-sample-cook.log`, `weather-sample-audit.log`.
- Real SandboxEditor opens `rain.world` (360 bounded ticks) and `snow.world` (2400), enters PIE Play,
  presents and exits successfully without errors/assertions. `weather-editor-rain.log` and
  `weather-editor-snow.log` record these checks. They establish startup/Play, not a visual walkthrough.
- Viewport PNG readback still times out, including the snow retry requested at tick 1200. No editor
  screenshot was produced. Both computer-use and CUA initialization fail before window connection with
  `failed to write kernel assets: path not found`; no OS mouse interaction succeeded.

WQ-07's persisted asset and automated authoring portions are now complete. Its desktop interaction and
viewport-observation gate was still unchecked at that point. The viewport follow-up below supersedes
the capture failure; earlier native images and performance measurements remain separate evidence.

## Desktop diagnostics and actual viewport capture (2026-11-13)

Desktop automation fails before user JavaScript executes: both `1 + 1` and `nodeRepl.write(1 + 1)`
return `failed to write kernel assets: path not found (os error 3)`. Resetting node_repl and CUA, then
retrying, produces the same result. CUA's `getState()` never connects to Windows. The bundled Node
executable runs independently (v24.22.1), and the workspace, visible temp roots and Node executable
exist. Desktop logs report the node_repl MCP service ready. This narrows the fault to the tool host's
kernel-resource preparation/path handling, before loading `@oai/sky`; it is not an observed engine,
shader or window-activation failure. The error omits the failing child path, so a stale/removed temp
directory remains a hypothesis, not an established cause. No Codex config/cache/security changes were
made and no logs were transmitted. A fresh app/tool-host process is the next recovery attempt; its
success has not been verified. Official general recovery/log guidance:
[OpenAI troubleshooting](https://learn.chatgpt.com/docs/reference/troubleshooting).

The engine capture failure is separate and now resolved. `--frames` counts CPU main-loop iterations;
the previous 24/180/360/2400-loop runs could exit before initial GPU frames completed. The old screenshot
timeout also counted CPU ticks and incorrectly suggested occlusion before the request reached a packet.
An extended run produced a real PNG, proving the readback path worked. The editor capture now waits for
FrameCompleted receipts with nonzero GPU submission serial, through its existing event observer. It
uses a 60-second wall-clock deadline, and `--quit-after-screenshot` exits after readback/write or failure.
Renderer event ownership and Weather core dependencies are unchanged. Capture state resets on Init.

SandboxModule/SandboxEditor/SandboxProjectTest build successfully (`weather-capture-build.log`), and
SandboxProjectTest passes **15/15** (`weather-capture-project-test.log`). Real editor Play capture runs
for weather/rain/snow on Vulkan and DX12 pass **6/6**, each after at least 60 completed GPU frames. Each
writes a fresh 1334x425 PNG, exits with code 0, and has no `[ERROR]` or assertion in its stdout/stderr.
Per-run elapsed startup/capture/exit times are 12.0/16.2/19.2 seconds Vulkan and 10.2/16.6/20.3 seconds
DX12; these are automation run times, not GPU performance measurements. Files and logs are under
`cmake-build-debug/weather-editor-verified/{weather,rain,snow}-{vulkan,dx12}.{png,log,err}`.

Four additional Vulkan captures (clear, fog, sunset at 17.5h, night at 0h) pass with the same 60-GPU-frame
warmup and automatic exit, bringing real editor captures to **10/10**. Verification-only World JSON
variants are in that directory's `worlds/`; the saved sample is unchanged. These cases take 10.1/10.4/
10.7/10.3 seconds respectively and contain no errors/assertions. All ten PNG sizes/hashes and upper-half
display RGB means are recorded in `captures.json`. Visual inspection confirms the cloud-off sky,
fogged horizon, sunset and dark night sky. The authored below-horizon background is intentionally static
in this sky-only fixture; it is not a lit ground surface. Cloud wind and particle simulation advance in
real time, so separate backend runs are not asserted to be pixel-identical.

Images visibly confirm sky/cloud and rain/snow sprite composition in the real viewport. The samples
remain functional billboard effects with a white fallback texture, so square rain/snow shapes and coarse
preview cloud detail are visible. These captures do not certify final precipitation art quality or turn
P2 streak/soft-particle work into a completed feature. The sky-only sample has no opaque ground plane;
infinite-ground/reference-lighting evidence remains in the native production-Lit fixture.

Viewport observation is no longer blocked by the desktop tool. OS mouse interaction remains unverified,
so WQ-07 is still unchecked rather than treating command-line captures as a mouse walkthrough.
Reproduce the new checks with `--gtest_filter=*NeutralGrayExposure*:*GroundReferenceTracks*`; for captures,
set WEATHER_CAPTURE_DIR to an existing directory and use
`--gtest_also_run_disabled_tests --gtest_filter=*DISABLED_LightingReference1080p*`.

## Physical-lighting review and implementation (2026-11-14)

The user requested physical lighting followed by review plus gap completion. Earlier relative-lighting
screenshots and P0/P1 task checks do not certify this extended acceptance.

Review found and corrected:

- Relative celestial values and exposure had no explicit photometric contract. New opt-in Lux/Candela
  and EV100 modes share a declared scene-linear scale; old source fields receive explicit legacy defaults.
- Production direct lighting lacked microfacet reflection and used range-only punctual attenuation.
  The production Lit path now uses GGX/Smith/Schlick, reciprocal dielectric diffuse transmission and
  physical inverse-square falloff, with explicit legacy intensity/range behavior retained.
- Surface sky light was an air-only uniform hemisphere estimate. Per-view transient sky probes now
  supply directional diffuse and roughness-prefiltered specular; authored IBL overrides the group.
- Surface direct light ignored cloud optical depth. It now consumes the shared medium visibility path.
- Physical celestial beams inherited a second artificial near-horizon fade. Lux beams now remain
  constant before atmospheric/planetary visibility; legacy authoring retains its original fade.
- Physical sky still emitted the authored below-horizon blue background, and tiny celestial radii
  collapsed cosine-based disk thresholds. Atmospheric ground emission is zero and disks use stable
  chord-distance tests with projected-solid-angle normalization.
- Half-precision HDR could overflow on the solar disk. Explicit physical EV100 views use RGBA32F.
- World cook bypassed JSON enum validation and rejected old source objects missing new fields. Opt-in
  enum ranges now cover cook/capture/cold products; only explicitly defaulted new fields may be absent.
- Invalid runtime celestial input could retire the last valid light, and invalid exposure could reset
  an otherwise valid physical view. Extraction now reports the error and retains valid state with
  World/component ownership; removal, World replacement and reset clear the retained environment.
  Retained image UUIDs are resolved again against the current resource revision/device epoch.
- Bounded-enum capture now copies into a correctly typed underlying integer before serialization,
  avoiding reads of enum storage through an aliased primitive pointer.

Architecture review: existing owners/targets remain, Weather core has no Aurora/camera/GPU dependency.
The probe uses frozen per-view medium/camera inputs, separate raw and convolved images, and individually
written specular mips before sampling the complete mip range. Uniform bindings copy their input bytes;
the existing graph retains images, samplers and shaders through GPU retirement. There is no mutable
cross-view sky cache. The dynamic-sky condition also enables the generic `IBL` pipeline variant.

GPU review: a view needing dynamic sky and DFG executes nine raster passes, 8192 raw medium rays,
32768 diffuse and 182784 specular texture samples, and 524288 DFG samples. Its image descriptors contain
379520 bytes (0.362 MiB) of logical RGBA32F data, not actual allocation or whole-device memory. DFG is
recomputed per view and frame; pooled backing reuse does not cache the integral. Directional surface
visibility additionally costs 8-16 air cells and up to `6 * lightSteps` local-medium cells per lit pixel
and light. Actual final GPU measurements are required; previous relative-lighting timings do not
measure this implementation.

Initial validation before the final persistence amendments passed 471 CPU/resource tests (including
55 Pipeline and 93 Adaptor cases), 26 source-ownership checks and strict OpenSpec validation. Cold
native initialization exceeded the old 15-second fixture budget when preparing new probe programs;
pure-sky views now skip unused probe preparation, and only first-frame cold initialization gets a
60-second allowance. Ongoing frame checks keep their original bounds. A Win32 macro collision in new
enum/test names was corrected; a single invalid COMDAT object linked successfully after regenerating
only that object, without source ownership or build-structure changes.

Final independent review also found two generic IBL corrections: authored specular IBL without Weather
still reached the constant `(1,0)` missing-DFG fallback, and the 128-tap DFG quadrature could exceed the
single-scattering white-conductor bound. Read-only numerical evaluation of the 64x64 LUT texel grid
found `max(A+B)=1.03731145` at `NoV=0.0078125`, roughness `0.5546875`. The corresponding white-dielectric
maximum was `0.98668303`. The follow-up generates a missing DFG independently of Weather and bounds its
A/B sum by proportional normalization. These corrections require the new integrated native regressions;
the numerical review is not a GPU pass claim or a clamp on valid HDR scene radiance.

Reference interpretation: the 2%/18%/90% cards are production Lit linear baseColor inputs, not measured
total reflectance after the dielectric coating. The independent known-luminance EV100 reference yields
109 at EV10, 81 at EV11 and 141 at EV9 after Reinhard and one sRGB conversion. The solar test checks center
radiance and FP32 retention, not integrated disk flux; softened disk edges remain an approximation.
Finite-resolution distant probes omit local geometry, parallax and ground bounce. Existing volume fill
and the extra cloud-scattering order are still bounded approximations.

The current physical-lighting persistence run confirms **EditorShellTest 152/152**, sample cook
**10 successful products / 0 failures**, and successful product-only dependency closure audit for all
three sample World roots. Evidence is under `cmake-build-debug/weather-physical-final/` in
`EditorShellTest.log`, `sample-cook.log` and `sample-audit.log`. Final follow-up results are recorded below;
these earlier persistence checks alone did not certify native behavior.

The first integrated physical native run exposed a real format-chain blocker: FrameGraph rejected
RGBA32F before native allocation. The fix adds single-sample RGBA32F render/sample/copy validation and
backend capability checks, and uses existing format metadata for 16-byte copy rows and transient-pool
accounting. Previously the pool's half/otherwise ternary would charge only four bytes for this new
format. The CPU regression checks the full 64-byte range of a 2x2 FP32 copy, padded/misaligned rejection
and unsupported FP32 MSAA. The existing native FrameTransient fixture adds a two-mip/two-layer image:
639 bytes must fail before allocation, 640 must succeed, and upload/readback must retain 100000.0 and
negative float values. The coordinated runs below verify these cases. Metal already uses format-aware row/slice pitches and
has the native RGBA32F mapping, but was not executed on this Windows host. Authored image formats and
the final RGBA8 screenshot API are unchanged.

## Final physical-lighting acceptance (2026-11-14)

All evidence in this section is under `cmake-build-debug/weather-physical-final/`. Existing VS2022 cache,
Debug configuration and third-party root were retained. Real Framework, Aurora pipeline/adaptor,
Vulkan/DX12, Weather modules, AssetTool, SandboxModule and SandboxEditor build successfully; final logs
include `review-build.log`, `rgba32-build.log`, `rgba32-tests-build.log` and `final-build.log`.
No new target or directory relocation was needed for the physical-lighting follow-up.

| CPU/resource/editor check | Passed |
|---|---:|
| WeatherTest / Weather.InterfaceTest / Weather.AssetsTest / Weather.RenderTest | 9 / 12 / 4 / 6 |
| Weather.RenderAdaptorTest | 9 |
| FrameworkTest | 284 |
| Aurora.AdaptorTest: SceneBridgeTest and ScenePhysicalLightingJson | 14 |
| Aurora.PipelineTest: SceneViewSettingsTest | 7 |
| Packaged physical-probe shader programs: SPIR-V / MSL / DXIL | 3 |
| Aurora.RHITest | 178 |
| EditorShellTest | 152 |

The focused final CPU/resource/editor matrix totals 678 distinct cases, not the entire repository test
suite. `review-*.log`, `review-probe-shaders.log` and the original per-target logs record it. Source ownership
passes 26 checks, strict OpenSpec validation passes, changed/new C++ files are ASCII, and diff whitespace
checks pass. Source cook and product-only audit pass again after the final persistence changes:
`sample-cook-final.log` records 10 products/0 failures; `sample-audit-final.log` verifies all three roots.

**42/42 focused native regressions pass** across Vulkan dynamic, Vulkan render-pass and DX12:

- `physical-renderer-native-fixed.log`: 21 cases covering production physical direct lighting,
  inverse-square falloff, metal/roughness response, white-furnace bounds, independent generated DFG,
  authored overrides, per-view/queued sky state, native geometry shadows and FP32 budget/copy behavior.
- `physical-weather-native.log`: 21 cases covering physical background emission, sun/moon convention,
  incident atmospheric transmission, known-luminance EV100, solar disk FP32 range/small angular radius,
  light/exposure reciprocity and cloud optical-depth attenuation of production ground.

The earlier broad Weather run was stopped after 35 passing cases to integrate review fixes; it is not
a 114-case pass claim. Initial native failures exposed the real FP32 format gap plus two test fixture
issues (missing compiler registration and unused material aliases). Cold first-frame shader preparation
has a 60-second fixture budget; ordinary subsequent frames retain their previous bounds. All relevant
failing cases were rerun successfully in the final focused matrix.

`physical-captures.log` passes 3 backend capture cases and writes **15 real 1920x1080 images**:
`physical-{clear,clouds,sunset-fixed,sunset,night}-{0,1,2}.png`. Conversion from native PPM to PNG changes
no lighting or pixels. Noon uses 120000 lux/EV100 15, evening compares EV100 15 and 12, and moonlit night
uses 0.25 lux/EV100 -2. The six analytic spheres exercise dielectric/metal response at roughness
0.08/0.35/0.8. They do not cast mesh shadows in this fixture; native mesh shadows have separate coverage.
The two Vulkan paths match exactly in all five images. DX12-versus-Vulkan mean absolute byte differences
range from 0.014 to 1.102; the largest individual channel difference is 73, so cross-API pixel identity is
not claimed. Dimensions, SHA256 and per-case comparisons are in `physical-captures.json`.

Visual inspection confirms sky reflection, roughness-dependent highlights and day/evening/night response.
Downward mirror reflections and shaded sphere hemispheres remain dark because the sky probe excludes
local geometry and ground bounce. These are lighting references, not a complete GI or precipitation-art
showcase; the physical unit/exposure contract does not make those missing transport paths implicit.

### Physical GPU cost

`physical-gpu-profile.log` passes all 3 backend cases; `physical-gpu-profile.json` records each pass.
RTX 3080, 1920x1080, Debug/validation enabled, 8 warmup plus 120 measured frames per profile/backend,
no readback during measurement. Repeated specular-mip intervals are summed per frame before percentiles.
Values below are total-frame GPU p50/p95 milliseconds, including the scene and tone mapping.

| Profile | Vulkan dynamic | Vulkan render-pass | DX12 |
|---|---:|---:|---:|
| Clear | 6.83 / 9.94 | 5.25 / 10.75 | 20.32 / 23.14 |
| Cloud 32/4 | 24.57 / 34.72 | 23.59 / 28.64 | 22.52 / 25.46 |
| Cloud 96/16 | 187.14 / 206.35 | 174.94 / 199.44 | 169.08 / 178.55 |
| Cloud, direct beams disabled | 2.55 / 4.98 | 2.01 / 6.36 | 8.11 / 13.90 |
| Cloud + fog | 22.63 / 25.47 | 21.32 / 21.98 | 25.36 / 26.35 |
| Cloud + 1024 sprites | 24.21 / 29.95 | 19.71 / 20.66 | 25.23 / 27.04 |

Peak accounted transient-pool storage is 41917060 bytes (39.98 MiB) for this sequential workload;
timestamp payload is 240/272 bytes Vulkan and 480/544 bytes DX12. Pool accounting is logical image/buffer
payload, excluding native allocation padding and whole-device memory. The probes themselves contain
0.362 MiB/view; the 1080p physical HDR color target alone contains 31.64 MiB.
These measurements establish a preview tier and an expensive reference tier. They do not meet the
1080p/2 ms ambition or establish a shipping 60-fps tier. Incident-light integration and reduced-resolution
or temporal volume rendering remain the main performance work; API timings are not a controlled
clock/Release benchmark. Metal has shader-compilation evidence only.

### Physical sample editor acceptance

The final physical sky/rain/snow Worlds pass **6/6 actual editor Play captures**, Vulkan and DX12, after
60 completed GPU frames. Each final run writes a fresh 1334x425 PNG, exits with code 0 and has no error
or assertion in stdout/stderr. Results are under `editor/{weather,rain,snow}-{vulkan,dx12}.png`;
`editor/captures.json` records dimensions, hashes and log checks. Vulkan startup/capture/exit takes
10.87/15.75/18.11 seconds; final DX12 runs take 9.15/14.56/17.94 seconds. These are automation wall times,
not rendering performance measurements.

The first sandboxed DX12 editor attempt stalled without producing a PNG and was stopped. An isolated
non-sandboxed retry completed successfully in 9.15 seconds; both subsequent DX12 precipitation runs also
passed outside that sandbox. The initial stall's underlying cause was not established, so it is neither
counted as a pass nor presented as a diagnosed engine defect. Its log is retained as `weather-dx12.log`;
the successful retry uses `weather-dx12-retry.log`. No production workaround was added for that attempt.

Visual inspection confirms physical sky/cloud composition and the existing rain/snow billboard path.
The editor sample has no ground geometry, so the physical below-horizon background is black; the native
reference provides the lit ground. Rain/snow retain square fallback sprites and are not final physically
lit precipitation art. Desktop mouse interaction remains unverified because the previously diagnosed
tool host cannot initialize; WQ-07 therefore remains open. No commit or OpenSpec archive was performed.

## Budget assessment and behavior-preserving cleanup (2026-11-14)

The user requested a 2-3 ms feasibility assessment against mature engines before changing the runtime
algorithm, together with code cleanup. The current direct-integrated weather has not met that budget.
The assessment in `docs/features/weather-system-design.md` uses the existing per-pass JSON and primary
UE/Unity/Guerrilla sources. No new GPU performance result is claimed by this cleanup.

`SceneEnvironmentRenderer` is private to the existing Aurora pipeline target. It contains the former
environment shader/sampler preparation and graph construction; the scene feature retains orchestration,
device-epoch validation and retirement. Static comparison preserved the original build-method content
apart from qualification, formatting and removal of a thin `UniformData` wrapper. Probe dimensions,
sample budgets, formats, authored-image precedence, profile labels and failure publication are unchanged.
An independent code review found no new lifecycle or transactional regression.

`MediumTransport.slang` and Weather `Environment.slang` were formatted using the repository style.
A before/after comparison removing only whitespace verified that all other characters were identical.
No shared shader declaration, module ownership, target or directory was changed.

Validation completed using the existing VS2022 Debug cache and third-party path:

| Check | Result / evidence under `cmake-build-debug/` |
|---|---|
| CMake configuration | Passed; `weather-cleanup-configure.log` |
| Actual libraries/modules/editor and test targets | Passed; `weather-cleanup-build-retry.log` |
| Pipeline tests, including three shader targets | 55 passed; `weather-cleanup-pipeline-tests.log` |
| Weather render contracts | 6 passed; `weather-cleanup-render-tests.log` |
| Dynamic sky, authored IBL and DFG native regression | 9 passed across Vulkan dynamic/render-pass and DX12; `weather-cleanup-native-probes.log` |
| Physical fog and depth clipping native regression | 3 passed across the same backends; `weather-cleanup-native-medium.log` |
| Source ownership | 26 passed, using a workspace-local Python temporary directory |
| ShaderHeaders.Check, strict OpenSpec validation and diff whitespace | Passed |

The first sandboxed MSBuild attempt stalled at `Checking File Globs` without compiler diagnostics.
Only its verified process tree was stopped; the same cache built successfully outside that sandbox.
The first source-ownership invocation could not create its sandbox temporary files and ran zero tests;
rerunning with a workspace-local temporary root passed all 26. Neither failed invocation is counted as
validation evidence. No engine workaround or performance change was introduced for these tool issues.

The review's three P2 corrections remain open in task 11.3. LUTs, reduced-resolution integration,
temporal history and paired weather-cost acceptance remain open in tasks 11.4-11.5. This cleanup does
not certify 2-3 ms, native Metal, a full repository test run, or the remaining desktop mouse walkthrough.

## P2 corrections before optimized rendering (2026-11-14)

The three review findings were corrected and verified before starting the optimized path:

- Persistent `ParticleComponentData` metadata now supplies defaults for the four newly added fields.
  A legacy JSON World is cooked, encoded, reloaded without its source and instantiated through the
  real Particle subsystem. Missing original required fields still fail without replacing valid output.
- A physical medium selects FP32 scene color with either relative or EV100 exposure. A vacuum solar
  disk test independently calculates irradiance divided by projected solid angle, exposure and display
  mapping; both legacy intensity and lux exceed the FP16 limit before exposure and retain their energy.
- Native frame compilers check format capabilities before transient allocation. Blending depends on
  actual live draw state; FP32 filtering depends on active overlapping-stage samplers. DX12 distinguishes
  normal filtering from comparison sampling. Metal queries FP32 filtering and only reports FP32 blending
  for the documented Apple2/Mac2 families. Unknown older families fail explicitly.

The filtering check is deliberately conservative where reflection lacks image/sampler pairing: an FP32
Load/nearest image sharing a stage with a different linear sampler can return Unsupported. No capability
is inferred merely from image creation. Native Metal execution remains unverified.

The existing VS2022 Debug cache built `Aurora.RHITest`, both Windows RHI modules, `Particle.WorldTest`,
`Particle.World`, `Weather.NativeTest`, `Weather.Render` and `Aurora.Render` successfully. Logs under
`cmake-build-debug/`: `weather-p2-build.log`, `weather-p2-Aurora.RHITest.log` (180 passed),
`weather-p2-Particle.WorldTest.log` (10 passed), and `weather-p2-native.log` (12 passed across Vulkan
 dynamic/render-pass and DX12: physical fog, known-luminance exposure, EV100 solar disk and relative
exposure solar disk). These results precede LUT/reconstruction edits and do not validate those edits.

### First optimized-path verification and remaining budget (2026-11-14)

The shared atmospheric table and quarter-width/quarter-height integration passed the initial Windows
matrix before adding cloud-column reuse. Build evidence: `weather-realtime-build.log` and
`weather-realtime-regression-build.log`. Pipeline 56, Weather render 6, Particle render 7 and one shader
program test passed; the latter compiles all four Weather entries for SPIR-V, MSL and DXIL. The initial
15 native cases passed on Vulkan dynamic/render-pass and DX12: full-resolution vacuum disk, homogeneous
fog/depth boundaries, one-pixel foreground, camera cut/resize/reference switching, and physical surface
illumination/exposure reciprocity. Logs: `weather-realtime-*.log`. These results do not cover later
cloud-cache or reconstruction revisions unless their subsequent verification explicitly says so.

Independent table validation (`weather-lut-numeric.json/.py/.log`) compared 7180 rays with an 8192-step
double reference. With the documented Earth coefficients, 64-step FP32 generation, FP16 optical-depth
storage and manual bilinear reads gave maximum absolute transmission error 0.0005244 and p99 0.0003292.
The sampled 8192/16384-step reference difference was 7.15e-9. Thin density layers below 32 times the
first altitude-cell spacing fall back to the original integrator (about 649 m under the Earth profile).
This prevents unresolved table reuse; it does not improve the old eight-step thin-layer quadrature.
The mapping follows Bruneton's original distance/rho parameterization:
https://ebruneton.github.io/precomputed_atmospheric_scattering/atmosphere/functions.glsl.html

Short paired GPU tests did not meet 2-3 ms and are retained as intermediate diagnostics. The initial
strict depth threshold caused about 11% of a simulated ground viewport to fall back to direct integration.
The revised classifier predicts continuous-plane device depth, converts prediction errors back to world
distance, and checks local curvature before allowing reuse. The one-pixel foreground test guards against
reintroducing background fog through a permissive absolute depth threshold.

The Release test uses the same CMake cache, native source compiler and production default shader options;
it does not insert a test-only optimization wrapper. Forty pairs after 64 warmup pairs, Vulkan dynamic,
1080p/120000 lux/EV15/no validation, produced these intermediate weather increments in milliseconds:

| Scene | p50 | p95 |
|---|---:|---:|
| Clear | 3.790 | 5.354 |
| Cloud | 4.854 | 6.309 |
| Fog | 2.825 | 3.665 |
| Cloud + fog + 1024 rain sprites | 6.053 | 6.890 |

Evidence: `weather-realtime-profile-release.log`, `weather-profile-release-clocks.csv`. NVIDIA's
read-only monitor showed frequency transitions; Debug runs often stayed around 1000 MHz with reduced
memory clocks, while later Release samples reached P0, 1710-1770 MHz and 9501 MHz memory. No clocks or
power settings were changed. These timings remain diagnostic, not final tier acceptance. Slang's default
optimization is level 1, not an inferred GPU O0 from the C++ Debug configuration:
https://docs.shader-slang.org/en/latest/external/slang/docs/command-line-slangc-reference.html

The next implementation stage shares below-cloud directional optical depth among surface, volume and
Particle consumers. Actual cloud-interior and out-of-domain queries retain direct integration. Final
performance and image acceptance remains open; none of these intermediate results certifies 2-3 ms.

### Shared cloud cache and analytic fog follow-up (2026-11-14)

The renderer now shares a 256x256 per-view cloud optical-depth image between sky probes, surfaces,
Weather and Particle. Its Sun/Moon columns retain spherical intersections and the original light-step
footprint. Cache queries reject cloud interiors, out-of-domain positions, unresolved noise scales,
invalid neighbors and incompatible footprints. Noiseless height-fog light paths use the same density
model's analytic optical depth in realtime mode; reference/noisy fog retains midpoint sampling.
Along-ray distance and base-relative height avoid losing short light paths at large coordinates.
The full-resolution solar/lunar disk retains directly integrated transmission. Reconstruction weights
now use the actual snapped sample locations, including non-divisible viewport dimensions.

This does not change Weather core dependencies or physical units. `referenceMedium` and all cache
resources are renderer-owned; there is no temporal history, cross-view handle reuse or hidden light
intensity/exposure reduction. Existing source persistence and public module locations are retained.

Evidence before the final full regression:

- `weather-cloud-build.log`, `weather-cloud-release-build.log`, `weather-cloud-regression-build.log`,
  `weather-final-debug-build.log`, `weather-analytic-release-build.log`: affected actual modules,
  SandboxModule/SandboxEditor and Debug/Release native harness build successfully.
- `weather-cloud-pipeline.log` plus `weather-cloud-pipeline-write.log`: 56 pipeline cases pass after
  rerunning one sandbox-denied temporary-directory index write with normal filesystem access.
- `weather-final-pipeline.log`: 51 non-Vulkan-fixture pipeline cases pass on final shader staging,
  including packaged atmosphere/cloud/probe programs for SPIR-V, MSL and DXIL.
- `weather-final-programs.log`: Weather's packaged reference/integrate/resolve entries compile for
  all three shader targets. This is compiler coverage, not native Metal validation.
- `weather-cloud-render.log`, `weather-cloud-particle.log`, `weather-cloud-weather-adaptor.log`:
  6 Weather render, 7 Particle render and 9 Weather adaptor tests pass.
- `weather-cloud-adaptor-normal.log`: all 95 Aurora adaptor tests pass. The earlier sandbox run's
  29 failures were asset/shader temporary-directory writes; no production workaround was added.
- `weather-analytic-native-smoke.log`: 12 native cases pass across Vulkan dynamic rendering,
  Vulkan RenderPass2 and DX12, covering low sun, independent height-fog quadrature, cloud-cache
  interior/exterior ground points and an in-cloud camera. Vulkan validation/D3D12 debug layers are on.
- `weather-cloud-cache-numeric.json`: 10,000 default-domain cloud queries against the same direct
  light-step integration have maximum transmission error 0.000303; this does not bound arbitrary
  authored clouds. Small-scale and invalid-dimension guards are tested separately.
- `weather-fog-analytic-numeric.json`: 13 edge cases and 20,000 randomized cases pass. Maximum
  FP32-vs-FP64 transmission error is 2.027e-5; fixed cases also use dense midpoint quadrature.

The deployed files, not repository paths, are consumed by native tests. `ShaderResources.Stage`
must run after shader-only changes; source/staged SHA-256 equality was checked before the final
native run. `weather-analytic-profile-release.log` was collected before that refresh and therefore
still measures the earlier cloud-cache version, despite its filename. It is not analytic-fog evidence.
That run also exposed a harness BUSY/backpressure assumption; the harness now retries the retained
packet with its existing bounded wait and reports REJECTED/renderer failures explicitly.

#### Current paired GPU result: budget not accepted

`weather-final-profile-release.log` contains 120 measured on/off pairs after 256 warmup pairs for
each scene and backend, with unchanged 1920x1080 production ground, 120000 lux, EV100=15 and RGBA32F.
Rain includes clouds, fog and 1024 sprites. The compiler is production Slang 2026.19 with default
options; validation is disabled only for profiling. All three profiling cases complete successfully.
The last base-relative-height precision fix is algebraically identical for these baseHeight=0 scenes.

| Scene | Vulkan dynamic p50 / p95 ms | Vulkan RenderPass2 p50 / p95 ms | DX12 p50 / p95 ms |
|---|---:|---:|---:|
| Clear | 1.270 / 1.552 | 3.905 / 4.747 | 11.094 / 13.866 |
| Cloud | 4.210 / 6.327 | 4.371 / 6.274 | 26.489 / 28.224 |
| Fog | 4.511 / 5.513 | 2.534 / 3.149 | 14.192 / 15.852 |
| Cloud + fog + rain | 4.763 / 5.288 | 5.435 / 6.158 | 13.723 / 31.662 |

These are the actual recorded intervals, not clock-normalized estimates. The headless harness waits
for each frame; GPU frequency changes materially affect its samples. Read-only monitoring observed
P0/P3/P8, and a spot check during the final DX12 cloud/fog run reported P8, 210 MHz graphics and
405 MHz memory. The preceding clock trace is `weather-analytic-clocks.csv`; it belongs to the older
run and must not be presented as continuous telemetry for this final table. No power/clock setting
was changed. A previous 120-pair Vulkan run reached cloud p50 2.691 ms, but that isolated result does
not establish the budget. CPU wait time is outside GPU intervals; DVFS is not canceled by pairing.

Further acceptance needs a sustained presented workload with declared GPU conditions, plus reduced
remaining full-resolution fallback/transparent-medium work. Existing Sandbox CLI supports bounded
window captures but does not expose GPU interval logging. Do not infer pass budget from CPU frame
time, divide measured times by clock ratios, or mark task 11.5 complete from these measurements.

`weather-final-native-all.log` subsequently passes all 136 enabled Weather native tests (one shader
test plus 135 backend cases) on the final staged shaders, with validation/debug layers enabled.
This covers reference and realtime thin foreground, sharp depth edges, odd sizes, camera cuts/resize,
physical exposure, solar energy, surface/sky coupling, fog/cloud transport and Particle modes. Disabled
capture/profiling utilities are separate opt-in evidence, not silently counted in those 136 tests.

Final follow-ups also pass:

- `weather-final-regression-build.log`: Release native harness and actual renderer GPU integration
  executable build. No profiling-only compiler wrapper or optimization option is introduced.
- `weather-final-particle-native.log`: 9 expanded cases exercise both reference and realtime
  alpha/premultiplied/additive particles at their own depth, reusing the same single-particle payload.
- `weather-final-renderer-native.log`: 9 native cases cover independent/queued sky probes and authored
  overrides, neutral environment inputs, and FP32 mip/layer readback plus resource-budget behavior.
- `weather-final-captures.log`: three successful native runs write 18 original 1920x1080 PPM images
  (three scenes, two paths, three backends). Matching PNGs and `realtime-contact-sheet.png` are under
  `cmake-build-debug/weather-realtime-captures`; these are actual renderer outputs with fixed lighting
  and exposure, not generated or exposure-adjusted illustrations.

`weather-capture-report.py` records image differences in `weather-realtime-captures/comparison.json`.
Cloud-day has mean absolute RGB error about 0.134/255, P99 1/255 and maximum 3/255 on all paths.
Evening-sun has mean 0.162-0.163/255, P99 1/255 and maximum 10-11/255. Fog-ground has mean
3.661-3.662/255 and maximum 7/255: this includes the deliberate correction of undersampled light-path
fog, not solely reconstruction error. The independent native quadrature test anchors the analytic
answer; the old four-step reference is not ground truth. The contact sheet was inspected for spatial
seams, disk preservation and cross-backend consistency. These static captures and reproducible
motion/cut tests do not certify all camera trajectories, temporal shimmer or the outstanding GPU budget.

Shader export validation, strict OpenSpec validation and whitespace checks pass. No commit or archive
was performed. Task 11.4 is complete for this spatial implementation; task 11.5 and the earlier WQ-07
desktop mouse walkthrough remain open.

#### Editor ground and exposure comparison (2026-11-14)

`samples/assets/weather.world` now includes the existing built-in Plane/Lit assets as a 100 km ground
and a camera 2 m above it. No renderer/core code or targets change. The built-in material is a light
dielectric (linear base color 0.65/0.72/0.82, roughness 0.5), not the native fixture's 18% gray card.
The cloudy-noon sample uses EV100 14; sun remains 120000 lux, authored ambient remains zero, and all
other pre-existing actor/subsystem settings are preserved. Native calibration defaults remain EV15.

Actual Debug/Vulkan editor viewport readbacks after 60 completed frames are
`cmake-build-debug/weather-ground-ev15.png` and `weather-ground-ev14.png` (both 1349x471).
Both images were inspected; the ground replaces the empty lower hemisphere, and the one-stop
exposure change visibly brightens the ground and sky. These are unadjusted renderer PNGs.
The final EV14 editor was left running for user inspection.

The production chain is RGBA32F scene lighting/weather, EV100 exposure, Reinhard tone mapping, then
one sRGB encoding into the editor's UNORM viewport texture. The UI compositor adds no second gamma
or tone map. This verifies the display path, not the absolute accuracy of cloud multiple scattering.

First Lit-scene startup exceeded the capture helper's 60-second limit. The initial auto-exit capture
therefore timed out after one completed frame; reruns without `--quit-after-screenshot` completed
their readbacks after roughly 83 seconds from process launch. The fixed timeout logs once but does
not prevent later readback without auto-exit. These startup intervals are not GPU pass timings and
do not change the outstanding performance acceptance. JSON delta validation and whitespace checks
pass; no C++ build was required for the sample-data change.

#### White-cloud calibration and UE contract review (2026-11-14)

The editor sample now uses neutral cloud scattering tint and albedo 0.99, with sun 120000 lux,
manual EV14, extinction 0.002/m, coverage 0.6 and 32/4 steps unchanged. Existing authored actor values
are preserved apart from those two cloud-material fields. This selects a near-conservative reference
material; it is not a measurement of a particular cloud's droplets and does not solve higher-order
transport. Default core settings, the warm editor sun, Reinhard and exposure coefficient 1.2 remain.

`weather-calibration-build.log` records the Release Weather.NativeTest build. The new opt-in
`PhysicalCloudCalibration1080p` fixture uses the production Lit surface, 2%/18%/90% cards and six
material spheres. Its four 1920x1080 Vulkan dynamic captures are under
`cmake-build-debug/weather-calibration-captures`: clear EV15/EV14 and legacy/white clouds at the
same EV14. The native comparison uses a neutral sun. PNG pixels match original PPM pixels exactly.
`comparison.json` records image statistics; sample-material correction raises the upper-sky mean
by approximately 5.37/4.93/4.22 RGB8 values, not a claimed multi-stop illumination improvement.

`weather-calibration-native.log` passes seven cases: known-luminance exposure and physical
surface/exposure reciprocity on all three Windows backends, plus the selected Vulkan capture case.
Two capture cases are explicitly skipped by backend selection. No validation errors occurred; the
existing OBS hook layer reports an older API-version warning. These are calibration checks, not a
new full regression run or a performance measurement. Production shaders were unchanged; the
staged Release MediumTransport source hash was verified against the repository.

Official UE documentation review identifies a lens-convention difference (our q=0.65/1.2 versus
UE default q=0.78/1.0), a different display transform, and missing atmospheric multiple-scattering
and shadowed ground-bounce paths. UE's realtime cloud advice also uses one additional approximation
octave; therefore the current cloud model cannot simply be characterized as too few octaves.
Our extra term has an incorrect thin-density order for a literal second scatter and is not an energy
reference; changing its strength requires independent verification. No UE executable was run.
The follow-up plan is documented, with implementation and the 2-3 ms gate explicitly still open.

#### Compatible lens convention and Filmic display acceptance (2026-11-14)

Aurora now owns explicit `lensTransmittance` and `RenderToneMapMode`. EV100 uses
`PHYSICAL_LUMINANCE_SCALE * q / (0.78 * 2^EV100)`; relative stops ignore q. q=0.65/Reinhard preserves
old content. The sample explicitly selects q=0.78/ACES fitted at EV14, retaining 120000 lux and the
same cloud material/extinction. The matrix-aware Stephen Hill fit has no hidden exposure multiplier
and retains its MIT notice. It is not a pixel-equivalent UE tonemapper or evidence of complete UE
lighting equivalence. Weather core and module/target ownership remain unchanged.

Review found and fixed old JSON loading into an already edited component: component-local loading
now starts from a default temporary and commits only on success. Missing fields restore compatibility
defaults; malformed enum data cannot expose partial edits. Invalid display settings still preserve the
last valid bridge output. The shared GPU mode is an unsigned integer; field order avoids differing
C++/DXIL trailing block extents. sRGB offscreen readback now preserves its actual format and raw encoded
RGBA8 bytes, allowing the hardware-encode path to be tested independently of UNORM shader encoding.

Final build and validation records under `cmake-build-debug`:

| Record | Result |
|---|---|
| `weather-filmic-shaders-final.log` | Shared header update/check and Debug resource staging pass |
| `weather-filmic-build-debug-verified.log` | PipelineTest, AdaptorTest, Aurora.Render, SandboxModule and SandboxEditor build |
| `weather-filmic-build-release.log` | Release resource staging and Weather.NativeTest build |
| `weather-filmic-pipeline-tests-final.log` | 57/57 pass, including SPIR-V/MSL/DXIL declaration layout and production shader compilation |
| `weather-filmic-adaptor-tests.log` | 97/97 pass, including old JSON reuse, invalid-load atomicity, World cook/reopen and live bridge settings |
| `weather-filmic-native-tests.log` | 148/148 enabled cases pass on Vulkan dynamic, Vulkan RenderPass2 and DX12 |
| `weather-filmic-capture.log` | Vulkan calibration capture passes; two other capture cases deliberately skipped by backend selection |

Native checks freeze known scene-linear inputs independently of the display curve. q=0.78 increases
the linear gain by 1.2, and `+log2(1.2)` EV compensates it within one encoded byte. Relative stops are
unchanged. Independent Filmic gray anchors 0.01/0.18/1/10 yield sRGB8 3/91/206/252; black, monotonicity,
neutrality, extreme highlights, RGB primary transforms and switching back to Reinhard pass. RGBA8_SRGB
attachment checks match the same gray/primary references, ruling out missing or duplicate encoding
for both display modes. No GPU float luminance capture of the full cloudy scene is claimed here.

Six 1920x1080 production-shader images are in `weather-filmic-captures`. PNG conversion preserves every
PPM pixel. `comparison.json` also compares the four compatibility captures with the previous
`weather-calibration-captures`: all four are byte-identical. The two new captures isolate q=0.78 and
then Filmic at fixed EV14, neutral sunlight, identical geometry and cloud properties:

| Display configuration | Upper 480 rows mean sRGB8 (R/G/B) |
|---|---|
| q=0.65, Reinhard | 91.280 / 97.875 / 103.926 |
| q=0.78, Reinhard | 98.531 / 105.451 / 111.766 |
| q=0.78, ACES fitted | 78.103 / 86.743 / 94.995 |

These are encoded image statistics, not linear luminance or energy measurements. Both new images were
visually inspected: lens normalization brightens the signal; Filmic deepens the low sky/cloud values
while lifting bright material response. Cloud undersides remain dark. No ambient boost or altered sun
intensity was introduced to hide the missing atmospheric multiple scattering and ground contribution.
The analytic ground/sphere fixture uses the production Lit function but does not provide ground GI
or geometry shadows; the editor sample retains its existing warm sun rather than the neutral test sun.

Final Debug/Release staged ToneMap sources match repository text after CRLF normalization. Strict
OpenSpec validation and `git diff --check` pass. Intermediate build logs retain an MSVC LNK1163 resolved
by rebuilding the affected object/library, a DLL-copy lock resolved by separating build/test output
use, and the original DXIL layout test failure resolved by the shared declaration change; final logs
above are the acceptance records. The existing OBS layer API-version warning remains non-failing.
No new GPU budget measurement or UE executable comparison was performed. Tasks 12.4-12.6 and the
sustained 2-3 ms gate remain open.

## Atmospheric incident lighting and cleanup (2026-11-14)

Task 12.4 now adds a renderer-owned 32x32 RGBA32F atmospheric incident lookup. It evaluates a
unit-beam, black-ground isotropic multiple-scattering closure, then scales local queries by the
current sun and moon. Air receives the higher-order source; fog/cloud/Particle transport replaces
the previous CPU sky fill with that incident field. The switch is independent of reference view
integration and defaults on in the reflected Aurora environment settings. Missing older JSON uses
that default; malformed booleans return an explicit archive error without publishing partial data.
The field is zero outside the atmosphere, with no claimed ground bounce or cloud feedback.

The subsequent user-requested cleanup consolidates three LUT constructors into one typed private
lookup path and passes `SceneMediumLightingResources` through sky/Weather/Particle integration.
It preserves image formats, ordering, clear values, lookup domains and frame ownership. Environment
and celestial-light extraction now share one private World snapshot-acquisition helper, retaining
optional fallback and required-source errors. Duplicate finite checks and a repeated binary air
mask were removed. No targets, module ownership or existing directories moved.

The three primary design documents were reduced from approximately 2250 lines to approximately
560 lines. They describe current ownership, implementation and remaining limits rather than
successive W1/E1/P0/P1 proposals. Historical verification remains here, while obsolete experiment
branches were removed from the offline numerical tool. No commit or OpenSpec archive was made.

### Numerical and regression evidence

`python/weather_atmosphere_reference.py` uses independent CPU double-precision integration. The
current GPU quadrature uses 32 mirrored horizon-split GL directions and 24 distance cells, with
nonlinear height/zenith interpolation. Across nine Earth-profile anchors, the full low-resolution
lookup estimate differs from the 512-direction reference by at most **0.922033%**; three 2048-direction
convergence points differ by at most **0.047652%**. Vacuum and thin-density checks pass. These numbers
validate the selected isotropic closure, not a path-traced solution or an arbitrary-profile error
bound. GPU transport remains FP32; existing CPU double clocks and timing measurements are unchanged.

Acceptance logs are under `cmake-build-debug`:

| Record | Result |
|---|---|
| `weather-cleanup-configure.log`, `weather-cleanup-build-debug.log` | Existing VS2022 cache, real Aurora/Weather/Particle modules, SandboxModule/Editor and affected tests build |
| `weather-cleanup-build-release.log` | Release shader staging and Weather.NativeTest build |
| `weather-cleanup-WeatherTest.log`, `weather-cleanup-Weather.InterfaceTest.log` | 9 + 12 passed |
| `weather-cleanup-Weather.RenderAdaptorTest.log`, `weather-cleanup-Weather.RenderTest.log`, `weather-cleanup-Particle.RenderTest.log` | 9 + 6 + 7 passed |
| `weather-cleanup-Aurora.PipelineTest.log`, `weather-cleanup-Aurora.AdaptorTest.log` | 58 + 98 passed; includes target shader compilation and reflected persistence |
| `weather-cleanup-FrameworkTest.log` | 284 passed after the shared JSON boolean type check |
| `weather-cleanup-native-tests.log` | 160/160 enabled cases passed in 439.6 s across Vulkan dynamic, Vulkan RenderPass2 and DX12 |
| `weather-cleanup-ownership.log` | 26 source-owner checks passed |
| `weather-cleanup-openspec.log` | Strict change validation passed |

The combined enabled regression is **643 tests**. Native coverage includes the twelve new MS cases:
zero/non-scattering/out-of-domain response, an independent ground/zenith RGB reference, light scaling,
sun/moon equivalence, height/density updates, on/off/on restoration and quadratic thin-air source.
Existing exposure, filmic, sRGB attachment, cloud, fog, particle and multiview thresholds were retained.
The thirty opt-in capture/profile cases remain disabled in the normal suite; selected cases run below.

### Matched images

`weather-cleanup-capture.log` runs the selected Vulkan calibration capture (one pass; two other
backend captures deliberately skipped). Nine 1920x1080 images in `weather-cleanup-captures` match
the immediate pre-cleanup `weather-multiple-captures` images **byte for byte**. PNG conversion is
lossless; `weather-cleanup-capture-comparison.log` records maximum byte error zero for every pair.
The first six MS-disabled compatibility captures also match the preceding Filmic iteration exactly.

Fixed-EV14 clear/cloudy Filmic pairs isolate atmospheric MS. The enabled field visibly adds blue
sky illumination without changing exposure or cloud reflectance. This does not close cloud-octave,
ground-bounce or visual parity gaps. The production-Lit analytic reference has no geometry shadows
or ground GI. No identically configured UE executable capture has been produced, so matching units
and selected techniques must not be described as matching UE's final image.

### Short GPU checkpoint, not budget acceptance

After all regressions stopped, Release ran the existing alternating weather-on/off benchmark at
1920x1080, 120000 lux, EV100 15, RGBA32F, cloud-low 32/4 quality, reference mode off, 64 warmup pairs
and 40 measured pairs. All per-view LUT/probe rebuilds are included. RTX 3080 telemetry was correlated
with pair timestamps; this is a short diagnostic, not the complete clear/fog/rain or motion matrix.

| Backend / observed clocks during measurement | Weather increment p50 / p95 | MS pass p50 / p95 |
|---|---|---|
| Vulkan dynamic, P0, 1710/9501 MHz graphics/memory | 4.332 / 4.853 ms | 0.507 / 0.509 ms |
| DX12, P8, 330-345/405 MHz graphics/memory | 26.156 / 28.543 ms | 2.632 / 2.636 ms |

Records: `weather-cleanup-profile-0.log`, `weather-cleanup-profile-2-clocked.log`, the corresponding
telemetry CSV/JSON files. The first DX12 run lost buffered telemetry at shutdown; the repeated run
flushes each sample and has sixteen samples inside the measured interval. The initial result was
25.985/28.598 ms and is retained in `weather-cleanup-profile-2.log`. No clock normalization or P0
equivalence is inferred for DX12. These figures do not establish a same-clock backend comparison.

The **2-3 ms gate remains open**, including the Vulkan P0 result. MS is currently regenerated every
frame, and its approximately 0.5 ms P0 cost is not hidden. Invariant LUT/DFG reuse and integration/
reconstruction work remain renderer-side follow-ups; cloud-octave and mean-ground lighting remain
task 12.5. Cleanup changes neither the physical-lighting contract nor Weather core dependencies.

## Cloud higher-order scattering and mean-ground lighting (2026-11-15)

The renderer now owns a fourth, 64x64 RGBA32F lookup for the cloud closure. RGB stores the
homogeneous-slab residual-energy normalization; alpha stores HG-weighted hemispheric transmission,
with a separate retention row. The physical HG single-scattering term and true extinction remain
unchanged. Higher orders use a normalized two-stream approximation. The independent reflected
`cloudMultipleScattering` switch defaults on; linear RGB `groundAlbedo` defaults to black for older
Worlds. Mean-ground lighting includes Lambert reflection, separate sun/moon ground illumination,
air/fog/cloud shadow toward each light, and attenuated ground-to-cloud return. It does not include
sky-lit ground, repeated ground/cloud exchange, terrain GI, or full angular multiple scattering.
Weather core and its dependency boundary are unchanged.

The lookup validates total optical depth through 160. Transport preserves actual optical depths
beyond that domain, but clamps the normalization lookup to its boundary; no accuracy bound is
claimed there. Columns stop at the physical ground. Native float readback exposed a near-pole
reciprocal-rounding discontinuity in the normalization integral; matching its existing endpoint
branch resolved this without relaxing independent numerical anchors. Runtime shader arithmetic
remains FP32; double precision belongs only to the offline reference.

### Regression and numerical evidence

Acceptance records are under `cmake-build-debug`:

| Record | Result |
|---|---|
| `weather-cloud-debug-build.log` | Real Aurora/Weather renderer modules, SandboxModule and affected Debug tests build |
| `weather-cloud-headers.log`, `weather-cloud-final-shader-tests.log` | Shared declarations and staging pass; final SPIR-V/MSL/DXIL production shader checks 3/3 |
| `weather-cloud-pipeline-tests.log` | 61/61 pass |
| `weather-cloud-Aurora.AdaptorTest.log` | 100/100 pass, including reflected settings, persistence and live bridge |
| `weather-cloud-Weather.RenderTest.log`, `weather-cloud-Weather.RenderAdaptorTest.log`, `weather-cloud-Particle.RenderTest.log` | 6/6, 9/9 and 7/7 pass |
| `weather-cloud-FrameworkTest.log` | 288/288 pass, including checked JSON scalars/arrays and atomic vector loads |
| `weather-cloud-native-tests.log` | 178/178 enabled cases pass across Vulkan dynamic, Vulkan RenderPass2 and DX12 in 727.413 s |
| `weather-cloud-ownership.log`, `weather-cloud-openspec.log` | 26/26 source-owner checks and strict change validation pass |
| `weather-cloud-present-build.log`, `weather-cloud-capture.log` | Optional Present benchmark path builds; subsequent offscreen DX12 comparison capture passes |

The full native regression includes eighteen new cloud cases: exact float LUT anchors, finite and
quadratic thin-limit higher-order source, true thick columns and ground clipping, independent light
roles/albedo/switch restoration, Lambert and cloud-shadow limits, and production transport controls.
The optional Present benchmark helper was added after that full run; it has build and offscreen
capture evidence, but no accepted Present timing yet. No test pass is claimed for an unrun benchmark.

`python/weather_cloud_reference.py` provides independent HG discrete-ordinates transport and UE
source-mathematics comparisons. At g=.7 across 45 homogeneous slabs, the 128-ordinate/512-cell
reference converges and its refinement difference is at most 0.02622 percentage points. Sky's
maximum R/T allocation error is 10.57393 percentage points. A representative albedo .99,
optical-depth 1.65, sun cosine sin(55 degrees) gives reference R/T .210334/.760857 and Sky
.237735/.733616. This is a closure accuracy limit, distinct from lookup interpolation error.
It does not establish heterogeneous-cloud visual accuracy.

The installed UE 5.8.4 cloud source uses different higher-order mathematics: for two extra octaves
and .5/.5/.5 material controls, scattering/extinction multipliers are 1/.5/.125 and HG-to-isotropic
phase weights are 1/.5/.25, sharing the physical cumulative view transmittance. Its CPU source
simulation gives .117613/.488084 for the representative slab above. Those values describe that
specific material approximation, not UE GPU measurements or a ranking of arbitrary UE materials.
Reproduction and source line references are in `weather-cloud-ue-comparison.md` and
`ue-weather-compare/shader-comparison.md` in the build directory.

### Actual images and UE replay

`weather-cloud-captures` contains six real 1920x1080 DX12 captures at EV100 15, q=.78, white
120000 lux sun, 1500-2500 m cloud layer, albedo .99 and g=.7. The native analytic scene is not the
RefProj default level. PNG conversion preserves every PPM pixel.

UE 5.8.4 / CL 58902052 now runs the separate `/Game/WeatherCompare` scenes on the RTX 3080.
The final single-scattering/black-ground and two-octave/.18-ground images use the matched vertical
density profile. A real DX12 RenderDoc capture of the latter replays successfully: 1887 actions,
101 textures, no degraded replay. Cloud tracing is 480x270 RGBA16F, reconstruction is 960x540
RGBA16F, and composition is 1920x1080 RGBA16F. The actual SDR backbuffer is 10-bit UNORM;
its format and the 8-bit PNG storage are separate facts. Stripped constant names prevent a trusted
numeric PreExposure readback, so no guessed constant offsets or HDR luminance parity are reported.
The earlier clear image predates disabling DFAO and needs refreshing before controlled comparison.
Full records, capture hash and limitations are in `ue-weather-compare/gpu-validation.md`.

The user replaced the old fixed 2-3 ms acceptance target with an empirical UE comparison.
No accepted new timing is available yet. All lookup/probe rebuild costs must remain included;
the cloud normalization lookup currently regenerates per view/frame and is a known optimization
candidate. The native Present helper, telemetry scripts and UE CSV parser are prepared, but an
unrun profile is not performance evidence. Default-level import and image comparison are the
current user priority; performance acceptance remains open.

### RefProj default static scene import and captures

The user selected a static-only import of `/Game/FirstPerson/Lvl_FirstPerson`. The installed UE
GLTFExporter exported 54 mesh instances / 5724 triangles to the ignored
`cmake-build-debug/weather-refproj-import` workspace. The original map hashes remain unchanged.
An independent CPU check validates cm/Z-up to m/Y-up transforms, winding and normals; maximum
world-matrix difference is 6.63e-7. Existing AssetTool builders produce 10 products with zero
failures, including five project sources; a source-free World dependency-closure audit passes.
No production importer, target, gameplay logic or custom material shader was added.

The temporary `Sky/refproj.skyproj` uses two production Lit materials, retaining orange PBR
constants and constant gray .18. UE's procedural grid and top/side color variation are omitted.
Quarter-cylinder source tangents parallel to their normals expose a pre-existing Gram-Schmidt
normalization edge case. This project's mesh preset omits unused tangents; production validation
is retained. Geometry, normal and UV data remain present. The production tangent boundary remains
a separate known issue.

Accepted actual images are `Sky-RefProj.png` and `UE-ViewportMatch.png`, both 1348x468. UE runtime
camera logs confirm (-1600,-1600,700) cm, pitch/yaw/roll (-10,45,0), and effective vertical FOV
approximately 73.7399 degrees. The matched run confirms MaintainYFOV and legacy view-matrix mode
off. Sky's corresponding pose/FOV was independently checked. Both images visibly contain the
same arena and were inspected. Sky retains its 120000 lux / EV14 physical setup; UE retains its
original intensity 6 and automatic exposure. Sky's simplified materials, black background below
the horizon outside the arena, cloud appearance, GI and tone curve remain differences; these
images do not establish physical radiance or final appearance parity. No pixel edits were made.

The first Sky launch exceeded the existing 60-second screenshot auto-exit window. Running without
`--quit-after-screenshot` allowed its synchronous development shader work to finish and captured
after 60 completed GPU frames. The verified task process was then stopped. Development material
compilation currently constructs a resolver without a local cache, independently of the geometry
payload cache; this is a renderer integration gap, not a requirement to disable development reuse.
The current desktop tool also failed before connecting, with `failed to write kernel assets` and
Windows path-not-found error 3. The accepted image uses the engine's own GPU viewport readback.

### Surface lighting and dark-appearance audit

The subsequent review is a source/asset/math audit, not a new matched HDR GPU capture. Records in
`weather-refproj-import` are `lighting-contract-review.md`, `lighting-audit.json`, and the runnable
`lighting_audit_reference.py` with JSON/log outputs. A read-only UE NullRHI inspection preserves
the original map hash; no production rendering code or lighting parameters changed in this audit.

Surface direct light and medium beams independently divide by 10000, while physical exposure
restores the scale. No double attenuation or missing diffuse pi factor was found. At the current
sun angle, an unattenuated horizontal 18% Lambert reference gives 5229.5 cd/m2 and approximately
sRGB8 132 through Sky's EV14/Hill path. The imported image's selected floor ROI is 146/143/134;
its approximately 6082 cd/m2 estimate is obtained by inverting the known PNG/display path and
includes indirect/specular terms. It is not a direct HDR measurement or an exact material match.

Confirmed gaps are missing reflected planetary-boundary radiance in the background/probe,
geometry diffuse GI and local scene reflections. `groundAlbedo` currently supplies cloud
return lighting only. Static Lit uses derivative face normals. RefProj actually enables Lumen
GI/reflections and Substrate/RoughDiffuse, but its SkyLight lower hemisphere is also black;
UE's appearance must not be attributed to an unverified constant lower-hemisphere fill.
The installed rough-diffuse branch uses EON; actual RefProj compiled material permutations and
conditional GGX energy compensation have not been captured in this audit.

UE histogram exposure, default +1 EV compensation and project local exposure 0.8/0.8 differ from
Sky fixed EV14. Actual adapted EV/PreExposure remain unknown. Independent neutral-axis source
math maps exposed .18 to UE Film .18 versus Sky Hill .10559 (sRGB8 118 versus 91). That is a
meaningful display-curve difference, not proof of missing photons. It does not reproduce the
complete UE color/LUT/local-exposure pipeline. About 14.23% of Sky's image is nearly black,
largely outside the finite arena; upper-sky ROI means alone do not show a uniformly darker sky.

Acceptance remains open for matched material/exposure/direct/sky/geometry-indirect HDR terms.
Horizontal-card exposure reciprocity does not certify vertical/back-facing surface illumination.
These renderer responsibilities and limitations are now explicit in the Aurora design.

### 2026-11-15 — Actual RDC surface-lighting decomposition

The user clarified that approximate brightness parity is sufficient, rather than identical
BRDFs or pixels. A fresh current-build DX12 capture of the existing Present comparison fixture
is available at `cmake-build-debug/ue-weather-compare/Sky-Lighting_frame49.rdc`.
The rebuilt `Weather.NativeTest` target succeeded; no production lighting code was changed
for this measurement. RenderDoc replay and pixel debugging completed successfully.

`lighting-comparison.md` and `lighting-comparison.json` in that directory record the controlled
WeatherCompare plane comparison against `Noon_CloudMulti_Ground18-Runtime.rdc`, not the RefProj
default level. UE EIDs 5620/5739 isolate direct/environment pass increments. Sky EID 335 shader
debugging isolates direct, diffuse environment and specular environment; their sum matches the
actual HDR target within 2e-6 internal RGB units at both tested ground pixels.

UE EID 6111 actual View constants and disassembly establish PreExposure=0.00003051759995 and
OneOverPreExposure=32767.9765625, resolving the previous unknown for this controlled capture
only. Sky EID 408 has the expected 10000/32768 exposure gain and explicit sRGB encoding.
After unit normalization, near/shallow-angle ground HDR is 1.12/0.83 times UE, direct is
0.64/0.46 times UE, and environment is 1.29/0.96 times UE. Approximate sRGB-decoded display
luminance is only 0.66/0.41 times UE. One sky/cloud sample is 2.64 times UE in HDR and about
2.12 times in relative display luminance. This is not uniform under-lighting.

Prioritize display middle-tone calibration, then surface directional response/transmittance
and sky/cloud energy separately. UE's control material Specular=0 and Sky's F0=.04 remain a
material-response difference; direct-light differences have not been apportioned between
BRDF and transport. Lumen is disabled in this capture, so geometry GI parity in RefProj is
still unverified. Two ground samples and one sky sample do not close task 12.6 or certify
whole-scene parity. `summarize_lighting_probes.py` validates exposure scaling, component sums,
capture hashes and the reported values.

### 2026-11-15 — Opt-in calibrated display trial

Added `FILMIC_CALIBRATED` as tone mode 2, preserving Reinhard=0 and ACES_FITTED=1.
Aurora owns the curve, settings and reflected selector. Weather core and all surface/medium
lighting calculations are unchanged. The fixed neutral-axis calibration and its color-pipeline
limits are documented in the Aurora design. Existing content retains its selected mode.

Builds passed for Weather.NativeTest, Aurora.PipelineTest, Aurora.AdaptorTest, Aurora.Render,
Aurora.Metadata, SandboxModule and SandboxEditor. The 12 selected native display cases passed
across Vulkan dynamic, Vulkan render-pass2 and DX12, including calibrated gray anchors, legacy
ACES/color checks and sRGB attachment encoding. Packaged-source SPIR-V/MSL/DXIL compilation
passed 3/3, SceneViewSettings passed 13/13, and Aurora.AdaptorTest passed 100/100 on the host.
Its first sandboxed full run had 29 asset/shader publication failures; host execution resolved
them. An earlier test hard-coded invalid enum value 2 and was corrected to each enum's END;
calibrated mode persistence and invalid-value preservation pass. Strict OpenSpec validation passes.

`cmake-build-debug/ue-weather-compare/Sky-Calibrated_frame49.rdc` captures the same controlled
Present scene with tone mode 2. Replay exports `display-before.png` and `display-calibrated.png`.
Both full 1920x1080 RGBA32F **pre-tone HDR buffers are byte-identical**, SHA256
`ca57618e5c8ed5f6f9d8d6c0a9411304c97859b6baadf9cae38fc16175facc78` (33,177,600 bytes).
Both actual exposure constants are -1.7122879028 stops; only the tone mode changes from 1 to 2.
PNG pixels match actual target readback exactly. `display-trial.json` and `export_display_trial.py`
record these checks.

At (960,900), output RGB8 changes 60/58/55 -> 80/78/73 (UE 73/72/65); at (960,700),
46/45/42 -> 63/62/57 (UE 74/72/65). Approximate sRGB-decoded relative display luminance
improves from 0.66/0.41 to 1.19/0.74 times UE. The sampled sky becomes 180/178/174 versus
UE 103/106/110: its already excessive HDR is unchanged and its relative display luminance
increases from 2.12 to 3.10 times UE. This trial improves ground middle tones; it does not
close cloud-energy, shallow-angle BRDF/transport, geometry GI, whole-scene or performance parity.

The imported static RefProj World is changed only at `toneMap` (1 -> 2), with the original JSON
retained as `cmake-build-debug/weather-refproj-import/refproj-world-before-calibration.json`.
Its normal AssetTool cook succeeded with 10 products and zero failures. The original UE assets
and earlier baseline screenshots are preserved.

The editor produced and visually verified `weather-refproj-import/Sky-RefProj-Calibrated.png`,
1348x468, SHA256 `68acc07d37eab3d1e49b99798c7061806d8c597c85c33998b3060d400f96675f`.
The original `Sky-RefProj.png` is retained. Ground middle tones are lighter; back-facing regions
and the black area outside the finite arena remain. Saturated orange material shifts toward
yellow with the independent-channel curve; this trial certifies neutral brightness, not chromatic
matching. The task-launched editor was closed after image verification.

### 2026-11-15 — Colour-chain correction and cloud azimuth response

The first follow-up display experiment mapped luminance and contracted gamut toward gray.
It was rejected by visual review: the material became pale pink-orange. The implementation
and RGB-hue-invariance test were removed; `Sky-RefProj-HueCloud.png` and its three-row collage
are historical rejected images, not accepted output. The initial regression batch was stopped
after its three cloud-ring tests passed; the uncompleted batch is not reported as a full pass.

The replacement keeps the neutral film curve but evaluates the fixed AP1 colour chain around
it, including wide-gamut expansion, blue correction, glow/red shaping and pre/post saturation.
No material colour, authored light, exposure, enum value, module target or Weather core dependency
is changed. Renderer colour processing remains separate from physical transport.

The actual UE `CombineLUTs` resource (758 at tonemap EID 6111) was exported from
`Noon_CloudMulti_Ground18-Runtime.rdc`: 32x32x32 R10G10B10A2, 131072 bytes, SHA256
`29055579508cfb1bdbd0a2d0c416e1726582a5ab0a0b963c634366ab035d18f0`.
Actual shader disassembly and constant data establish log encoding, scale .96875, offset
.015625 and LUTMax 1.05. CPU sampling compares gray/orange/RGB/cyan/magenta at .05/.18/1/3
input levels. For orange (1,.332452,0), UE yields (233,169,0), analytic colour processing
(234,169,0). Most compared output channels agree within two RGB8 codes; blue's low green
channel differs by about six, including finite LUT interpolation. This validates the fixed
reference look, not arbitrary UE settings or perception under different scene lighting.
Scripts/data: `ue-weather-compare/export_ue_color_lut.py`, `audit_color_pipeline.py`,
`ue-color-lut.bin`, `color-pipeline-audit.json` (all under `cmake-build-debug`).

The independent cloud change adds a positive, mean-one azimuthal factor to the residual
multiple-scattering source shared by view integration and sky probes. It retains existing
single scattering, real extinction, shadowing and ground return. Independent analog photon
transport (2 million photons per slab) at tau=1.65, w=.99, g=.7, solar elevation 55 degrees
reduces RMS relative error over nine sampled lower-boundary directions from 48.5% to 8.2%.
At tau=16 it remains about 42.8%: this does not repair the hemisphere transmission allocation.
Raw counts, parameter sets and limitations are in `cloud-angular-*.json` and
`cloud_direction_audit.py`; no full-domain error bound is asserted.

`Sky-HueCloud_frame49.rdc` audits this cloud transport before the rejected display experiment
was replaced. Its **pre-tonemap HDR** results remain transport evidence, but its final colour
output is not the accepted display result. Exposure remains -1.7122879028 stops. The controlled
cloud pixel (960,200) drops from 13372 to 8350 cd/m2 (-37.56%), versus UE 5068 cd/m2: the ratio
improves from 2.64 to 1.65. Ground pixels (960,900)/(960,700) change 3298/2446 to 3198/2351
cd/m2 (-3.04%/-3.88%). This is three diagnostic pixels, not whole-scene parity. The fixed
analytic colour stage and approximate cloud closure have no new performance acceptance claim.

The replacement scene image is `weather-refproj-import/Sky-RefProj-AP1Cloud.png`, 1348x468,
SHA256 `072484d2e7e6e4eece1d20c02ad3eae96c0ba81f7d6233263c527627aeff82be`.
`RefProj-UE-Sky-AP1-Comparison.png` places the original UE same-view reference above it.
The pink-orange wash is gone. Camera/geometry are shared, but original UE lighting, automatic
exposure, GI and unimported procedural grid differ from Sky; the image is labelled accordingly.
The task-launched editor was closed after capture inspection. The final neutral-atan2 guard
was deployed afterward; it only defines the otherwise undefined hue of achromatic/black input.

Final validation was concentrated after visual debugging, not repeated full-suite runs:
Weather.NativeTest and SandboxEditor builds passed; 12/12 selected native cases passed across
Vulkan dynamic rendering, Vulkan render-pass2 and DX12 (327.4 s), covering neutral anchors,
captured UE colour anchors, single sRGB encoding and production cloud/ground controls.
The unchanged cloud-ring implementation additionally passed all three native backends earlier
in this turn. Packaged-source SPIR-V/MSL/DXIL compile checks passed 3/3 (31.3 s).
Strict OpenSpec validation and the tracked shader whitespace check passed. No full native,
adaptor or core suite was rerun for these renderer-only changes; no commit/archive was made.

### 2026-11-15 — UE below-horizon diagnosis; no new ground rendering

The user rejected adding a ground-reflection model as a speculative fix and requested UE
alignment first. No such shader/code change was made. Source inspection shows that UE 5.8
`SkyAtmosphere.usf::RenderSkyViewLutCS` sets `Ground=false`; `Ground=true` belongs to its
multiple-scattering LUT. RefProj's `M_SimpleSkyDome` samples the SkyView LUT plus the sun disk.
SkyLight lower-hemisphere solid colour is a separate reflection-capture operation, not the
visible background. `HeightFogCommon.ush` adds atmosphere ambient/directional illumination
and integrates fog on the scene ray, independent of atmosphere ground intersection.

`weather-refproj-import/run-fog-audit.ps1` performs a same-process A/B on the original map:
camera command at frame 100, fog-on image at 400, `r.Fog 0` at 430, fog-off image at 650.
Both images are 1348x468. `UE-FogIsolation-warm.png` shows the blue lower background;
`UE-FogIsolation.png` shows it black. `UE-FogIsolation-Comparison.png` labels both states.
The process exited successfully; `UE-FogIsolation-capture.json` confirms the original map
hash is unchanged. Auto exposure remains active, so this is a causal visibility comparison,
not a fixed-exposure photometric measurement. `r.Fog` isolates the fog chain, not each fog
component independently. No engine build/test suite was run for this read-only diagnosis.

Known input mismatch: actual RefProj height fog density .04360000044, height falloff .2,
actor Z=-6850 cm; imported Sky fog extinction=0. Sky also clips combined fog/air integration
at the atmosphere's virtual ground. Align the existing fog inputs/lighting/composition after
checking UE's active fog permutations; do not substitute a ground-reflection feature.


### 2026-11-15 — RefProj height-fog alignment

Read-only `fog-input-audit.json` confirms RefProj disables volumetric fog, uses a single active
height layer, density .043600000441, falloff .200000003, Z=-68.5 m, start=0, max opacity=1,
black authored ambient/directional luminance, white atmosphere ambient scale, exponent=4 and
directional start=100 m. UE source references are `SceneCore.cpp` (density/falloff /1000),
`HeightFogCommon.ush` (exp2 optical integral and atmosphere-driven source),
`SkyAtmosphere.usf::RenderDistantSkyLightLutCS` (sphere-mean radiance at default altitude 6 km),
and `RenderUtils.cpp` (`r.SupportExpFogMatchesVolumetricFog` defaults to 0).

Native SI conversion is extinction 0.0020947751619 /m and scale height 72.13475097 m. The two
ln(2) factors are checked against an independent UE centimeter/exp2 implementation. Density
now remains exponential below base, with stable bounded optical depth rather than overflow.
The physical analytic fog path composes outside the air/cloud march and planet intersection;
it leaves surface direct-light visibility unchanged. An explicit `volumetricFog` flag retains
the existing sampled fog mode, including uniform/noisy density and its scattering controls.
The new directional exponent/start fields use ordinary reflected data, renderer-boundary
conversion and validated payload version 5; Weather.Interface remains linked only to Core.

The renderer reuses its approximate atmosphere incident LUT at 6 km for analytic fog ambient
lighting, plus ground-transmitted directional illumination. It does not add a planet surface,
boundary reflection, arbitrary background colour or new GI. Existing atmospheric ground
closure and SkyLight capture policy remain distinct limitations; this is RefProj's active
one-layer analytic configuration, not all UE fog features or a full volumetric-fog rewrite.

Actual 1348x468 scene capture: `weather-refproj-import/Sky-RefProj-HeightFog.png`, SHA-256
`461743d553ac58862036befc354270b44be13e422148d408851e4236f51750f6`.
`RefProj-UE-Sky-HeightFog-Comparison.png` places original UE fog-on above the corrected Sky view;
`RefProj-Sky-HeightFog-BeforeAfter.png` places the accepted AP1/cloud baseline above the new view.
Both sheets only concatenate original pixels and add labels. `height-fog-comparison.json`
records hashes, identical resolution, ROI measurements and the exact World field diff.
Only fog inputs changed: materials, camera, sun, clouds, exposure and AP1 display remain fixed.

The previously black lower-background ROI now reads mean RGB8 (52,89,137), versus UE
(72.99,107.15,153.24). The selected orange face changes from (250.95,199.95,0) to
(249.46,197.53,0); the ground patch changes by about one code value. Thus the missing background
is resolved without a material/display recolour, while lower-background brightness is still
below UE. UE retains its 6-lux/default automatic-exposure/Lumen setup and Sky retains
120000 lux/EV14, so these are displayed-view comparisons rather than radiometric parity.
The task-launched editor was closed after native readback and visual inspection.

Builds passed for Weather.NativeTest, Weather.RenderTest, SandboxModule, SandboxEditor,
AssetTool and Aurora.PipelineTest. Asset cook produced 10 products with zero failures.
Weather.RenderTest passed 8/8, including conversion, below-base stability, parameter packing
and malformed-boolean rejection. Packaged-source compilation passed 3/3 (SPIR-V/DXIL/MSL,
32.2 s). The final targeted native batch passed 11/11 (561.1 s): atmosphere-lit fog and
independent camera absorption on Vulkan dynamic, Vulkan render-pass2 and DX12; sharp depth
edges, thin foreground rejection, transparent alpha, dense volumetric-fog bounds and infinite
ground clipping. The directional lobe includes independent numeric anchors for exponent/start
controls and the pre-start zero-scattering limit. `height-fog-native-final.log` records results.
Strict OpenSpec validation and tracked diff whitespace checks passed. Tests were concentrated
after visual debugging; no full repository test suite, commit or archive was performed.


### 2026-11-15 — Strict weather cleanup review

Scope: Weather core/assets/adaptor/render, shared Aurora medium shaders and environment-pipeline
integration. No directory/target relocation, lighting-model replacement, commit or archive.
Architecture status: existing Core-only Weather.Interface boundary retained; rendering ownership
stays in the renderer bridge. Separate SI/value validation and renderer-medium validation guard
different contracts and were deliberately not collapsed into a cross-module utility.

Resolved findings:
- Analytic fog maxDistance still invalidated the cloud optical-depth cache when it crossed the
  cloud layer. Shared volumetric-fog predicates now restrict that policy to its actual consumer;
  inactive fog no longer enters the local light-depth sampling path.
- Reconstruction used base extinction as a maximum after below-base density became exponential.
  Sampling and reconstruction now share HeightFogExtinctionAtHeight, with the current ray's
  lowest height and volumetric-only noise multiplier. The reconstruction remains approximate
  across neighboring rays; no global radiance-error guarantee is claimed.
- An unlit cloud optical lookup generated an entirely invalid 256x256 texture. It now uses the
  existing 1x1 invalid sentinel; direct integration remains the fallback for other light queries.
- Program indices for eight sky/lookup shaders are named and bounded by Program::END with an
  entry-count check; numeric mappings no longer need parallel edits at every call site.
- Removed the context-discarding WriteParams wrapper. Fog uniforms now use PackSceneMedium
  instead of duplicating the layout; payload version has one constant and explicit offsetof include.
- ValidateEnvironmentValues serves authored settings and evaluated frames without constructing
  default authoring settings for frame validation. Public render-source headers use a forward
  declaration, and module registration failures report their existing diagnostic.
- Current design text no longer claims constant below-base fog, joint analytic-fog integration,
  filtered fog noise or the superseded hard 2-3 ms performance requirement. Historical evidence
  remains in verification; active OpenSpec changes were not archived.

Retained follow-ups (not silently implemented during cleanup):
1. Persistent DFG/atmosphere/cloud lookups need renderer-owned resource lifetime and invalidation;
   graph-local image handles cannot be cached across frames. Profile before changing the policy.
2. Celestial and environment extraction can share one evaluated World frame, but require a
   common extraction revision/lifetime contract instead of unrelated local caches.
3. Packed float4 medium parameters and mixed tier dispatch remain maintenance costs. A typed
   accessor layer and full-resolution analytic-fog composition deserve a separate measured diff.
4. Simplified/reference paths and EvaluateSceneSkyRadiance have active consumers; deleting them
   as apparent duplicates would remove functionality. SkyLight and visible background boundaries
   are intentionally different policies and cannot be merged as simple code deduplication.

Concentrated validation so far: related real library/module/editor targets built; 30 CPU tests
passed (12 Interface, 8 Render, 9 RenderAdaptor, 1 Module); 3 packaged-source shader targets
passed (32.0 s). Seven selected native cases passed across the Windows paths (358.5 s).
The thin-foreground case was then strengthened to depths 0.87/0.9, actual extinction 1,
base-density reparameterization by 1000 and a one-code-value tolerance: the old depth tolerance
would accept the neighboring surface, whose transmission differs by about 3.16 RGB8 codes.
The strengthened case passed on all three backends (159.1 s); final shader compilation passed
3/3 (32.0 s). Density bounds also stop at fog.maxDistance, avoiding unnecessary fallback caused
by geometry beyond the integrated fog range. No whole-repository test run was performed.
Reference-scene native readback completed at 1348x468 and was visually inspected. Against the
accepted height-fog capture, only 2 of 630864 pixels differ, with maximum RGB8 delta 1;
selected orange, ground and lower-background ROIs are identical. See
`weather-refproj-import/Sky-RefProj-Cleanup.png` and `cleanup-image-diff.json`.
Capture SHA-256: `e4439341b3ae8fc7360579eed0badaff42b55c7a439034d380a252e7342c6a38`.
The capture process was closed after readback. Strict OpenSpec and diff whitespace checks passed.
No physical light, material, exposure, World inputs or display-transform change was introduced.

### Invariant lookup reuse and packet evaluation (2026-11-15)

The next iteration implements the first three cleanup follow-ups above. Aurora owns bounded
exact-key atmosphere transmission/incident and cloud scattering caches (four retained entries
each), plus a single DFG. Current graphs import owned images with accepted boundary state;
unaccepted or failed work is never treated as initialized. A cache hit within the same graph
uses that graph's producer, while a later graph receives a new handle. Cloud columns share only
identical inputs within the current graph. Probes and view transport retain their existing policy.
The retained-entry bound excludes evicted images still borrowed by in-flight work.

The new persistent-image handle encapsulates image/tracking/context identity so features cannot
mix owners. FrameGraphBuilder KeepAlive now accumulates owners rather than overwriting the
previous payload, retaining LUT tracking together with catalog and feature ownership. Weather's
packet-scoped evaluator shares authored settings, snapshot, result and errors across sun/moon
and environment extraction; independent packets refresh, and motion history stays source-owned.
Shader consumers use a named local view decoded from the unchanged sixteen float4 parameters.
Reverse token mapping verified that the transport operations and comparisons were unchanged.

Initial concentrated validation passed 40 CPU/adaptor checks, 13 scene-policy checks, the three
existing packaged material/display shader targets, eight composition tests and 54 native resource
ledger checks (Vulkan dynamic, Vulkan render-pass and DX12). Source-ownership validation passed
26 tests. Real Weather/Aurora/editor targets built in the existing Debug tree.

The first full-scene cache test exceeded its legacy 60-second first-frame timeout. A local thread
snapshot located active work in Slang semantic compilation, while teardown waited for that CPU
work. Standalone compilation passed all nine sky entries on SPIR-V (41.6 s) and the four Weather
entries (37.4 s). A separate source-root A/B of the old Weather/medium/fog files took 34.1 s;
this did not establish a compiler deadlock or a large parameter-layer regression. The runtime
resolver additionally reflected entire modules for empty variant schemas. It now skips that
empty inspection, retaining canonical selection validation and normal compilation/resource
reflection. All eight existing resolver tests passed. Cache scenarios share one cold start per
backend and keep a separate bounded cold-start wait; steady-frame waits remain unchanged.
The older physical regression fixtures hit the same 60-second cold limit (the first completed
after 92.5 s during teardown). A second thread sample again found Slang IR compilation. All
first-frame waits now use 180 s; steady submissions still use 15 s. Only the affected regression
filter was rerun; the successful cache and shader scenarios were not repeated.

Final cache validation passed on all three Windows paths: one cold start and 25 dual-output
frames per backend. Cold-frame atmospheric transmission/incident, cloud-scattering and DFG
producer counts were one each; stable frames had zero for all four, while cloud columns remained
one per frame. Actual producer edits rebuilt only the appropriate LUTs, adjacent representable
density values did not alias, and four unseen atmosphere keys evicted the original. Both outputs
were byte-identical at every step; restoring/rebuilding original parameters recovered the original
image exactly. No physics or exposure parameters have been changed to pass these checks.

All nine sky entry points compiled on SPIR-V/DXIL/MSL, as did all four complete Weather entry
points. The added resolver contract test plus the existing suite passed 9/9, including compilation
failure propagation, unknown selections and nonempty-schema inspection. The targeted height-fog
below-base reconstruction, cloud multiple-scattering light/albedo/view-switch and Particle alpha
transport regressions passed 3/3 (294.2 s including cold compilation). Their original image and
numerical assertions were unchanged. Cache/shader results are in `reuse-native-final.log`, before
the older fixtures' timeout; their successful focused rerun is `reuse-regressions.log`. No full
repository testcase run was performed.

The same RefProj scene was captured from SandboxEditor after 60 completed frames at 1348x468.
Against `Sky-RefProj-Cleanup.png`, all 630864 RGBA pixels are identical (maximum RGB8 delta 0).
The PNG files also share SHA-256
`e4439341b3ae8fc7360579eed0badaff42b55c7a439034d380a252e7342c6a38`.
The new capture is `weather-refproj-import/Sky-RefProj-CacheReuse.png`; the comparison record
is `reuse-image-diff.json` in the same build-artifact directory. The capture was visually inspected
and the owned editor process was closed after readback. Camera, World, material, lighting and
exposure inputs were unchanged. Capture startup included cold shader compilation and does not
represent per-frame GPU time. This closes task 12.12, not the separate UE quality/cost comparison.

A separate pre-existing host limitation was recorded: Aurora/editor packets leave timeSeconds
at zero, so purely authored cloud animation
needs a host presentation clock; this iteration preserves the existing clock contract.

### Submission preparation (2026-11-15)

The pre-commit review found an unchecked double read in the direct World JSON path used by
WeatherConfig.stepSeconds/daySeconds/timeScale. The reader now reports invalid types, named-array
wrappers and nonfinite numbers without overwriting the scalar destination. Focused tests cover
finite double boundaries, valid sequence elements and the actual World config load/rejection path.
Existing World failure/cleanup behavior is preserved; unrelated legacy scalar readers were not rewritten.

FrameworkTest, Weather.WorldTest, Weather.ModuleTest, Weather.RenderAdaptorTest, SandboxModule,
SandboxEditor and AssetTool rebuilt successfully. The concentrated rerun passed 33 JSON/archive/World
tests, eight Weather World tests, one real-module test and eleven render-adaptor tests (53 total).
Evidence is in `weather-refproj-import/commit-prep-build.log` and `commit-prep-{framework,world,module,adaptor}.log`.
The shader/lighting/cache code is unchanged since the native and image validation recorded above;
those GPU suites were not repeated for this JSON-only correction.

The five Weather changes remain together with their implementation, tests and verification records.
Their strict OpenSpec validation passes. The proposal and index now describe the delivered lighting
LUTs and dynamic sky IBL instead of the superseded direct-only plan. Matched UE GPU performance,
temporal reconstruction, scene GI and native Metal validation remain open. The new automatic-exposure
proposal is separate and has no implementation in this submission. No commit or archive was performed.

### Post-cache Release GPU profiling (2026-11-15)

The editor now has opt-in bounded GPU profiling for actual World submissions. It records retired
submission sequences, scene extent, validation mode, graph total and individual pass intervals.
Warmup and samples are separate; missing/invalid timestamps, scene preparation failure and stalled
progress report errors. A CPU observation timestamp aligns GPU telemetry without replacing native
GPU timestamps. `EDITOR_GPU_COMPLETE`, exact counts and absence of errors are required; process
exit code alone is insufficient. UI raster work is now named `editor.ui`. Normal runs do not enable
queries. No shader, physical-lighting, World or exposure values changed in this instrumentation.

The first Debug runs each completed 120 warmup and 240 sample frames, but the GPU dropped to
P8 at 210–240 MHz with 405 MHz memory. They are diagnostic records, not fair UE comparisons.
The initial sandboxed Release build stalled before compilation while repeatedly starting MSBuild
workers; only its owned process tree was stopped. The native-environment build of SandboxModule,
SandboxEditor and Weather.NativeTest completed successfully in the existing multiconfiguration tree.
Release restored sustained P0 without changing any driver power/clock setting.

Final same-scene runs use the imported RefProj World, 1348x468, camera (-16,7,-16) metres,
pitch/yaw (-10,45), effective vertical FOV 73.73993 degrees, the existing 120000-lux/EV14/lens-.78
lighting and fixed calibrated filmic look. Each backend has 240 warmup and 1800 measured frames,
native validation disabled, no capture/readback, and no other renderer running. Source World SHA-256
remains `AF2D86A857A118338CAA69B4297C851DBFB1DA1D8572749929D7EA83D0A3AC94`.
These are static authored-weather samples; the separate native matrix supplies explicit motion time.

| Named scope (ms, p50 / p95) | Release DX12 | Release Vulkan dynamic |
|---|---:|---:|
| Atmosphere/cloud LUTs and DFG | no producers | no producers |
| Cloud optical column | 0.025 / 0.029 | 0.024 / 0.024 |
| Raw sky radiance | 0.390 / 0.431 | 0.372 / 0.382 |
| Diffuse IBL | 0.017 / 0.019 | 0.027 / 0.273 |
| Specular IBL, six mips per frame | 0.079 / 0.090 | 0.131 / 0.132 |
| Low-resolution transmission | 0.043 / 0.045 | 0.045 / 0.049 |
| Low-resolution scattering | 0.511 / 0.530 | 0.654 / 0.659 |
| Depth-aware T+S resolve/composition | 0.479 / 0.994 | 0.269 / 0.529 |
| All named weather/sky passes, summed within each frame | **1.579 / 2.088** | **1.519 / 2.026** |
| Complete graph | 2.058 / 2.493 | 1.716 / 2.289 |

Quantiles use nearest rank. Each row is a distribution, so its percentile cannot be added to other
rows' percentiles. The weather/sky sum excludes opaque material execution, mesh shadows, tonemap,
UI and graph gaps; it is not the whole-frame enabled-minus-disabled increment. Height fog is present
in the selected medium/composition path; absence of a separate analytic-fog label does not mean fog
is disabled. DX12 can skip native UI presentation on a scene frame, so complete graph totals do not
have identical UI membership across backends. No backend speed ranking is inferred from them.

An actual-World off run was deliberately not approximated by toggling EnvironmentSettings.enabled:
that also disables celestial overrides. RefProj's authored Sun/Moon have no Transform and would
fall back to a different light direction. The native fixture keeps direct light inputs identical while
toggling rendering participation and supplies the full paired increment. No baked-light World variant
was introduced merely to make the editor timing look like an equivalent on/off test.

The DX12 sample window lasts 8.172 seconds, with 38 telemetry observations all P0, 1980 MHz core,
9501 MHz memory and 49–53% utilization. Vulkan lasts 11.078 seconds, with 52 observations all P0,
1965–1980 MHz core, 9501 MHz memory and 43–46% utilization. Timestamps describe retirement
observation, not exact GPU start/end. These are steady single-run distributions, not a long thermal
or repeated-run study. Raw evidence and strict parser output are under
`cmake-build-debug/weather-refproj-import/Sky-RefProj-Cached-Release-{dx12,vulkan}-Steady*`;
`Sky-RefProj-Cached-Release-summary.json` records same-frame sums and aligned telemetry.

The original UE 5.8.4 RefProj baseline runs DX12 on the same RTX 3080 and same resolution/camera.
CSV frames [800,2000) contain 1200 samples, with no PSO misses/hitches or changing shader counters.
Its GPU is P0 at 1980–1995 MHz. Overall GPU mean/p50/p95 is 4.973/4.803/5.714 ms; cloud main pass
is 1.183/1.149/1.513 ms. Main cloud tracing is 337x117 with UE mode-0 reconstruction. Atmosphere
LUT scope mean is 0.071 ms, graphics sky capture/convolution 0.151 ms, cloud reconstruction 0.017 ms,
cloud composition 0.021 ms and height fog 0.017 ms. The level's volumetric fog component is disabled.

This baseline retains the original 6-lux directional light, histogram/local exposure, Lumen and TSR;
it is not equal illumination or equal-quality total-frame work. UE's CSV GPU scopes are Graphics
queue exclusive busy+wait; trace scopes are inclusive and can overlap across Graphics/Compute.
Do not add parent/child or async timings to GPUTime. Time-sliced sky capture is not comparable to
updating every Sky probe texel every frame without stating that policy difference. The original UE
map/project/config hashes are unchanged. `UE-RefProj-Default-CacheProfile-report.md`, CSV, trace,
validation and statistics files beside the Sky results retain these limitations and queue attribution.

Desktop gate 9.7 remains open: both desktop control runtimes fail while writing JavaScript kernel
assets (`os error 3`), before any app connection. On 2026-11-15 the user explicitly chose to finish
measurement first, then restart Codex and retry the real desktop walkthrough. Programmatic authoring
coverage and renderer screenshots are not substituted for that walkthrough. No commit or archive
has been performed.

### Post-cache paired Windows motion/update matrix (2026-11-15)

The disabled native benchmark now retains one renderer per backend and accepts steady, wind,
camera, cut and invalidation scenarios. Clear, cloud-low, fog and rain provide 20 combinations per
backend, each with 64 warmup pairs and 128 measured pairs. Both halves use identical camera,
weather, material revision and synthetic time; on/off order alternates. Only weather/sky/precipitation
participation changes. Every pair has native GPU totals and retirement timestamps. Test assertions
check weather/particle pass membership, unchanged material version and required LUT producers.

All 60 combinations pass on Vulkan dynamic, Vulkan render-pass and DX12: 11520 total pairs,
23040 submitted pair frames plus three cold setup frames. Strict logs/XML/exit/count checks pass,
and all three runs use the same Release binary SHA-256
`04a2bfcd3495fdb0d5525eaba853d4f7014b5b839e1f7c8c7ac392760aaa945a`.
The final Debug SandboxModule/SandboxEditor/Weather.NativeTest incremental build also passes.
No full-repository suite was rerun; the earlier cache image/numerical regressions remain the visual
evidence because this iteration changes profiling/fixtures, not physical shaders or scene inputs.

The fixture is 1920x1080 RGBA32F, 120000 lux, EV15, 32 view-step budget and four light steps, with
native validation disabled. Actual integration samples can exceed the nominal view-step budget.
Camera measurement spans 579.53–2659.47 m, crossing the 1500–2500 m cloud layer. Cuts select
three heights every eight pairs. Non-steady scenarios all advance cloud time; camera/cut/invalidation
therefore also contain the default wind, rather than being isolated single-variable experiments.
Rain supplies 1024 moving render-fixture sprites; it does not benchmark the Particle solver or
certify final rain art. Timed frames do not request readback; cold setup is labeled separately.

| Paired on-minus-off GPU (ms, p50 / p95) | Vulkan dynamic | Vulkan render-pass | DX12 diagnostic |
|---|---:|---:|---:|
| Cloud-low, steady below cloud | 4.762 / 5.952 | 4.735 / 5.793 | 17.480 / 23.503 |
| Cloud-low, camera crossing | 24.203 / 30.641 | 23.902 / 30.258 | 34.805 / 40.417 |
| Rain, camera crossing | 27.304 / 36.041 | 27.082 / 35.649 | 31.997 / 40.011 |

These are within-backend paired diagnostics, not direct cross-API or UE comparisons. Vulkan is
offscreen; final DX12 uses a real 1920x1080 presentation window. DX12 still traverses P8/P5/P3,
so its performance-comparability gate is false even though its functional/data checks pass. No
driver settings were changed, and no time was normalized by clock ratios. Vulkan also varies
with workload: cloud crossing is 1425–1995 MHz, while cloud cuts reach a stable 1995 MHz.
The high cloud-internal cost therefore cannot be dismissed solely as low-clock noise. The separate
actual-editor P0 runs, not this DX12 fixture, supply the same-scene UE cost comparison.

For Vulkan dynamic, cloud crossing's full-resolution `weather.scattering` p50 is 18.310 ms versus
2.544 ms in low-resolution scattering; render-pass gives 17.63 ms in full-resolution scattering.
FSResolve can fall back to the full physical integrator when compatible depth weights vanish.
The present timers identify the expensive scope but do not measure fallback frequency. The next
step is rejection/fallback instrumentation with the existing finite-depth/thin-foreground quality
bounds, before changing reconstruction or reducing physical light integration. The measured
optimization order is maintained in `docs/aurora/environment-rendering-design.md`.

Across all three backends, steady/wind/camera/cut measured frames produce no invariant LUT/DFG.
Eight reversible keys exceed the four-entry caches: every invalidation scenario's 128 on frames
rebuild atmospheric transmission and multiple scattering 128 times; cloud cases also rebuild
cloud scattering 128 times. DFG remains reused. Per-backend totals are atmosphere T/MS 512 each,
cloud MS 256, DFG 0, cloud columns 1280, sky radiance 2560 and particle draws 640; off totals are zero.

Accepted source directories are `native-matrix-release-20261115-final` for Vulkan and
`native-matrix-release-dx12-present-complete-20261115-final` for DX12 under
`cmake-build-debug/weather-refproj-import`. Accepted runtimes are 75.75/75.72/381.87 seconds,
533.33 seconds combined; these wall times include setup and are not GPU cost. The full tables,
per-scenario time/clock windows, pass distributions, producer counts and exclusion records are in
`accepted-matrix-report.md` and `accepted-matrix-summary.json` beside those directories.
Two earlier interrupted DX12 attempts are preserved and excluded, not treated as passing runs.
A single unterminated telemetry EOF fragment caused by stopping the owned nvidia-smi process is
recorded and excluded; malformed interior records and missing measured windows remain errors.

This completes task 11.5's measurement/coverage gate together with the preceding unchanged-image
cache tests. It does not certify an unrestricted cloud-crossing performance tier, UE parity, final
precipitation art or desktop interaction. The remaining desktop gate follows the user's restart choice.

### UE physical-input calibration and same-scene comparison (2026-11-15)

The original UE scene is not a matched photometric reference: its sun is 6 lux and cloud layer
5–15 km, with automatic/local exposure, a 60 km atmosphere and nonzero ozone. A separate ignored
project copy at `weather-refproj-import/matched-ue/RefProj` retains all 629 original input hashes.
UE's template-level API creates `/Game/WeatherCompare/Maps/RefProj_PhysicalInputs` there. A NullRHI
preparation run saves/reloads and checks the modified component inputs; the original project is
never edited. No extra camera or PostProcessVolume is added.

The calibrated scene matches Sky's 120000-lux white sun and angular diameter, 1.5–2.5 km cloud
layer, 6360 km planet radius, 80 km atmosphere, Rayleigh/Mie coefficients and scale heights,
zero ozone, black atmosphere-ground closure, cloud mean-ground albedo .18 (UE Color quantizes it
to sRGB118), and converted height-fog parameters. Runtime checks verify unique components, camera,
projection, light/cloud/fog/atmosphere values, lens attenuation .78 and disabled local exposure.
Actual physical camera f/4, 1/60 s, ISO100 gives EV9.9068906; bias1 and offset -5.0931094 give
manual net EV14.0000006. Applying offset -15 to this physical camera would be incorrect.

The actual scene geometry matches the static import. UE's 55 StaticMeshActors include SM_SkySphere,
which the existing exporter intentionally excludes; the other 54 actors are merged into Sky's
gray/orange material groups. Sky supplies its own sky instead of importing UE's sky sphere.
Materials/textures, UE Lumen/occlusion/shadowing/TSR, and the cloud density field still differ.
UE retains GlobalDensity .008, Coverage -.2, Albedo .98 and its dual-phase controls; these parameter
meanings are not interchangeable with Sky coverage .6, extinction .002/m, albedo .99 and HG g .7.
This is macro-scale physical-input calibration, not equal cloud density or equal rendering quality.

The calibrated UE DX12 run exits successfully with 2400 frames. CSV [800,2000) has 1200 measured
frames over 5.689 seconds, all aligned telemetry P0 at 1980–1995 MHz, no PSO misses/hitches and
stable shader counters. Selected Graphics exclusive busy+wait scopes are:

| UE calibrated scope (ms) | Mean | p50 | p95 |
|---|---:|---:|---:|
| Overall GPUTime | 4.005 | 3.832 | 4.679 |
| Main volumetric cloud | 0.412 | 0.375 | 0.602 |
| Atmosphere LUTs | 0.071 | 0.071 | 0.074 |
| Sky capture/convolution, Graphics contribution | 0.059 | 0.022 | 0.274 |
| Cloud reconstruction | 0.016 | 0.015 | 0.019 |
| Cloud composition | 0.021 | 0.020 | 0.021 |
| Height fog | 0.017 | 0.016 | 0.017 |

The trace also reports Compute sky-capture work (inclusive mean .083 ms), confirming that the CSV
Graphics row is not its total cost. Capture is time sliced; Cloud mode0 traces 337x117 then
reconstructs. Parent/child and async scopes are not added. Comparing the earlier Sky pass table
points to probe update policy and reconstruction as more useful investigations than the .024 ms
cloud column. The full-frame UE value includes different GI/texture/postprocess work and does not
establish that Sky is faster overall. Cloud phase/density/coverage also preclude an equal-quality
cloud-speed ratio. No Sky physical coefficients or exposure were changed for this comparison.

The UE screenshot is requested at frame2300, after the steady interval and diagnostic ProfileGPU
frame2200. Its actual timestamp is after the measured interval; size is 1348x468 and SHA-256 is
`6a340c264f15bf2583364d9e9bd85174a7f6d6cacc2474068c2ab290b9cd0d6a`.
`UE-RefProj-Matched-CacheProfile.png` and the unchanged `Sky-RefProj-CacheReuse.png` were visually
inspected: geometry/camera and sunlit brightness are broadly comparable. Sky has larger, brighter,
softer clouds; shadow/indirect-light appearance differs, and UE retains textured surfaces and TSR.
These differences are recorded, not hidden by a display/exposure adjustment or called visual parity.

Complete input tables, runtime readbacks, original-file hashes, CSV, trace, screenshot and validators
are under the `UE-RefProj-Matched-CacheProfile` prefix in `weather-refproj-import`; the saved-level
audit is `UE-RefProj-Matched-map-audit.json`. The main report documents the separate Graphics and
Compute semantics and the intentional sky-sphere exclusion.

One additional calibrated UE run supplies a whole-frame counterfactual without summing named
scopes. In the same process with fixed EV14 and local exposure off, A uses frames [800,2000),
then Cloud/Atmosphere/Fog/VolumetricFog show flags switch off at frames2500–2503. B uses
[3200,4400), after settling; SkyLighting remains unoverridden/enabled. Both windows have 1200
samples, stable shader/PSO counters, the same verified camera/exposure and P0 telemetry (A1995 MHz,
B1980 MHz). Media scopes are absent in B. All original input hashes remain unchanged.

| Same-session UE GPUTime (ms) | Mean | p95 |
|---|---:|---:|
| A, media on | 4.014 | 4.695 |
| B, media off | 3.309 | 3.820 |

The **difference of means is 0.704407 ms**. This is a block A/B whole-frame difference, not a
per-pair percentile or a sum of pass medians. It can include sky capture, composition and downstream
SkyLight/Lumen responses. It is not an isolated cloud timer or directly interchangeable with Sky's
named-pass sum. The no-override/on and explicit-off flags, second-window camera/PSO/shader/clock
checks and results are retained under `UE-RefProj-Matched-Paired-CacheProfile*`.

This closes task12.6's requested measurement/comparison and optimization decision. The delivered
cache/reconstruction code is verified; further reconstruction/fallback diagnostics, sky-probe reuse
and shared integration follow the documented priorities. No new temporal scheme, cloud-density
match, geometry GI, unrestricted runtime budget or UE parity is claimed. Task9.7 is the remaining
initial-release gate; commit and OpenSpec archive still require the user's explicit confirmation.

### Desktop walkthrough retry (2026-11-15)

The Computer Use `@oai/sky` runtime now initializes successfully. App/window enumeration, launching
the existing Release SandboxEditor, Project Manager screenshots and clicking Add Project all succeed.
An isolated copy of the existing weather sample was prepared under
`cmake-build-debug/weather-ui-final-20261115`; no original World or physical settings were edited.

Entering its ASCII project path in the file picker's Name field did not produce visible text. A later
click timed out, fresh screenshot retries reported `FrameArrived timed out: timed out waiting on
channel`, and activating the returned window timed out. A native process check found the editor
responding. The user was asked to restore Project Manager to the foreground and pause input before
further interaction; no successful weather-property edit, undo/save or restart is inferred from this.

Read-only inspection confirms that the file picker's top path display is not an editor; its Name
field accepts an absolute path. The Win32 path has TranslateMessage/WM_CHAR delivery, while the
custom Name editor does not implement clipboard paste. These facts do not establish which input
mechanism failed or prove an engine defect. No input implementation or desktop configuration was
changed speculatively. Task9.7 remains open; the earlier kernel-initialization failure is historical.

The current design/task prose was also corrected to distinguish completed UE calibration/comparison
from unverified parity and to identify the current AP1-calibrated display path. Historical Hill-fit
diagnostics remain historical evidence. No production code change or full testcase run was needed.

### Actual editor walkthrough and final-gate findings (2026-11-15)

Launching the isolated sample with the existing `--project`/`--world` CLI reaches the actual Release
editor, where Computer Use capture and input now work. The Project Manager failure above is historical;
its root cause is not inferred from this successful editor session. In `editor-walkthrough.log`, real
mouse interaction changes cloud coverage from 0.6 to approximately 0.0132145, Undo restores 0.6 and
clouds, and Redo restores the clear view. Ctrl+S clears the dirty title and the source JSON records the
edited value. Close World followed by the Open World file picker reloads it. Two toolbar Play/Stop
cycles display the expected sky and lit ground with a newly created runtime World on each Play.
The edit camera's black lower half is absent in the authored runtime camera; this is not evidence of
a physical-lighting regression.

The same walkthrough reproduces a generic reflected-control bug: Weather Config `daySeconds`,
`stepSeconds` and `timeScale` all display 0 and reject a slider edit, while the saved doubles remain
86400, 0.1 and 1. Range metadata also omits uint32, and clicking the numeric value box acts as a slider,
preventing practical precise entry of small optical coefficients. The repair belongs to generic
editor property controls and must retain exact member types, command history and Weather core isolation.

Cooking the isolated source copy with Debug AssetTool initially reports 8 products and 2 failures:
the unchanged rain/snow Worlds omit `directionalExponent`, `directionalStartDistance` and
`volumetricFog`. Their newly added metadata lacks explicit persistence defaults, so strict World cook
rejects them; UI-saving weather.world has materialized the fields and succeeds. Re-saving every sample
would hide the backward-compatibility defect. The required follow-up was to add only the declared
defaults, test old-source cook and explicit-value preservation, then repeat fresh cook and desktop
acceptance. These findings kept the gate open until the checks below passed.

The final repair is confined to existing generic editor controls and Weather persistence metadata.
Range values read double/uint32 and submit the declared member type through the existing constraint
and command path. Clicking the numeric value box starts the existing text editor; the track retains
drag behavior. Small values use compact display notation and float/double edit strings retain
round-trip precision. Read-only controls and cancelled drags remain unchanged. The three fog defaults
are explicitly 4, 100 m and false, matching direct JSON loading; unrelated missing required fields
still fail atomically. Weather core, shaders and photometric settings were not modified.

Final focused verification under `cmake-build-debug/weather-ui-final-20261115`:

| Evidence | Result |
|---|---|
| `build-debug-retry.log` | EditorCoreTest, EditorWidgetsTest, EditorShellTest, Weather.RenderAdaptorTest, Weather.Metadata and AssetTool built |
| `build-release.log` | Actual SandboxModule, SandboxEditor and Weather.Metadata built |
| `widgets.xml` | 34/34; includes actual painting, pointer drag/cancel, UINT32_MAX, precise input, small-value Enter and undo/redo |
| `core.xml` | 18/18 property/form/document tests |
| `authoring.xml` | 2/2 Weather environment/config save, reload and restart tests |
| `source.xml` | 6/6; eight combinations of missing new fog fields, authored-value preservation, binary round-trip and atomic rejection |
| `precipitation-authoring-retry.xml` | 2/2 rain/snow save, cook, disk reload and Play restart tests |
| `cook-fresh.log`, `cook-fixed.log` | Both 10 products, zero failures; fresh original-source copy and edited walkthrough copy |

The initial restricted MSBuild attempt stalled before compilation; only its confirmed process tree
was stopped before the successful retry. Restricted precipitation tests failed on temporary-file
atomic replacement with Access Denied; the authorized retry passed both. These failed attempts are
retained and are not counted as successful checks. No full GPU matrix or performance rerun was needed
for these editor/metadata changes. The fresh source copy is `weather-source-cook-20261115`; hashes of
its three Worlds match the original samples, which were not rewritten to bypass compatibility.

In the repaired desktop session (`editor-fixed.log`), Weather Config displays 86400, 0.1 and 1 correctly.
Clicking timeScale's value box, Backspace, numeric key 2 and Enter commits exactly 2; Undo restores 1,
Redo restores 2, and Ctrl+S writes double 2.0 and clears the dirty title. The helper's bulk `type_text`
did not visibly enter this character, whereas its numeric key event did; no speculative input-system
change was made. The Open World picker opens unchanged rain.world and snow.world, both enter Play and
show moving fallback sprites, and Stop removes them. These remain the documented simple billboard
samples, without a ground mesh or dedicated rain/snow texture; this is runtime acceptance, not final
precipitation-art quality.

After exiting that editor process, a new process loads weather.world (`editor-restart.log`). Its
reflected timeScale is still 2, the title is clean, and Play again displays the saved clear sky and
lit sample ground. The process exits normally with PIE stopped and the renderer host shut down.
This completes the desktop portion of task9.7 and all 55 initial-release tasks. Commit and OpenSpec
archive still require explicit user confirmation; automatic exposure remains a separate change.


### 2026-11-15 origin rebase and renewed review

`dev_refactor_rhi` advanced from `d86d48e5` to `origin/dev_refactor_rhi` at `a67cd0bf`
(five upstream commits, no local commits to replay). The original staged changes and separate
untracked auto-exposure proposal were saved before the update. All 26 stash-application conflicts
are resolved; the safety stash remains `a64780445dd03a80a70f00220306622073a1f886`.
No normal commit, push or OpenSpec archive was performed.

The integration keeps the upstream shared FrozenFrameGraph lifetime and explicit Export contract,
places physical light/display metadata in the new Aurora asset metadata owner, and loads Weather
cook modules through `configs/modules_asset_tool.json`. The upstream asset catalog preserves the
sample ground/material UUIDs. Windows linking additionally required exporting the new Aurora editor
APIs through one shared export header. The RGBA32 copy test now expects upstream diagnostic context.

Evidence: `cmake-build-debug/weather-origin-rebase-20261115-215901/` (ignored local artifacts).

- Actual Debug editor, Weather/render/backend modules, AssetTool and affected test targets build.
  The initial EditorShellTest link failure and corrected retry are both retained.
- 219 distinct focused gtests pass, zero skipped: 195 CPU/authoring/persistence cases and 24 GPU cases.
  GPU coverage spans Vulkan dynamic/render-pass and DX12 accepted-state ownership, LUT/DFG
  reuse/invalidation/eviction, profiling retirement, photometric exposure and height-fog optical depth.
  One initial RHI diagnostic-string assertion failed and passed after adapting to upstream context;
  the summary counts that case once, using its final result.
- Source ownership: 26/26. Module configuration: all five test methods pass across the initial run
  and the focused retry; the latter retains four Weather/Particle/SoftBody selection combinations.
  The retry corrected the manifest's Windows working-tree line endings, without weakening assertions.
- A fresh copy of unchanged sample sources cooks 15 products with zero failures, including the
  upstream engine asset catalog. The original samples were not rewritten to make cook succeed.
- This is a focused Debug integration check, not a new Release performance comparison, desktop
  interaction walkthrough or Metal execution. Previous evidence retains its original baseline.

The renewed static review identifies four untested boundaries: authoring sample counts 1-7 can
reach the editor's fatal renderer path; Vector3 editing rounds tiny Rayleigh coefficients to zero;
named enum/scalar arrays can be decoded from their first element instead of rejected; and generated
sky IBL bypasses the Environment enabled state. These findings remain unfixed in this rebase and
are tracked in task section 13. Current initial-release progress is 55/59, so the previous archive-
ready statement is superseded until these findings are resolved. Existing passing tests do not
certify these missing edge cases.

### 2026-11-15 post-rebase review repairs and concentrated verification

This section supersedes the four open findings in the rebase record above. Task 13 is complete;
the initial-release change is 59/59 and the five Weather changes total 99/99. The user explicitly
requested no commit or archive; neither action nor a push was performed.

The fixes keep Weather core and the physical shader model unchanged:

- EnvironmentComponent validates complete candidates through the core validator before assignment.
  Invalid sample counts 1-7 and out-of-range values are rejected without replacing valid settings or
  publishing an invalid frame. The generic form restores staged ancestor values on setter/factory/
  command failure while preserving descriptor addresses, history and dirty state. Callback-driven
  rebind/destruction cannot leave borrowed descriptors in use. A rejected edit can immediately be
  followed by an edit of a sibling field, without requiring a form refresh.
- Generic vector edit text uses the component type's max_digits10, preserving tiny Rayleigh values
  on unchanged Enter and keeping float/double types through edits and undo/redo. Invalid syntax,
  non-finite values and float overflow are rejected. Compact display text no longer rounds these
  coefficients to zero.
- JSON scalar/enum decoding rejects named arrays, invalid types, range overflow and exhausted
  cursors before modifying the destination. Explicit array elements, vectors and nested arrays
  remain supported. Reflected object headers report explicit errors with balanced scopes; World/
  Actor propagate failures. Direct World loading and strict cook both reject unit: [1,999].
- Aurora propagates Environment.enabled explicitly to scene settings. Disabled environment
  lighting cannot fall back to generated physical IBL; sky probes and DFG generation are skipped.
  Visible sky, media, direct light and their physical units remain unchanged. Generated physical
  IBL retains its unit multiplier; authored intensity does not scale it. Existing small binding
  placeholders remain, so this is not a claim of zero IBL-related sampling or clearing overhead.

Evidence: `cmake-build-debug/weather-review-fixes-20261115/` (ignored local artifacts).

| Validation | Result |
|---|---|
| Actual Debug SandboxModule, SandboxEditor, AssetTool and affected test targets | Build passed |
| Framework serialization/World, Weather adaptor/assets, Aurora bridge/view settings, reflected editor and Weather authoring | 192 distinct tests passed |
| Vulkan dynamic, Vulkan RenderPass2 and DX12: IBL enable transitions, physical surface-light/exposure reciprocity, height-fog numerical optical depth | 9/9 passed, zero skipped |
| Fresh copy of the unchanged Weather sample sources | 15 cooked products, zero failures |
| complete-weather-initial-release OpenSpec strict validation | Passed |
| Working diff whitespace check | Passed |

The 201-test result counts the final outcome of each distinct test. One new authoring test initially
assumed CommandService revision only counts successful operations; revision counts attempts.
Its assertions were corrected to inspect undo/redo stacks, dirty state and valid live frames, then
only that failed case was rerun successfully. Original logs and the focused retry are retained.

The first sandbox build stalled at file-glob checking and was stopped. The retry used the same
VS2022 cache and third-party path with 12 workers. A generated ShaderResolver.obj then produced
LNK1236 (invalid COFF); only that object and its generated static library were removed and rebuilt.
No source workaround or module/layout change was introduced. These are focused Debug regressions,
not new Release performance measurements, UE comparison images or a repeated desktop walkthrough.

### 2026-11-16 project delivery and atomic authoring repairs

The independent review identified three additional must-fix boundaries after task 13: project
shader discovery omitted Weather, precipitation editing accepted invalid values, and attached
celestial edits could create duplicate roles. The earlier CMake/native acceptance did not exercise
the Python project delivery chain. At completion of task 14, this change was 63/63 and the five
Weather changes totalled 103/103 tasks. Task 15 below extends that scope; commit and archive remain deferred.

Project discovery now includes the Weather inventory. Precipitation setters reject invalid complete
candidates. Environment, Precipitation and Celestial JSON readers load temporary data and preserve
valid component state on failure; attached celestial role changes also validate ownership and
exclude themselves when checking conflicts. Existing validators are registered through the
Framework persistence API so offline cook and binary validation enforce domain rules without
creating runtime components, Worlds or renderers. No physical shader or Weather core change was made.

Evidence: `cmake-build-debug/weather-must-fix-20261116/` (ignored local artifacts).

| Validation | Result |
|---|---|
| Debug Framework, Weather modules, SandboxModule/Editor, AssetTool, ShaderCookTool and affected tests | Build passed |
| Framework serialization/component/World regression | 70/70 |
| Weather Particle adaptor | 9/9 |
| Weather Render adaptor | 16/16 |
| Reflected Weather authoring, dirty/history rejection, undo/redo, rain/snow disk cook/reload | 8/8 |
| Python project shader inventory/requirements | 14/14 |
| Python runtime resource staging, including Weather development-to-shipping reuse and sample default World | 6/6 |
| Unchanged Weather sample assets copied into an isolated project, real AssetTool cook | 15 products, zero failures |
| Real Vulkan/DX12 project shader cook | 138/138 requests; Weather four entries on each backend, 8/8 |
| Real development/shipping staging and source-free asset dependency audit | Both passed; correct source/compiler removal and retained Weather/products |
| OpenSpec strict validation and working diff whitespace check | Passed |

`package-smoke-summary.json` records the exact commands and index hashes. The 363.463-second cold
shader cook validated both binary indices through the PRODUCTS resolver after removing source
access. Actual staging then exposed a separate sample descriptor error: defaultScene included an
assets/ prefix although runtime product lookup and packaging roots require asset-relative keys.
The sample now names weather.world, covered by a real-sample Python regression. Only that descriptor
was synchronized into the existing scratch project before retrying staging; successful asset/shader
cooks were not repeated. The initial failure is retained. Sample assets/configs and their staged
counterparts were hash-checked unchanged; both staged configurations select the cooked default World.

The 103 distinct C++ cases include 10 new regressions. A new Celestial JSON fixture initially omitted
the reflected object envelope, then assumed the same error for empty and nonempty arrays. It now
uses a real SaveJson baseline and checks role conflict and both malformed-array paths; only that
case was rerun. Two existing disk tests initially hit the sandbox's external TEMP permissions and
passed with TEMP/TMP redirected to the workspace. Initial and retry XML/logs are preserved.

The sandbox build again stalled at CMake file-glob checking; the same target/cache command completed
outside that restriction. Python's declared json5 dependency was installed only into the ignored
validation directory to run the existing HarmonyOS staging cases. There were no global dependency,
source ownership, module layout, automatic exposure or lighting-model changes. This is concentrated
Debug validation, not a new GPU performance or UE image comparison, nor a full Shipping app launch.

### 2026-11-16 optional numeric bounds repair

The hardcode review confirmed that the generic property editor invented max=1 when only a
minimum or step was declared, and min=0 for maximum-only fields. The shared metadata, validation,
widget selection and Preferences persistence paths now preserve independent bounds. Finite valid
two-sided intervals retain sliders; other numeric fields use text input. Step quantization uses
the declared minimum, or zero when absent. Invalid metadata, non-finite input and constrained
values outside the destination type are rejected before mutation. Confirming an unchanged typed
scalar numeric value skips commands and preserves dirty state and the redo stack.

Evidence: `cmake-build-debug/optional-numeric-bounds-20261116/` (ignored local artifacts).

| Validation | Result |
|---|---|
| Debug EditorCoreTest, EditorWidgetsTest, EditorShellTest, SandboxModule and SandboxEditor | Build passed |
| Core property, numeric validation, reflected form and Preferences regression | 75/75 |
| Real reflected widget pointer/text editing, slider compatibility and history | 43/43 |
| Shell Preferences and Weather authoring, including actual Particle rateScale and rain/snow save/cook/reload | 47/47 |
| New regressions in the above totals | 13/13 |
| OpenSpec strict validation, formatting and working diff whitespace check | Passed |
| Existing staged file/content statistics | Unchanged; no staging, commit or archive |

The initial build found a missing explicit Any construction in new test metadata; correcting the
fixture allowed the concentrated build to complete. Core and widget tests then passed immediately.
Shell startup failed with an execute access violation before test enumeration, in
Aurora.Render.Editor.dll CRT initialization. A native debugger probe and PE inspection found an
unresolved import address and an empty import descriptor table in that generated DLL. Its binary
and diagnostic logs are retained. Removing only that generated DLL and its incremental-link cache,
then rebuilding affected consumers restored the imports and allowed all 47 Shell tests to pass.
No source workaround was added and the 118 already-passing tests were not rerun. Subsequent widget
test formatting was verified to change whitespace only.

Task 15 closes at 66/66 for this change and 106/106 across the five Weather changes. This repairs
editor behavior without changes to physical lighting, Weather core, render quality or automatic
exposure. Other hardcoded quality/ABI policies remain follow-ups from the review. Existing 64-bit
integer text parsing still uses double and does not guarantee exact integers above its precision
range; this change adds safe representability checks, not a new full-width integer parser. No new
desktop walkthrough, GPU measurement or UE image comparison is claimed.

### 2026-11-17 shared contracts and renderer quality

Domain bounds now have named Weather owners; Particle publishes independent rate/advection,
spawn-region and view-count capabilities. Unsupported precipitation remains an explicit atomic
consumer failure without clamping physical velocity. Aurora owns the medium slot/count export,
numerical shader contracts and reserved host feature IDs. Weather's independent motion period
is required to equal Aurora's by a render-boundary static assertion. Host shader context replaces
extension modules' Platform bundle lookup, and engine resource discovery uses the same top-level
inventory convention in CMake and Python.

SceneEnvironmentQuality is copied into the renderer feature. Image dimensions, integration counts,
cache capacities, reconstruction tolerances and resolution divisor are validated; defaults and
precision remain unchanged. Cached lighting and reduced transport are independent. Reference mode
uses full-resolution direct transport while retaining the selected multiple-scattering model and
its LUTs. Cache matching checks storage descriptors, producer samples and relevant upstream settings.
No Weather core renderer dependency, new target, directory move or automatic exposure change was added.

Evidence: `cmake-build-debug/shared-weather-contracts-20261117/` (ignored local artifacts).

| Validation | Result |
|---|---|
| Affected Weather/Particle/Aurora libraries and modules, SandboxModule/SandboxEditor, AssetTool/ShaderCookTool | Debug build passed |
| Weather/Particle domain, bridge, render-source and lifetime regressions | 95/95 |
| Aurora Pipeline including shared declarations, quality validation and SPIR-V/DXIL/MSL compilation | 65/65 |
| Aurora Adaptor and renderer host regressions | 118/118 |
| Python exports, inventory discovery, project staging and CMake source ownership | 72/72 after the focused fixture correction below |
| Native quality/cache matrix across Vulkan dynamic, Vulkan render-pass and DX12 | 9/9; custom LUT dimensions, finite lighting, independent resolution/cache switches, reference override, steady hits and eviction |
| Native executable's packaged shader and registration checks | 5/5 |
| Default physical atmosphere/cloud numerical anchors, depth-edge fog, Particle medium and surface exposure reciprocity | 15/15 across Vulkan dynamic, Vulkan render-pass and DX12 |
| Fresh real sample asset cook | 15 products, zero failures |
| Fresh Vulkan/DX12 shader cook and PRODUCTS-only resolution | 138 requests including all 8 Weather entries; 378.742 seconds |
| Development and Shipping stage-runtime | Passed; source presence, module selection and unchanged product indices verified |
| Export update/check, formatting, ASCII, dependency/error-path review and strict OpenSpec validation | Passed |
| Existing staged patch SHA256 | Unchanged: e55b8712a4dea9e4886107deec759fee59d4d615ffc1bd70c452a2f18e8e9abe |

The initial build correctly rejected stale test fixture export fingerprints after the exporter changed.
Those tracked fixtures were regenerated; unchanged pass declarations only receive a provenance-stamp
update. Independent review also caught per-owner CMake export lacking dependency inventories; the
read-only context argument now resolves later-registered providers without writing their exports,
with a passing CMake regression covering spaces in paths and output isolation.

One existing Python staging fixture assumed an unspecified generator was single-config. On Windows
it selected Visual Studio, whose Release output legitimately has a configuration subdirectory.
The fixture now reads CMake's actual generator property and captures subprocess bytes to avoid the
host GBK/UTF-8 mismatch; only that failed case was rerun. Production staging needed no workaround.
The successful retry is recorded in the agent tool execution and indexed by
`python-staging-fixed-retry-evidence.json`; the earlier failed retry log is retained unchanged.

The broad native runner was deliberately stopped after its 14 relevant cases completed; its next,
incomplete profiling case is not counted. `native-quality-summary.json` indexes the completed case
logs, and the remaining physical cases use an explicit filter and separate XML. This does not claim
a full 212-case native run. A final compile-only period-contract tightening required relinking;
its first attempt encountered dxcompiler.dll held by the shader tests, and the same build passed
after test/cook processes ended. No source workaround was introduced for the file lock.

This is concentrated Debug correctness and delivery validation. Uniform-driven sample counts may
alter compiler optimization and final floating-point rounding; the default physical anchors use
their existing tolerances. No new Release GPU cost, UE image parity, Metal native run or desktop
walkthrough is claimed. Commit and archive remain deferred, and automatic exposure stays separate.

Tasks 16-17 close at 73/73 for this change and 113/113 across the five Weather changes. The
concentrated total is 307 completed C++/native cases and 72 Python cases; neither the interrupted
profiling case nor unrun native cases count toward that total.

### Submission scope update: exclude local Samples (2026-11-17)

The user excluded `engine/weather/samples/` from submission. All ten local files remain intact
and are no longer staged. Earlier Sample screenshots and cook results above remain historical
validation evidence; they do not make the demonstration project part of the submission.

Authoring tests now generate temporary Particle assets, asset manifests, Worlds and cook configs.
Shader inventory and runtime staging tests also use temporary projects, preserving their existing
Weather entry-point and Development/Shipping coverage without depending on Sample files.
No production rendering or physical-lighting code changed for this scope update.

Focused validation passed: the affected Debug test targets built, four editor authoring/editing
cases and one environment save/load/reattach case passed, three Python inventory/staging cases
passed, and all 26 CMake source-ownership cases passed. Evidence is in
`cmake-build-debug/weather-without-samples-20261117/`. This is not another full GPU validation run.
Automatic exposure remains separate; no commit or archive was performed.

### Origin rebase regression (2026-11-18)

The working tree was rebased onto `f6f27295824c3c076184438e31c2ea366da42939` from
`origin/dev_refactor_rhi`. Eight overlapping files merged automatically; independent review
confirmed that the upstream component identity, asset publication and shared resource changes
remain intact. The ten Sample files and the separate automatic-exposure change remain excluded.

Regression exposed upstream Windows asset issues outside the original Weather file list:
native path separators rejected valid child-directory destinations, root-directory-only paths
escaped product-index validation, and manifest scan reads could race with atomic replacement.
The fixes retain strict relative-path validation and use the existing manifest lock for writable
planning reads. Lock failure returns before publishing any catalog changes; only bounded Busy is
recoverable, and read-only mounts do not create locks. Test fixtures retain their fault injection
and interleaving checks using canonical path spelling and binary text writes.

The concentrated regression covered 1,125 passing C++/native cases and 77 Python cases. One
generic relocated shader-distribution case was skipped because its separate prepared fixture was
absent; it is not counted as passed. The passing native scope includes 61 FrameGraph/RHI cases
and 28 Weather cases across Vulkan dynamic, Vulkan render-pass and DX12, including all three
GPU profiling retirement cases. The asset-focused final run passed 78 cases, including a new
deterministic Busy/published-identity preservation case; the concurrent writer/scan case then
passed 20 repetitions without counting those repetitions as additional unique cases.

The two initially failing HarmonyOS Python cases passed after installing the repository-pinned
`json5==0.17.3` into the ignored validation directory. No global Python configuration changed.
The third-party version precheck still reports eight pre-existing missing/stale metadata entries;
the dependency declarations are unchanged by this rebase. Successful build/test results do not
claim that this version precheck passed, or that Metal received native validation.

Evidence and the expanded submission review are retained in
`cmake-build-debug/weather-rebase-20261118/`. No OpenSpec archive is part of this update.

### Independent review corrections (2026-11-25)

The six corrections preserve the Weather core dependency boundary and physical light units:

- Created projects declare the four optional Weather modules in their own template configuration.
- Asset cache rows remain unpublished until fresh, locked directory planning reads reconcile their
  identities. Existing directory recovery and partial-success semantics are retained.
- Individual component removal checks surviving siblings before detachment. A celestial binding
  protects its directional light; full actor teardown remains supported. Replication reports
  rejected removal rather than pretending it succeeded.
- FrameGraph transfers valid image content intervals through accepted/completed state, separately
  from layouts. Persistent imports cannot infer initialized contents from a shader-readable layout.
- Physical sky retains its vacuum boundary at zero atmosphere density. Authored gradients are
  confined to the explicit zero-step compatibility path.
- Weather controls complete independently of a rejected time increment, publishing at most one
  snapshot and retaining bounded completion backpressure.

The concentrated CPU regression has 892 unique passing cases, including six template/configuration
selection checks and 18 editor component/history cases. Seven Python runtime-staging cases and
26 CMake source-ownership cases pass.
Template validation uses the actual create command and both development/shipping staging; the
existing Weather module test loads the real DLLs, starts services and builds/advances a Weather
World. A separately generated project's Launcher was not built or run. The repository root has
no Launcher target; SandboxEditor and AssetTool are its actual hosts.

FrameGraph/RHI native validation has 161 unique passing cases across Vulkan dynamic rendering,
Vulkan render-pass and DX12. The initial upload continuation test expected an overclaimed content
range to fail during uploader submission; the strengthened contract rejects it during Compile.
Updating that expectation preserved the conservative-subset, encoding-failure and rollback checks;
all 33 ImageUploads cases passed on the targeted rerun. An unrelated existing NetworkWorld fixture
also lacked its component factory registration; registering it in the existing sole metadata owner
restored all six cases without changing production creation behavior.

The editor regression now exercises the actual component-add command's Undo rejection, unchanged
component identity/dirty/history, and successful Undo/Redo after the sibling dependency is removed.
Its existing fixture directly instantiated a DLL extension without attaching that DLL to the host
Environment. Bootstrapping the existing module entry in the sole metadata owner corrected the
fixture; all 18 selected editor cases pass without changing animation or editor production logic.

Weather native validation passes all 57 selected cases: shader compilation, lookup reuse and quality,
physical vacuum/IBL and illuminated positive control, zero-density/legacy mode separation, celestial
disks, day scattering, cloud views and analytic transmission, ground/depth clipping, height fog and
light/exposure reciprocity. The complete final count is 1,110 unique C++/native cases plus 33 Python
cases, with no remaining failures in the selected scope. These are correctness checks, not a new
GPU performance measurement or a UE visual-equivalence claim.

Affected real targets were built, including Framework, Weather modules, Aurora render/RHI modules,
network replication libraries, SandboxModule, SandboxEditor and AssetTool. The added editor history
test was compiled against those libraries. CMake source ownership, scoped formatting, OpenSpec
strict validation and diff whitespace checks pass. All 15 excluded Sample/automatic-exposure files
retain their pre-task hashes, and HEAD remains `f6f27295824c3c076184438e31c2ea366da42939`.

Evidence is retained in `cmake-build-debug/weather-fix-20261125/`, including the original failures
and separate targeted reruns. The summary merges results by executable/suite/case so repeated cases
are counted once. The generic relocated shader-distribution case remains excluded because its
separate prepared fixture is absent. Metal source is updated but has no native validation here.
Sample and automatic-exposure files remain excluded; no commit or archive is performed.
