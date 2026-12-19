# W2a verification - 2026-11-10

## Delivered boundary

- `Weather.Interface` owns default-off environment bindings, renderer-neutral `EnvironmentFrame` and pure mapping/motion helpers; it links only Core. Negative include checks prevent access to simulation host, Framework or Aurora headers.
- `Weather.RenderAdaptor.Static` resolves the existing `IWeatherWorldProvider` interface once per World per extraction, copies one snapshot into every output, and commits packet additions and cosmetic motion only after all outputs validate. Production linkage adds no Weather simulation implementation or hard Weather.World module dependency.
- `Weather.Render.Static` receives final values, bounded cloud phase and optional source stamp in an owning versioned payload. It has no World/session pointer or callback. Payload flags, identity, time and values are validated before rendering.
- Selected channels are cloud coverage, cloud wind, fog extinction and simulation animation time. Metadata remains owned by Weather.Metadata; the existing reflected component inspector and JSON path handle the new fields without custom UI.
- Optional missing/stopped sources restore authored values and host time with diagnostics. Required sources fail extraction atomically. Wrong-World/malformed snapshots always fail. Renderer retirement/rebinding does not stop Weather.
- Continuous cosmetic cloud travel uses average endpoint wind and a periodic shader domain. Pause freezes travel; seek/generation/attachment/scale/clock changes re-anchor it. This is extraction-cadence visual integration, not authoritative simulation or saved state.

## Build and checks

Used existing VS 2022 Debug cache and 3RD_PATH with SKY_BUILD_WEATHER=ON. Actual Weather.Metadata, Weather.World, Weather.Render, SandboxModule and SandboxEditor built successfully. No directory moves, commit or archive.

| Check | Result |
| --- | --- |
| Weather.InterfaceTest | 8 passed; selected channels, source validation/fallback, motion continuity/pause/seek, bounded extreme time and existing value consumers |
| Weather.RenderTest | 3 passed; immutable payload, source stamp/clock roundtrip, malformed flags and analytic fog |
| Weather.RenderAdaptorTest | 6 passed; one acquisition across changing-provider views, immutable payload, atomic retry/cache behavior, epoch rebind/reattach, reflected JSON persistence and real World transition/pause/seek/reset/retirement |
| Weather.ModuleTest | 1 passed; actual DLL initialization, manager replacement and symmetric shutdown |
| WeatherTest | 9 passed |
| Weather.WorldTest | 6 passed |
| Weather.AssetsTest | 4 passed |
| Aurora.PipelineTest | 51 passed |
| Particle.RenderTest | 6 passed |
| CMake source ownership | 26 passed |
| ShaderHeaders.Check | Passed |
| OpenSpec strict validation | W1, E1 and W2a changes passed |

The 94 unit/integration tests passed. Native readbacks on NVIDIA GeForce RTX 3080 also passed all 30 combinations: ten cases each on Vulkan dynamic rendering, Vulkan render-pass and DX12. The new driven-fog case changes the original snapshot after evaluation and changes the evaluated frame after encoding; GPU results still match the frozen medium. The complete E1 background, depth, HDR, projection, multi-view retirement, cloud and three particle-blend cases passed again.

Logs: `cmake-build-debug/weather-w2a-*.log`. Native validation reported the installed OBS hook layer's API version warning; no validation errors were reported. Unit/pipeline tests used workspace TEMP/TMP. An initial test compile lacked its explicit IWeatherSession include and was fixed. A build attempt overlapped the native test and could not copy its loaded dxcompiler DLL; the subsequent build after test exit passed. The final target list uses Weather.WorldTest and Weather.AssetsTest.

## Remaining work

W2b still needs consumer-owned Particle rate/wind/exposure contracts, camera-local precipitation ownership and day-cycle light ownership. E2 still needs atmosphere LUTs, volumetric fog/clouds, cloud shadows and dynamic IBL. Current clouds remain a procedural background plane; sky and color authoring are unchanged.

Windows Vulkan/DX12 are verified here. Metal/mobile, performance budgets and a manual editor UI walkthrough are not claimed. The editor was built and the reflected component's persistence was exercised through actual component serialization. Replacing Aurora is not an executed test; core's lack of renderer dependencies and render payload ownership are enforced boundaries for that future work.
