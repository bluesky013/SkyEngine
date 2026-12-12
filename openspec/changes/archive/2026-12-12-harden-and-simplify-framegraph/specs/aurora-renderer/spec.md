## ADDED Requirements

### Requirement: Cached native sampler deduplication

`FrameComposer` / renderer composition SHALL cache native RHI `Sampler` instances keyed by canonical `Sampler::Descriptor` per device epoch so per-draw material binding reuses existing native samplers rather than calling `Device::CreateSampler` on every draw call.

#### Scenario: Repeated material draws reuse native samplers
- **WHEN** hundreds of draws bind materials with identical `Sampler::Descriptor` values across multiple frames
- **THEN** `Device::CreateSampler` is invoked once per unique descriptor per device epoch and samplers are invalidated cleanly on device epoch change

### Requirement: Non-throwing registry and parameter materialization hygiene

`FrameFeatureRegistry` SHALL reclaim retired tombstone entries once their leases expire so repeated feature/extension registration and unregistration never exhausts the 1024-entry capacity, and SHALL NOT use throwing `std::map::at()` lookups. `PreparedRaster` SHALL use checked `std::get_if` instead of unchecked `std::get`. `FrameComposer::MaterializeParameters` SHALL validate and build each uncached binding group once rather than invoking redundant `SetRasterBindings` passes. `PassResourceBindings::ApplyTransaction` SHALL resolve inactive/dead-stripped uniform declarations against `reflection.declaredBlocks`. `FrameGraphBuilder` SHALL preserve resource debug names when `SKY_ENABLE_RESOURCE_NAME` is enabled.

#### Scenario: Feature registration cycles past capacity limit
- **WHEN** features or extensions are registered, retired, and collected more than 1024 times over a renderer lifetime
- **THEN** retired entries are erased from registry maps and subsequent registrations succeed without hitting the active-entry limit

#### Scenario: Inactive uniform declaration with explicit range
- **WHEN** a draw binds an explicit uniform range for a uniform present in `reflection.declarations` and `reflection.declaredBlocks` but omitted from active `reflection.blocks`
- **THEN** `PassResourceBindings::ApplyTransaction` resolves the layout cleanly instead of failing with a missing-block error

### Requirement: Simplified pass submission and dead-helper retirement

`Fullscreen` pass submission SHALL be provided via non-virtual `FrameGraphDeclarations::Fullscreen` and free helpers (`ValidateFullscreenPass` / `SubmitFullscreen`) forwarding to `Raster()` rather than a pure-virtual method overridden across `FrameComposer` and extension wrappers. Unused `PreparedRasterView::pins`, unused `PassResourceBindings::Apply(RasterDraw&, span)`, and production `RasterShaderResolver.{h,cpp}` SHALL be retired (keeping only the test-only `ResolveRasterShader` helper in `GpuTestSupport.h`). `DeviceFrameDispatcher.h` SHALL be retired and tests SHALL reference `sky::TaskDispatcher` directly.

#### Scenario: Fullscreen helper preserves triangle validation
- **WHEN** a caller submits a fullscreen pass through the free helper with a single 3-vertex generated draw or with an invalid vertex buffer
- **THEN** valid calls forward cleanly to `Raster()` and invalid draws fail with `INVALID_ARGUMENT`
