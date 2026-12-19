## Context

Depends on active add-weather-system and add-weather-environment-rendering. World::PreTick publishes Weather snapshots before actors/subsystems. E1 already freezes static values into a per-output packet. The render target cannot link Weather or Framework; the adaptor may use the existing IWeatherWorldProvider contract.

## Decisions

- Keep EnvironmentSettings as authored data. Add grouped EnvironmentWeatherBinding booleans, default false, selecting only coverage, cloud wind, extinction and animation clock. These channels use the same physical units, with no implicit gain or exposure changes. Metadata remains solely owned by Weather.Metadata.
- Weather.Interface evaluates an EnvironmentFrame from settings, optional committed snapshot and host time. This function has no provider, World, shader, device or session control dependency. A frame includes final values, bounded cloud phase, animation time, clock selection and optional source stamp.
- The main-thread source acquires one snapshot per World per Append and validates identity, generation, revision, finite values and clock. It evaluates all additions before modifying the packet or motion cache. Multi-view outputs copy the same evaluated frame. Renderer execution receives values only, never provider/session callbacks.
- With no driven channels, no Weather service is queried. With driven channels, requireWeather selects explicit failure when the source is missing/stopped; otherwise authored values and host clock are restored immediately. Required failure preserves the packet. GetIssues exposes fallback diagnostics, with transition-only logging. Invalid source identity/data is an error, not a fallback.
- The source caches only visual motion, never session pointers. It integrates cloud phase incrementally between acquired frames using average endpoint wind, wrapping a periodic shader domain. Duplicate views/revisions do not advance it twice. First observation, clock changes, generation/world changes, time regression and cloud-scale/clock-mode changes re-anchor phase. Absent/disabled/detached Worlds are pruned. Renderer device/host rebinding retains the source's motion; module replacement re-anchors cosmetic phase without changing simulation.
- Payload version changes are internal frame-wire changes, not persisted asset/checkpoint changes. Integer flags are validated before constructing booleans; static payloads carry no Weather identity. Existing static EncodeEnvironment remains available.

## Scope and risks

W2a maps the already-rendered channels only. Particle rate/wind/exposure controls, camera-local precipitation ownership and sun/moon driving are not partially implemented here: they require consumer-owned contracts and their own acceptance. Atmosphere/volume rendering remains E2. The motion integration is cosmetic and sampled at extraction cadence, not authoritative wind integration or a persisted checkpoint field.

Required binding errors follow the existing renderer-host rejection contract; optional fallback is the default for editor authoring. Static scenes and headless Weather remain independent. No new hard module dependency on Weather.World is added.

## Verification

Pure tests run without Weather/Framework/Aurora include roots. Adaptor tests use a changing fake provider to prove one acquisition per World, transactional failure and immutable queued data, then real World publication for transitions, pause/seek/reset and source retirement while simulation continues. Native Vulkan dynamic/render-pass and DX12 tests render a frozen driven medium after the original inputs change. Build actual Weather modules and Sandbox, check source ownership and existing E1/CPU regressions.
