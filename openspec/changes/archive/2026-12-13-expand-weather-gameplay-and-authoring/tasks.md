# Tasks: Expand Weather Gameplay and Authoring

## Milestone 1: WeatherPreset Asset, Offline Builder, Metadata Polish, and Host Fixes
- [x] Fix monotonic `FramePacket::timeSeconds` in `AuroraModule` and `EditorRenderer` and drain `SceneExtensionRetirementQueue` in `AuroraModule::Pump`
- [x] Add `WeatherPresetAsset`, `WeatherPresetSourceData` (`.wpreset` JSON), and `LoadWeatherPresetAsset` in `engine/weather/assets` (`Weather.Assets.Static` / `Weather.Metadata`)
- [x] Create `engine/weather/builder` (`Weather.Builder.Static`, `Weather.Builder`, `Weather.BuilderTest`) and wire CMake, `modules_editor.json`, `modules_asset_tool.json`, and `test_module_configuration.py`
- [x] Enrich `WeatherMetadata.cpp` (`LABEL`, `TOOLTIP`, `ORDER`, `RANGE_STEP`, `COLOR_SPACE`) and add `Vector3` linear color support in `PropertyEditor` / `ColorReflectedWidget`
- [x] Add unit tests in `Weather.AssetsTest` and `Weather.BuilderTest`

## Milestone 2: Layered Weather Blending and Spatial Weather Volumes
- [x] Add named layer overrides (`SET_LAYER`, `CLEAR_LAYER`, `WeatherLayerState`) to `WeatherTypes`, `WeatherSession`, and `WeatherArchive` (v2 checkpoint with v1 backward compatibility)
- [x] Add `WeatherVolumeShape` / `WeatherVolume` and spatial evaluation in `WeatherSnapshot::Sample` / `SampleBatch` and `WeatherSession::SetVolumes`
- [x] Add `WeatherVolumeComponent` and `WeatherVolumeRegistry` in `engine/weather/adaptor` with `WeatherPresetAsset` resolution and `PreTick` transform gathering
- [x] Wire per-position sampling in `WeatherParticleInputs` and per-viewport `cameraPosition` sampling + motion continuity in `EnvironmentFrameEvaluator` / `EnvironmentRenderSource`
- [x] Add unit tests across `WeatherTest`, `Weather.InterfaceTest`, `Weather.AssetsTest`, `Weather.WorldTest`, `Weather.RenderAdaptorTest`, and `Weather.ParticleTest`

## Milestone 3: Weather.Editor Module and Sandbox Panel Seam
- [x] Add `EditorPanelProviderRegistry` in `EditorUi` and wire host observer + tick in `SandboxModule` / `SandboxEditorSetup`
- [x] Create `engine/weather/editor` (`Weather.Editor.Static`, `Weather.Editor`, `Weather.EditorTest`) with `.wpreset` `IAssetViewProvider` / `IAssetViewDocument` / `IAssetViewDataProvider`
- [x] Implement dockable reflected `"weather.preview"` panel (`ReflectedFormView` + `EditorActionRegistry`) for live time-of-day seek, pause/resume, time scale, preset transitions, and `"editor.preview"` layer override
- [x] Wire `Weather.Editor` into `engine/CMakeLists.txt`, `engine/weather/CMakeLists.txt`, and `configs/modules_editor.json`

## Milestone 4: USD Round-Trip Tests, Docs, and Full Verification
- [x] Add `SKY_USD_TEST_WEATHER=1` in `plugins/usd/builder/CMakeLists.txt` and `plugins/usd/editor/CMakeLists.txt` and add full Weather round-trip + invalid-value tests in `UsdSceneBuilderTest.cpp` and `UsdSceneDocumentTest.cpp` (compiled/executed when OpenUSD SDK / `SKY_BUILD_USD=ON` is present)
- [x] Update `docs/features/weather-system-design.md` with new targets, Preset assets, layered blending, spatial volumes, and host clock fix
- [x] Configure CMake, build all affected targets, run all C++ and Python test suites, verify `CMakeSourceOwnership`, and run `SandboxEditor.exe` Vulkan/DX12 smoke tests
