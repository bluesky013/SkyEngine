# Design: Expand Weather Gameplay and Authoring

## Module Layering & Ownership

Follows `engine/particle/{core,assets,adaptor,builder,editor}` strictly:

- `engine/weather/core` (`Weather.Interface`, `Weather`): pure CPU contracts, layered `WeatherSession`, and `WeatherSnapshot::Sample` spatial volume evaluation. Depends ONLY on `Core`.
- `engine/weather/assets` (`Weather.Assets.Static`, `Weather.Metadata`): unique metadata owner (`WeatherMetadata` + `WeatherPresetAsset` registration + `WeatherPresetSourceData` JSON parser/writer + binary `WeatherArchive` v1/v2 codecs). Depends on `Weather.Interface`, `Framework`.
- `engine/weather/builder` (`Weather.Builder.Static`, `Weather.Builder` gated by `SKY_DEVELOP`): offline `.wpreset` -> `WeatherPresetAsset` cook builder. Depends ONLY on `Weather.Interface`, `Weather.Assets.Static`, `Framework`. No World, Runtime, Render, or Editor dependencies.
- `engine/weather/adaptor` (`Weather.Adaptor.Static`, `Weather.World`): `WeatherSystem` + `WeatherVolumeComponent` + `WeatherVolumeRegistry`. Links `Weather.Assets.Static` (bottom-up) to resolve optional `WeatherPresetAsset` UUID references on volumes.
- `engine/weather/adaptor/render` (`Weather.RenderAdaptor.Static`, `Weather.Render`): evaluates `EnvironmentFrame` per `(World, ViewportId)` at `SceneExtensionSourceView::cameraPosition` when volumes exist, while keeping celestial light evaluation planetary per World.
- `engine/weather/adaptor/particle` (`Weather.Particle.Static`, `Weather.Particle`): evaluates `EvaluatePrecipitationAt(binding, *snapshot, request.position)` per request so rain/snow respond to local volumes.
- `engine/weather/editor` (`Weather.Editor.Static`, `Weather.Editor`): `.wpreset` reflected asset editor (`IAssetViewProvider` + `IAssetViewDocument` + `IAssetViewDataProvider`) and dockable `"weather.preview"` live preview panel registered via `EditorPanelProviderRegistry` + `EditorActionRegistry`. Depends on `Weather.Interface`, `Weather.Assets.Static`, `Framework`, `EditorCore`, `EditorUi`, `EditorWidgets`. Never depended on by core/adaptor/render/builder.

## Layered Weather Blending

- Appends `SET_LAYER` and `CLEAR_LAYER` to `WeatherCommandType` before `END` (preserving all existing enum numeric values).
- `WeatherCommand` carries `Name layerId`, `int32_t priority`, `float weight` in addition to `target` and `value` (fade duration seconds).
- `WeatherCheckpoint` stores `std::vector<WeatherLayerState> layers` (bounded by `WeatherLimits::MAX_LAYERS = 32`).
- `EvaluateWeather(checkpoint)` evaluates the base `source -> target` Hermite transition, then blends active layers sorted deterministically by `(priority ASC, id ASC)` using Hermite smoothstep on `[fadeStart, fadeStart + fadeDuration]` between `sourceWeight` and `targetWeight`.
- Completed `CLEAR_LAYER` entries whose target weight is `0` and `simulationSeconds >= fadeStart + fadeDuration` are pruned automatically during `Advance`.
- Binary `WeatherArchive` writes `CHECKPOINT_VERSION = 2` (with layers) and remains backward-compatible with `VERSION = 1` (loading empty layers).

## Spatial Weather Volumes

- `WeatherVolumeShape { BOX, SPHERE, END }` with explicit `END` sentinel.
- `WeatherVolume` holds `{ Uuid id, WeatherVolumeShape shape, Matrix4 worldToLocal, Vector3 halfExtents, float radius, float blendDistance, int32_t priority, float weight, WeatherState state }`.
- `WeatherSession::SetVolumes` validates all volumes (bounded by `WeatherLimits::MAX_VOLUMES = 256`), sorts them deterministically by `(priority ASC, id ASC)`, and publishes them into `WeatherSnapshot::volumes`.
- `WeatherSnapshot::Sample(pos, out)` starts from `state` (global base + active layers) and blends each volume in sorted order using signed outer distance in local space (`worldToLocal * pos`), C1 Hermite falloff over `blendDistance`, and `alpha * weight`. When `volumes.empty()`, it takes a zero-overhead fast path.
- `WeatherVolumeComponent` attaches per `(world, actor)` in `WeatherVolumeRegistry` (`Singleton`). In `WeatherSystem::PreTick`, active enabled volumes compute `worldToLocal` from `TransformComponent::GetWorldMatrix()` (rejecting/skipping singular matrices cleanly without throwing or producing NaNs), resolve optional `presetAsset` UUID via `AssetManager`, and push the resulting vector to `WeatherSession` before `Advance`.

## Host Presentation Clock & Retirement Queue

- `AuroraModule` and `EditorRenderer` accumulate monotonic `double presentationSeconds` from finite positive `delta` and populate `FramePacket::timeSeconds` before light extraction and scene extension append.
- `AuroraModule::Pump` drains `SceneExtensionRetirementQueue::Get()` into `pending->featureCommands` as `RetireSceneExtension`, matching `EditorRenderer`.

## Editor Integration & UI Compliance

- `EditorPanelProviderRegistry` (`Singleton` in `EditorUi`) provides a generic cross-DLL seam for subsystem editor modules to register dockable panels (`id`, `title`, `CreateView`, `Tick`) with host observer notification for modules loaded after `SandboxModule::BuildEditor`.
- `Weather.Editor` strictly uses `ReflectedFormView` + `CommandService` + `EditorActionRegistry` + `UiSkin`/`UiTheme` with zero hand-drawn config forms.
- `WeatherPreviewPanel` binds a reflected `WeatherPreviewState` struct to `ReflectedFormView`, reading/sending commands to the active `EditorWorldContext` World's `IWeatherSession` via `Interface<IWeatherWorldProvider>` without mutating or dirtying scene documents.
