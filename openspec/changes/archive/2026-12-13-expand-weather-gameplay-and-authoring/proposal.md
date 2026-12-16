# Expand Weather Gameplay and Authoring

## Why

The initial Weather release established deterministic global weather simulation, Aurora physical environment rendering, Particle precipitation binding, and basic reflected property editing. Four high-value gameplay and authoring capabilities remain missing:

1. **First-class Weather Preset assets and offline cook**: `WeatherArchive` currently only provides low-level binary codecs without an `AssetManager` asset type, `.wpreset` source schema, or offline `Weather.Builder` target.
2. **Layered blending and spatial weather volumes**: `WeatherSession` only supports a single base transition, and `WeatherSnapshot::Sample(pos)` returns a spatially uniform global state rather than blending regional weather volumes by shape, blend distance, and priority.
3. **Authoring UX and live preview**: Weather has no dedicated `Weather.Editor` module for editing `.wpreset` assets or previewing time-of-day / weather transitions live in Sandbox without dirtying scene documents, and `WeatherMetadata` lacks rich UI metadata (`TOOLTIP`, `ORDER`, `RANGE_STEP`, `COLOR_SPACE`).
4. **USD round-trip coverage and host wiring fixes**: `SkyUsd` tests do not cover Weather components or subsystem configs, and two known host wiring gaps prevent authored cloud motion (`FramePacket::timeSeconds` staying `0.0`) and clean runtime extension retirement (`AuroraModule` not draining `SceneExtensionRetirementQueue`).

## What Changes

- **Host fixes**:
  - Track monotonic presentation time in `AuroraModule::Pump` and `EditorRenderer::Tick` and populate `FramePacket::timeSeconds`.
  - Drain `SceneExtensionRetirementQueue` inside `AuroraModule::Pump`.
- **WeatherPreset asset & offline Builder**:
  - Add `WeatherPresetAsset` (`ASSET_TYPE = "WeatherPreset"`, `SERIALIZE_TYPE = BIN`), `WeatherPresetSourceData` (`.wpreset` JSON schema, pure `WeatherState`), and `RegisterWeatherAssets` owned by `Weather.Metadata`.
  - Add `engine/weather/builder` (`Weather.Builder.Static`, `Weather.Builder` under `SKY_DEVELOP`) to cook `.wpreset` JSON sources into binary `WeatherPresetAsset` products without linking World/Runtime/Editor.
  - Enrich `WeatherMetadata` with `LABEL`, `TOOLTIP`, `ORDER`, `RANGE_STEP`, and `COLOR_SPACE` attributes, and teach `ColorReflectedWidget` / `PropertyEditor` to handle `Vector3` linear color properties.
- **Layered weather blending & spatial volumes**:
  - Extend `WeatherSession` / `WeatherCommand` / `WeatherCheckpoint` (v2 archive, backward-compatible with v1) with named weighted override layers (`SET_LAYER`, `CLEAR_LAYER`) blended deterministically by `(priority, id)`.
  - Extend `WeatherSnapshot` with sorted spatial `WeatherVolume` entries (Box and Sphere, world-to-local transform, `blendDistance`, `priority`, `weight`, `WeatherState`) evaluated in `WeatherSnapshot::Sample` / `SampleBatch`.
  - Add `WeatherVolumeComponent` (`Weather.Adaptor.Static`) supporting inline `WeatherState` or cooked `WeatherPresetAsset` UUID references, pushed to `WeatherSession` on `WeatherSystem::PreTick`.
  - Sample spatial volumes per emitter/camera position in `WeatherParticleInputs`, and per viewport `cameraPosition` in `EnvironmentRenderSource` / `EnvironmentFrameEvaluator` with per-view motion continuity.
- **Weather Editor module & Sandbox panel seam**:
  - Add cross-DLL `EditorPanelProviderRegistry` in `EditorUi` and wire `SandboxModule` so subsystem editor modules can register dockable panels cleanly without reverse dependencies.
  - Add `engine/weather/editor` (`Weather.Editor.Static`, `Weather.Editor`) providing:
    - `.wpreset` `IAssetViewProvider` / `IAssetViewDocument` (using `ReflectedFormView` + `CommandService`) and read-only `IAssetViewDataProvider`.
    - Dockable `"weather.preview"` panel (`ReflectedFormView` + `EditorActionRegistry`) for non-destructive live time-of-day seek, pause/resume, time scale, preset transitions, and `"editor.preview"` layer override.
- **USD round-trip coverage & docs**:
  - Add `SKY_USD_TEST_WEATHER=1` tests in `SkyUsd.BuilderTest` and `SkyUsd.EditorTest` covering `WeatherConfig`, `WeatherEnvironmentComponent`, `WeatherCelestialLightComponent`, `WeatherPrecipitationComponent`, and `WeatherVolumeComponent`.
  - Update `docs/features/weather-system-design.md`, `configs/modules_*.json`, and `python/tests/test_module_configuration.py`.

## Non-Goals

- Adding `EnvironmentValues` visual overrides inside `WeatherPreset` (presets remain pure `WeatherState` so they stay decoupled from art/lighting look).
- Volumetric cloud raymarching / sky-probe caching / GI lighting upgrades (tracked separately under Aurora environment rendering).
- Network replication, automatic indoor shelter detection, or persistent surface wetness/snow accumulation.
