# Weather Particle binding verification - 2026-11-11

## Delivered boundary

Scene Particle emitters can opt into committed Weather rain/snow, authored exposure, wind advection and pause. Particle still owns effect assets, simulation, storage, budgets and rendering. The bridge creates neither camera-following emitters nor effect assets.

| Architecture status | Boundary | Evidence | Required correction / remaining work |
| --- | --- | --- | --- |
| OK | Core logic | Weather.Interface owns pure Precipitation evaluation; Particle owns ParticleInputs and solver advection. Both targets link only Core | None for this slice |
| OK | Consumer-owned interface | Weather.Particle.Static links Weather.Interface, Particle and Framework; its production sources do not include ParticleSystem or renderer headers | Weather.ParticleContractTest enforces negative include boundaries |
| OK | World and immutable presentation | Particle resolves an ordered batch, validates before control application, records opaque source stamps and owns render snapshots | Camera-local views still require new Particle view identity/lifecycle contracts |
| OK | Metadata and modules | Weather.Metadata owns settings; Weather.Particle owns component reflection and symmetric provider registration | No plugin or new Aurora target; no manual settings UI |
| OK | Compile/runtime selection | Derived SKY_BUILD_WEATHER_PARTICLE is true only when Weather and Particle integration are both enabled | Four generated build-option combinations verified without altering the active build cache |

External-input effects initialize without authored warmup emission. Zero rate/exposure stops new particles while existing ones age. Pause freezes stepping; source generation or clock changes reset cosmetic storage. Local effects transform world advection through the inverse actor transform; singular/invalid transforms fail. Advection changes displacement independently of authored velocity/gravity.

Input failure applies no controls or per-frame solver step, withdraws the World's render snapshot and reports ParticleSystem::GetLastError. Existing component/product reconciliation remains independent and can replace instances. Other World instances remain independent. Failure checks include missing service/binding, incomplete batches, invalid values, wrong-World and older revisions. World Reset now withdraws the previously published World identity immediately, even though Framework assigns its new runtime ID before reset callbacks.

## Build and checks

Existing VS 2022 Debug cache, existing 3RD_PATH, SKY_BUILD_WEATHER=ON and SKY_BUILD_PARTICLE=ON. Actual Weather.Metadata/World/Render/Particle, Particle.Assets/World/Render/Editor, SandboxModule and SandboxEditor built successfully. The first integration test compile was fixed by adding its explicit WorldDesc include; final builds passed.

| Executable/check | Result |
| --- | --- |
| Weather.ParticleTest | 6 passed: real World rain/snow coherence, one acquisition, retained frames, pause/seek/exposure/reset, wrong World/invalid batch/provider loss and recovery, local advection, reflected settings persistence, incomplete/invalid/regressing consumer batches and generation reset |
| Weather.ParticleContractTest | 1 passed with production bridge include roots only; empty batches require no Weather service and invalid World preserves output |
| Weather.InterfaceTest | 10 passed, including pure precipitation channel mapping, units, validation, stop and multiplier bounds |
| WeatherTest | 9 passed |
| Weather.WorldTest | 6 passed |
| Weather.AssetsTest | 4 passed |
| Weather.RenderTest | 3 passed |
| Weather.RenderAdaptorTest | 6 passed |
| Weather.ModuleTest | 1 passed across two ModuleManagers, loading actual Weather.Particle/Particle.World DLLs and verifying provider revocation and unique metadata |
| ParticleTest | 22 passed, including independent advection and invalid setter preservation |
| Particle.WorldTest | 8 passed |
| Particle.ModuleTest | 1 passed |
| Particle.RenderTest | 6 passed |
| Particle.EditorTest | 6 passed |
| CMake source ownership | 26 passed |
| Derived module gate | OFF/OFF, OFF/ON, ON/OFF, ON/ON produced false, false, false, true |
| OpenSpec strict validation | Passed |

All 89 unit/integration tests passed. Rebuilt Weather.NativeTest and passed all 30 existing environment/Particle readback combinations on NVIDIA GeForce RTX 3080: Vulkan dynamic rendering, Vulkan render-pass and DX12. These protect the existing sprite/fog rendering path after changing Particle frame metadata; the new precipitation control path itself is covered by CPU/World tests. No new GPU/weather-precipitation pixel test is claimed. Native validation reported the installed OBS hook API-version warning, with no validation errors.

Evidence is in `cmake-build-debug/weather-particle-*.log`. Tests used workspace TEMP/TMP. No commit, archive, source relocation or third-party upgrade was performed.

## Limits and next work

- Authoring: enable both World subsystems, assign a Particle effect, select ParticleComponent.externalInputs and add WeatherPrecipitationComponent on the same actor. Rain/snow use separate bindings; referenceRate is water-equivalent kg/m2/s, not particles/sec or mm/h.
- Existing scene emitters are shared by views. Camera-local multi-view precipitation, automatic spawn volumes and view retirement remain W2c prerequisites; current LOD still uses one World view.
- Particle time is host time with optional Weather pause. Weather time scale does not rescale particle stepping; seek/generation changes discard cosmetic history.
- Exposure is authored; physical shelter, aerodynamic drag, rain streaks and soft particles are not delivered. Day-cycle light ownership and E2 atmosphere/volumetric features remain future work.
- The editor was built and reflection/persistence tested. A manual UI walkthrough, Metal/mobile execution and performance budgets are not claimed.
