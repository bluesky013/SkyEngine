# E1 verification - 2026-11-10

## Delivered boundary

- Weather.Interface owns neutral authoring values/validation and still links only Core. Weather remains the separate CPU simulation implementation.
- Weather.Render.Static links Weather.Interface and Aurora.Core.Static, with no Framework, Weather session or World include surface. A compile-time negative include test enforces this.
- Weather.RenderAdaptor.Static owns the reflected component, main-thread World registry and transactional frame source. Weather.Render depends on Weather.Metadata and Aurora.Render in both engine manifests. No plugin or new Aurora target was introduced.
- The editor component is registered as `WeatherEnvironmentComponent`, distinct from Aurora's existing `EnvironmentComponent` for IBL/exposure. Shared authoring reflection has one owner, Weather.Metadata; component reflection belongs to Weather.Render.
- Aurora owns the sampled-depth request and validated SceneHeightFog contract. Weather supplies the frozen medium; Particle consumes only Aurora types and shader helpers. Scene composition rejects competing providers per output.

## Build and checks

Existing VS 2022 Debug build, existing 3RD_PATH, SKY_BUILD_WEATHER=ON. Real Weather.Metadata/World/Render, Particle.Render, Aurora core/pipeline/adaptor/runtime, SandboxModule and SandboxEditor built successfully. No source relocation, commit or archive.

| Check | Result |
| --- | --- |
| Weather.InterfaceTest | 4 passed; renderer-free authoring validation and snapshot consumers |
| WeatherTest | 9 passed; CPU simulation regression |
| Weather.AssetsTest | 4 passed |
| Weather.WorldTest | 6 passed |
| Weather.RenderTest | 2 passed; frozen payload validation, malformed flags and analytic fog limits |
| Weather.RenderAdaptorTest | 2 passed; multiple Worlds, atomic failure, source rebinding/retirement, actual component duplicate rejection/reset, JSON roundtrip, Aurora reflection coexistence |
| Weather.ModuleTest | 1 passed; real module DLLs, provider-only Aurora startup, process metadata reuse and symmetric service registration across two managers |
| Particle.RenderTest | 6 passed |
| Aurora.PipelineTest | 51 passed; sampled depth/medium routing, conflicts and existing pipeline/shader regressions |
| CMake source ownership | 26 passed |
| ShaderHeaders.Check | Passed for all registered owners |
| OpenSpec strict validation | Both add-weather-system and this change passed |

Native tests used NVIDIA GeForce RTX 3080 with validation enabled. All nine cases passed on Vulkan dynamic rendering, Vulkan render-pass and DX12 (27 case/backend combinations):

- Opaque depth fog versus the analytic reference, without selection enabled.
- Clear-depth sky with zero fog.
- Linear sky through the existing HDR tonemap.
- Perspective depth reconstruction.
- Two outputs with different settings, followed by acknowledged feature retirement and a clean scene output.
- Upward-facing procedural cloud layer at full coverage.
- Alpha, premultiplied and additive sprites evaluated at their own depth.

Evidence is under `cmake-build-debug/weather-e1-*.log`. The initial 21-case native run passed 18 and exposed the full-coverage cloud boundary; its three cases passed after correction in `weather-e1-clouds.log`. The six additional perspective/HDR cases passed in `weather-e1-projection-hdr.log`. No native validation errors were reported in these runs.

The first module test exposed uninitialized Platform access; Weather.Render now returns explicit initialization failure and the real-module fixture initializes Platform. The final fixture uses Aurora's provider-only mode and passes without a launcher window. An existing source-cache test now loads only its Aurora bundle, since dependent Weather/Particle bundles correctly prevent removing their provider. The pipeline product-cache test required a writable workspace TEMP/TMP; the final full pipeline run passed with that environment.

## Limits and next work

- E1 is a gradient sky, procedural background cloud plane and analytic height fog. It does not implement atmospheric scattering/LUTs, volumetric fog/clouds, cloud intersections/shadows, local media, dynamic IBL or temporal histories.
- W2 must map simulation snapshots to these authoring values and drive Particle precipitation through consumer-owned controls. CPU simulation is not coupled to render readiness.
- Other transparent material paths must explicitly consume the scene-medium contract. E1 covers the existing Particle sprite path.
- Native verification is Windows Vulkan/DX12. Metal/mobile, visual tuning and GPU performance budgets remain unverified. The editor was built; reflection and serialization were tested without claiming a manual UI walkthrough.
- Existing third-party PDB warnings remain. No unrelated dependency upgrades were made.
