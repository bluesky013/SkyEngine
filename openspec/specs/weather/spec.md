# Weather Subsystem Specification

## Purpose

Defines Weather preset asset authoring and offline cooking, layered weather override blending, spatial weather volumes, host presentation clock and extension retirement guarantees, `Weather.Editor` live preview tooling, and USD round-trip coverage.

## Requirements

### Requirement: WeatherPreset Asset and Offline Cook
The Weather subsystem SHALL provide a first-class `WeatherPresetAsset` (`ASSET_TYPE = "WeatherPreset"`, binary cooked product) authored from `.wpreset` JSON source files (`WeatherPresetSourceData`, pure `WeatherState`) and cooked offline by `Weather.Builder` without depending on World, Runtime, Render, or Editor modules.

#### Scenario: Cook and load valid preset
- **WHEN** `WeatherPresetBuilder` cooks a valid `.wpreset` JSON source containing `version = 1` and a valid `WeatherState`
- **THEN** it produces a binary `WeatherPresetAsset` product carrying `sourceHash` and the validated `WeatherState` that round-trips cleanly through `AssetManager` and `LoadWeatherPresetAsset`

#### Scenario: Reject invalid preset source or corrupt product
- **WHEN** a `.wpreset` source has an unsupported version, invalid field shape, or out-of-range `WeatherState` value, or a binary product is truncated/corrupt
- **THEN** cooking or loading fails explicitly with an error without mutating caller output state

### Requirement: Layered Weather Blending
`IWeatherSession` / `WeatherSession` SHALL support named weighted weather override layers via `WeatherCommandType::SET_LAYER` and `CLEAR_LAYER` (appended before `END`), blended deterministically over the base transition by `(priority ASC, id ASC)`, and persisted in `WeatherCheckpoint` v2 (while remaining able to load v1 checkpoints).

#### Scenario: Priority-ordered layer fade and clear
- **WHEN** two named layers with different priorities are applied via `SET_LAYER` and later removed via `CLEAR_LAYER`
- **THEN** `EvaluateWeather` and published `WeatherSnapshot` deterministically blend layers in ascending priority order using smoothstep fades and prune cleared layers once their fade completes

### Requirement: Spatial Weather Volumes
`WeatherSnapshot::Sample` and `SampleBatch` SHALL evaluate sorted spatial `WeatherVolume` entries (Box and Sphere shapes with world-to-local transform, `blendDistance`, `priority`, and `weight`) in deterministic `(priority ASC, id ASC)` order. `WeatherVolumeComponent` SHALL publish active actor volumes to `WeatherSession` during `WeatherSystem::PreTick`, supporting both inline `WeatherState` and cooked `WeatherPresetAsset` references.

#### Scenario: Smooth spatial transition across overlapping volumes
- **WHEN** a position moves from outside a volume through its `blendDistance` falloff into its interior and into a higher-priority overlapping volume
- **THEN** `WeatherSnapshot::Sample` produces a continuous Hermite transition and higher-priority volumes take deterministic precedence

#### Scenario: Per-position precipitation and per-viewport environment sampling
- **WHEN** a World contains active spatial weather volumes
- **THEN** `WeatherParticleInputs` samples weather at each request's world position and `EnvironmentRenderSource` evaluates each viewport's environment frame at `SceneExtensionSourceView::cameraPosition` with independent per-viewport cloud motion continuity

### Requirement: Host Presentation Clock and Extension Retirement
`AuroraModule` and `EditorRenderer` SHALL advance a monotonic `FramePacket::timeSeconds` from finite positive frame deltas so authored cloud motion progresses without requiring `weather.simulationClock`, and `AuroraModule` SHALL drain `SceneExtensionRetirementQueue` into `RetireSceneExtension` commands.

#### Scenario: Authored cloud motion without simulationClock
- **WHEN** a host ticks with positive deltas and `EnvironmentSettings::weather.simulationClock == false`
- **THEN** successive `FramePacket::timeSeconds` values increase monotonically

### Requirement: Weather Editor Module and Sandbox Panel Seam
`EditorUi` SHALL expose a cross-DLL `EditorPanelProviderRegistry` seam consumed by `SandboxModule`, and `Weather.Editor` SHALL register a reflected `.wpreset` asset editor (`IAssetViewProvider` + `IAssetViewDataProvider`) and a dockable reflected `"weather.preview"` panel driven by `ReflectedFormView` and `EditorActionRegistry` for non-destructive live time-of-day and preset preview.

#### Scenario: Non-destructive live preview in Sandbox
- **WHEN** a user edits time-of-day, pause, time scale, or preview preset layer in `WeatherPreviewPanel` for an active World
- **THEN** commands are dispatched to the live `IWeatherSession` without modifying authored scene components or dirtying the scene document

### Requirement: USD Authoring and Cook Round-Trip
`SkyUsd.BuilderTest` and `SkyUsd.EditorTest` SHALL verify `.usda` authoring and `CookWorldData` round-trip persistence for `Weather` World configuration, `WeatherEnvironmentComponent`, `WeatherCelestialLightComponent`, `WeatherPrecipitationComponent`, and `WeatherVolumeComponent`, including rejection of invalid values.

#### Scenario: USD cook preserves all Weather components and config
- **WHEN** a World containing `Weather` subsystem config and all Weather components (including a `WeatherVolumeComponent` with preset UUID) is authored to USD and cooked via `CookWorldData`
- **THEN** the cooked `WorldAssetData` passes validation and matches all authored field values
