---
title: "Weather System Design"
description: "Current Weather subsystem ownership, simulation, World integration, authoring and acceptance boundaries."
module: "weather"
updated: "2026-12-13"
---

## Scope and current status

Weather is an engine subsystem under `engine/weather`. Its simulation depends only on Core;
World, rendering and Particle integration live in separate targets under the same subsystem.
There is no Weather plugin. This arrangement permits headless weather simulation and static
environment rendering without a simulation session, and keeps rendering refactors out of the
weather state, command and checkpoint contracts.

The implemented initial release provides global homogeneous weather, interruptible transitions,
fixed stepping, owning snapshots, wind and precipitation rates, a day clock, reflected authoring,
celestial light bindings, and rain/snow through Particle. The rendering path includes sky,
atmosphere, height fog, volumetric fog and clouds. Its physical units, lighting resources,
composition and performance constraints are specified in the
[Aurora environment design](../aurora/environment-rendering-design.md).

Atmospheric multiple scattering and its incident-light input to fog/clouds are implemented.
The combined Windows regression passes, with matched calibration captures unchanged by the
subsequent code cleanup. Post-cache Release pass profiles, the three-backend motion/update matrix
and a UE comparison with calibrated physical inputs are recorded, superseding the earlier 2–3 ms
hard target. Cloud-crossing cost and visible cloud/indirect-light differences remain explicit limits;
visual or performance parity with UE is not claimed. Measurements and revision-specific evidence
are in the [verification record](../../openspec/changes/complete-weather-initial-release/verification.md).

## Module ownership and dependencies

| Directory / target | Responsibility and dependencies |
|---|---|
| `core` / `Weather.Interface` | Values, interfaces, validation, sampling and pure environment/celestial/precipitation evaluation; depends only on Core |
| `core` / `Weather` | Concrete `WeatherSession` implementation; depends on `Weather.Interface`; its host headers have a separate include root |
| `assets` / `Weather.Assets.Static`, `Weather.Metadata` | Versioned preset/checkpoint codecs (v1/v2), `WeatherPresetAsset` (`ASSET_TYPE = "WeatherPreset"`), `.wpreset` JSON source parser/writer and shared metadata; depends on `Weather.Interface` and Framework |
| `builder` / `Weather.Builder.Static`, `Weather.Builder` | Offline `.wpreset` -> `WeatherPresetAsset` cook builder (`SKY_DEVELOP`); depends only on `Weather.Interface`, `Weather.Assets.Static` and Framework (no World/Runtime/Render/Editor dependency) |
| `adaptor` / `Weather.Adaptor.Static`, `Weather.World` | World subsystem, `WeatherVolumeComponent`, configuration and session discovery; public dependencies are `Weather.Interface` and Framework; concrete `Weather` and `Weather.Assets.Static` dependencies are private |
| `render` / `Weather.Render.Static` | Weather scene extension, background and medium composition; consumes frozen values through `Weather.Interface` and Aurora Core |
| `adaptor/render` / `Weather.RenderAdaptor.Static`, `Weather.Render` | Components, per-viewport World extraction at `cameraPosition`, celestial overrides and scene-extension registration; depends on Weather rendering, Framework and Aurora adaptor contracts |
| `adaptor/particle` / `Weather.Particle.Static`, `Weather.Particle` | Precipitation component and per-position implementation of Particle-owned input contracts; depends on Weather values, Particle and Framework |
| `editor` / `Weather.Editor.Static`, `Weather.Editor` | Reflected `.wpreset` asset editor (`IAssetViewProvider` + `IAssetViewDataProvider`) and non-destructive `"weather.preview"` dockable panel (`EditorPanelProviderRegistry` + `ReflectedFormView`); depends on `Weather.Interface`, `Weather.Assets.Static`, Framework and Sandbox editor framework (`EditorCore`/`EditorUi`/`EditorWidgets`); never depended on by core/adaptor/render/builder |
| Existing Aurora Core / Pipeline | Generic medium and lighting contracts, LUT/probe generation, scene stages, render resources, material lighting and display conversion |

`SKY_BUILD_WEATHER` controls engine integration; the pure CPU targets remain available without it.
Particle integration additionally requires `SKY_BUILD_PARTICLE`. Offline preset cooking (`Weather.Builder`) is gated by `SKY_DEVELOP`, and editor tooling (`Weather.Editor`) is gated by `SKY_BUILD_WEATHER AND SKY_DEVELOP AND SKY_BUILD_SANDBOX`.
Each production source has one compilation owner; tests and module entry points link that owner.

The adaptor is under `engine/weather/adaptor` because it belongs to the Weather subsystem and
connects its contracts to other systems. It does not become a dependency of the CPU core.
Aurora and Particle define the renderer/particle capabilities they consume; Weather implements
those integration contracts. Neither consumes `WeatherSession` or links a Weather implementation
to discover weather. Future gameplay consumers should follow the same consumer-owned interface
rule rather than introducing a global all-subsystem interface module.

The data flow is:

```text
WeatherConfig + commands -> WeatherSession -> immutable WeatherSnapshot
                                               |
authored EnvironmentSettings ------------------+-> pure EnvironmentFrame
                                               |       |
                                               |       +-> render adaptor -> frozen Aurora packet
authored PrecipitationSettings -----------------+-> Particle input adaptor
```

Renderer replacement can change the render targets and their adaptor without changing simulation
progression, command results or checkpoint format. Camera cuts, resize, multiple views and GPU
restart likewise do not reset authoritative World weather.

## State, sampling and commands

`WeatherState` has explicit units:

| Channel | Meaning |
|---|---|
| `temperature` | Kelvin |
| `humidity`, `cloudCoverage` | Fractions in `[0, 1]` |
| `wind` | World-space velocity in m/s |
| `rainRate`, `snowRate` | Water-equivalent mass flux in kg/m²/s |
| `extinction` | Optical extinction in 1/m |

The global weather state combines the base Hermite transition with named priority-ordered override layers (`SET_LAYER` / `CLEAR_LAYER`, sorted by `(priority ASC, id ASC)` and persisted in Checkpoint v2 with backward-compatible v1 loading). Spatial weather volumes (`WeatherVolume` Box/Sphere with world-to-local transform, `blendDistance`, `priority`, `weight`, and optional cooked `WeatherPresetAsset` reference via `WeatherVolumeComponent`) are published on `WeatherSystem::PreTick` and evaluated by `WeatherSnapshot::Sample` / `SampleBatch` in deterministic `(priority ASC, id ASC)` order. `WeatherParticleInputs` samples per emitter/camera position, and `EnvironmentRenderSource` evaluates each viewport at `SceneExtensionSourceView::cameraPosition`. Invalid input returns an explicit error without partially replacing a valid batch result.

`IWeatherSession` exposes command admission, snapshot acquisition, completions, diagnostics and
checkpoint save/restore. `WeatherSnapshot` owns its values and can outlive publication, World
reset or session shutdown. Snapshot acquisition and retained reads are thread-safe; session
mutation, discovery and completion draining are host-thread operations. Consumers pin one
snapshot for a coherent query batch instead of acquiring independently for each position.

Each snapshot carries `world`, `generation`, `revision`, `tick` and `clockRevision`, plus simulation
seconds, day/time-of-day, paused/stopped flags and the evaluated state. These distinguish a new
World/session, a new publication, a committed step and an explicit clock discontinuity. They
are not network replication or a content-version protocol.

Commands support transition, pause, resume, seek and time-scale changes. A transition captures
the currently evaluated state, so interrupting a transition is continuous. Admission validates
the entire command before reserving an ID. Pending commands and unread completions share the
configured bounded capacity; callers must drain completions. Applied commands receive an
`APPLIED` result and shutdown cancels admitted pending commands exactly once.

## Time, publication and lifecycle

The default simulation step is 0.1 s with at most four steps per host advance. Unprocessed elapsed
time remains visible as `timeDebt`; it is not silently discarded. Negative/non-finite deltas or
invalid scales are rejected. Seek changes absolute simulation time, clears debt and increments
`clockRevision`; it is not a hidden loop over every skipped tick.

Advance validates its elapsed input before applying controls. It then evaluates admitted commands
and time advancement as separate candidates, publishing at most once. A time-limit failure commits
valid controls and their completions, preserves the control candidate's debt and explicitly rejects
the new elapsed increment. Callers drain completions before enqueueing recovery controls. Invalid
elapsed input leaves commands and state untouched.

`WeatherSystem::PreTick` advances and publishes before actors and ordinary World subsystem ticks.
There is no second advancement in normal `Tick`. A paused or suspended host still applies control
commands while preserving simulation time and accumulated debt. Render extraction reads the
committed publication rather than advancing simulation at render cadence.

World reset revokes and stops the old binding immediately. At the next pre-actor update, the
subsystem observes the new runtime identity and creates a fresh session. Consumers resolve
`IWeatherWorldProvider` through Framework, then resolve by `World::GetRuntimeId()`; they must not
reuse the stopped session after reset. Duplicate bindings fail without replacing an owner.

`Save` and `Restore` require a live session with drained command/completion queues. A checkpoint
contains configuration, transition source/target and timing, simulation time, debt, scale,
tick and command sequence state. Restore validates before replacement, preserves command-ID
monotonicity and publishes a new clock revision. Versioned archive codecs validate external data;
GPU images, particles and render histories are not checkpoint contents.

Module metadata has a single definition owner. Shared registries use the cross-DLL Singleton
environment; normal module `Init`/`Shutdown` symmetrically register and revoke services. A loaded
DLL is not proof that the current manager initialized its service. Shutdown stops sessions,
settles commands and retires submitted render work through Aurora's lifetime mechanisms.
Recoverable failures use explicit status/results, without exceptions, RTTI downcasts or silent
replacement of another owner's registrations.

## Environment and celestial authoring

A single `WeatherEnvironmentComponent` owns the Weather environment of a World. Its settings
work without a Weather session. Optional bindings independently map cloud coverage, cloud wind,
fog extinction and cloud animation time from a snapshot. Celestial `weatherClock` is a separate
choice from the cloud animation clock.

If the optional weather source is absent or stopped, rendering uses authored settings and reports
the fallback. `requireWeather` makes that source mandatory. Invalid identity, revision or data is
an error, not permission to silently fall back. The source acquires one snapshot per World during
extraction, evaluates a pure `EnvironmentFrame`, and copies per-output packets atomically. The
render adaptor explicitly shares a packet-scoped evaluator between celestial lights and the
environment source. Successes, failures and missing bindings are frozen per World until extraction
ends; the next packet refreshes them. The scope owns its state independently of provider registration
and ends before submit/BUSY retries. Calls outside a packet scope evaluate afresh. Motion history
remains source-owned and advances only after a complete successful append. Packets
contain values and exact render resource identities, never live World/component/session pointers.

Cloud motion uses elapsed presentation time and continuous wind integration. A source generation,
clock discontinuity, attachment change or incompatible cloud scale resets its cosmetic anchor;
this does not rewrite authoritative simulation state. Multiple views of one World consume the
same evaluated environment publication.

`WeatherCelestialLightComponent` binds a sun or moon role on the same actor as an Aurora directional
light. There is one owner per role per World. The adaptor evaluates an Aurora-owned light-input
contract and overrides the extracted render packet, leaving authored light values intact. Removing
or disabling the binding restores those authored values. The current latitude/declination/hour
model supplies a controllable day cycle, not a full astronomical ephemeris.

Individual component removal first asks the surviving components to validate the operation. The
Weather render adaptor requires its directional light while the celestial binding remains attached.
Removing the binding first permits light removal. Whole-actor teardown releases all bindings through
the normal lifecycle. Framework owns the generic rejection mechanism and consumes no Weather types.

Weather metadata owns shared value reflection; `Weather.Render` owns its environment/celestial
component metadata and `Weather.Particle` owns its precipitation component metadata. The generic
reflected World configuration and inspector provide validation, undo/redo and persistence. There
is no per-setting hand-built Weather form. Editor chrome uses `EditorActionRegistry`; offline cook
uses metadata without bootstrapping a renderer.

The Weather environment component's `SetSettings` validates the complete candidate before replacing its
settings. A rejected direct or reflected edit returns failure and preserves the last valid value.
The generic reflected form stages nested edits; if a setter, command creation or command execution
fails, it restores the form's staged ancestor values without recording an undo entry or notifying
the host of an edit. Descriptor backing addresses remain stable during rollback.

Vector text editing preserves the reflected component's float/double type and uses `max_digits10`
for the initial edit text, so accepting an unchanged small physical coefficient round-trips its
value. Compact display formatting does not determine stored precision. Parsing consumes the whole
input and rejects non-finite or overflowing values before applying the edit.

JSON scalar and enum fields require scalar-shaped input: named arrays such as `unit: [1, 999]`
are rejected instead of consuming the first element. Shape, type, range and exhausted-cursor
failures report an archive error and preserve the scalar destination; World/Actor loading propagates
these errors. Explicit array-element, vector and nested-array decoding remain supported.

Regression tests construct temporary Worlds and Particle assets without depending on a
demonstration project.
Enable the `Weather` World subsystem to drive simulation bindings; a purely authored environment
does not need it. Keep the Aurora environment component for exposure/IBL settings, the Weather
environment component for sky/media settings, and explicit celestial bindings on the directional
light actors. They have separate responsibilities, not competing environment authorities.

## Precipitation through Particle

Rain and snow use existing Particle effect assets and simulation/rendering. Weather contributes
rate scale, authored exposure, wind advection, pause and source identity through Particle-owned
external input contracts. It does not duplicate emitter assets, storage or a particle renderer.
The rate multiplier derives from the selected water-equivalent flux and `referenceRate`.

The Particle component enables external inputs. Inputs for a World batch are validated before
advancement; source failure withdraws that frame and skips elapsed simulation instead of accumulating
a recovery burst. Weather pause can freeze the effect; source-generation or clock-revision changes
clear cosmetic state. Particle host delta is not multiplied by Weather time scale, and externally
driven emitters do not run a warmup with invented weather input.

Camera-relative precipitation uses WORLD simulation space and independent storage per view,
bounded by Particle's published 16-view capability with a shared World particle budget. Moving the camera moves future spawn
positions; existing particles retain their world positions. Renderer/session identities prevent
stale views from being reused. First discovery of a view can take one simulation tick.

Wind is a velocity input, transformed appropriately for local-space emitters; singular transforms
fail explicitly. Weather domain limits and Particle input capabilities have separate owners. Wind
times influence can be valid Weather output but exceed Particle's published advection limit; the
adaptor rejects the complete batch without clamping velocity or advancing simulation. Metadata and
Weather validators reuse named domain limits rather than duplicating ranges.
`exposure` is an authored scalar, not automatic shelter detection. Indoor masking,
rain collision, splashes, accumulation, dedicated streaks and soft-particle depth fading remain
outside the current implementation.

## Current follow-up backlog

| Priority | Remaining work and acceptance |
|---|---|
| Current acceptance | Initial release 80/80 tasks complete; gameplay & authoring expansion adds `WeatherPresetAsset` + `Weather.Builder`, layered weather overrides + spatial `WeatherVolumeComponent`, `Weather.Editor` (`.wpreset` editor + live `"weather.preview"` panel), host presentation clock + runtime retirement drain, and `SkyUsd` round-trip coverage |
| Current rendering work | LUT/DFG reuse is confirmed in steady GPU frames. Prioritize reconstruction/fallback diagnostics for expensive cloud crossings, then sky-probe reuse; keep physical error bounds and renderer-owned lifetimes |
| Current integration limits | Clean third-party bootstrap and unsupported-platform validation remain separate from the existing Windows native/editor evidence |
| Later extensions | Networking, automatic shelter, persistent wetness/snow, thunder/lightning and multi-layer Worley clouds |

Render-specific limits and the optimization sequence are maintained only in the
[Aurora design](../aurora/environment-rendering-design.md#performance-and-acceptance).
Detailed completed checks, captures and measurements remain in the immutable iteration evidence
in [verification.md](../../openspec/changes/complete-weather-initial-release/verification.md);
the [change tasks](../../openspec/changes/complete-weather-initial-release/tasks.md) track delivery.
