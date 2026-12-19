# weather Specification

## Purpose

Define SkyEngine's engine-owned weather foundation (`engine/weather`): Core-only value contracts and simulation host (`Weather.Interface` / `Weather`), transactional preset/checkpoint codecs and sole metadata ownership (`Weather.Assets.Static` / `Weather.Metadata`), World-scoped session isolation (`Weather.Adaptor.Static` / `Weather.World`), and authored or weather-bound physical environment rendering (`Weather.Render.Static` / `Weather.RenderAdaptor.Static` / `Weather.Render`) covering sky, atmospheric scattering, volumetric clouds, SI-unit analytic and volumetric height fog, and photometric day-cycle celestial lighting, governed by `SKY_BUILD_WEATHER`.

## Requirements

### Requirement: Layered Headless Weather Foundation & Interface Isolation

`engine/weather/core` SHALL split read-only snapshot, physical environment, and validation contracts (`Weather.Interface`, STATIC, linking only `Core`) from the concrete simulation host (`Weather`, exposing `WeatherSession.h`), ensuring `Weather.Interface`, `Weather.Assets.Static`, and public `Weather.Adaptor.Static` headers never expose `WeatherSession`, `Framework` (in core), Aurora, editor, builder, or plugin types. When `SKY_BUILD_WEATHER` is `OFF`, `Weather.Interface` and `Weather` SHALL remain buildable and testable while asset, World, and render modules are omitted.

#### Scenario: Value consumer links Weather.Interface without session or renderer dependencies

- **WHEN** a consumer links `Weather.Interface` and constructs or queries a `WeatherSnapshot` from authored values, or builds with `SKY_BUILD_WEATHER=OFF`
- **THEN** physical validation and sampling execute without linking `Weather`, `Framework`, or Aurora, and public asset/World headers keep `WeatherSession` inaccessible

### Requirement: Immutable Validated Snapshots, Bounded Stepping & Explicit Commands

`Weather` SHALL validate finite physical channels and publish owning immutable `WeatherSnapshot` instances (`WeatherState` and `WeatherStamp`) before actor ticks, rejecting invalid inputs without overwriting published state or query output. Simulation SHALL advance in bounded fixed steps exposing unapplied remainder in `WeatherDiagnostics`, begin interrupted transitions continuously from the current evaluated state, halt time advancement while paused without blocking controls, validate elapsed arguments before processing controls (publishing at most one snapshot per `Advance`), and enforce bounded command-completion backpressure (`Applied` or `Cancelled`) with `Stop()` revoking mutation and cancelling pending commands.

#### Scenario: Interrupted transition stays continuous and capacity-one seek recovers cleanly

- **WHEN** an active clear-to-rain transition is interrupted mid-way by snow, or a capacity-one session accepts a seek to the maximum legal time followed by a positive delta exceeding the time limit
- **THEN** the new transition continues seamlessly from the current evaluated state, the valid seek completes once while the out-of-range increment fails explicitly preserving time debt, and subsequent valid commands resume after draining completions

### Requirement: Transactional Checkpoints, Sole Metadata Ownership & World Session Isolation

`Weather.Assets.Static` / `Weather.Metadata` SHALL be the sole process-wide reflection owner and provide transactional versioned preset and `WeatherCheckpoint` codecs validating enum boundaries, truncation, and payload bounds before publication (retaining caller output on failure and restoring active transitions without persisting runtime pointers or World identity). `Weather.Adaptor.Static` / `Weather.World` (`WeatherSystem`, `IWeatherSession`, `IWeatherWorldProvider`) SHALL expose typed World sessions without RTTI downcasts, isolate concurrent World/PIE instances, revoke stale session generations on `World::Reset()` or detach, and register/unregister services symmetrically across `Init`/`Shutdown`.

#### Scenario: Checkpoint restores mid-transition state across isolated Worlds and revokes stale handles

- **WHEN** a drained session saves a `WeatherCheckpoint` mid-transition and restores it into another initialized World, and the original World subsequently resets or detaches
- **THEN** equal fixed steps produce equivalent weather while keeping the destination World's identity, and retained handles from the reset World reject further mutation while the reset World obtains a fresh session before actors tick

### Requirement: Physical Environment Rendering, Analytic/Volumetric Fog & Celestial Lighting

`Weather.Render.Static` (`EnvironmentRenderFeature`), `Weather.RenderAdaptor.Static` (`EnvironmentComponent`, `CelestialLightComponent`, `EnvironmentRenderSource`, `EnvironmentFrameEvaluator`, `WeatherLightInputs`), and `Weather.Render` SHALL render authored gradient/physical sky, atmospheric scattering, bounded volumetric cloud density, and SI-unit exponential analytic or explicit volumetric height fog from frozen renderer-neutral `EnvironmentFrame` and `PhysicalEnvironmentSettings` without accessing a live World/session during execution or double-counting fog/atmosphere across opaque and transparent depth. `CelestialLightComponent` and `Singleton<CelestialLightRegistry>` SHALL enforce at most one sun and one moon binding per World, supply photometric lux/EV100 lighting via `ISceneLightInputProvider` without mutating authored light or transform data, validate reflected edits and JSON loads atomically (preserving prior state and undo stacks on conflict), and register Weather shaders (`VSMain`, `FSMain`, `FSIntegrate`, `FSResolve`) in project cook/staging inventories and standard game templates.

#### Scenario: Depth-correct physical medium composition and atomic celestial binding validation

- **WHEN** opaque and transparent surfaces intersect physical clouds and atmosphere-lit analytic or volumetric height fog, or a reflected edit/JSON load introduces invalid values or a duplicate sun/moon role
- **THEN** each surface segment receives depth-clipped scattering and fog transmittance exactly once before tonemap, conflicting celestial edits fail atomically without modifying live state or undo history, and project staging cooks/delivers all four Weather shader entry points

### Requirement: Packet-Scoped Weather Presentation Binding & Readiness Contract

`EnvironmentFrameEvaluator` and `EnvironmentRenderSource` SHALL acquire one committed `WeatherSnapshot` per World per render packet shared across multiple views and sun/moon lights, mapping selected cloud coverage, cloud wind, and fog extinction channels into owned `EnvironmentFrame` values without mutating authored data or advancing simulation. Bindings SHALL distinguish optional-source authored fallback (emitting `EnvironmentBindingIssue` diagnostics without retaining stopped sessions) from required-source failure (failing packet append cleanly without registering partial features or advancing motion history), drive cosmetic cloud phase from the committed simulation clock (pausing cleanly and re-anchoring on seek clock revisions), and preserve live World component ownership across render-service restarts or renderer device epoch changes.

#### Scenario: Multi-view packet shares one snapshot and enforces optional fallback vs required failure

- **WHEN** two views and celestial lights render one transitioning World in a single packet, or a driven environment loses an optional vs required Weather source
- **THEN** all views and lights share one snapshot stamp (retaining original queued packet values across later edits/ticks), optional loss falls back to authored settings with diagnostics, and required loss fails append without corrupting motion history
