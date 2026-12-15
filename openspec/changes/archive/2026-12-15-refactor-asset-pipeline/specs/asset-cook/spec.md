## REMOVED Requirements

### Requirement: Cook worker protocol integrity
**Reason**: Persistent streaming out-of-process cook worker IPC (`CookProtocol`/`CookWorker`/`OutOfProcessCookRunner`) is removed in favor of stateless batch `AssetTool` CLI and in-process `cookPool` execution.
**Migration**: Invoke `AssetTool --cook-all` / `--cook-ids` for offline/CI cooking.

### Requirement: Length-prefixed frame protocol
**Reason**: Cook worker framing protocol is retired with the out-of-process worker.
**Migration**: `FrameChannel` remains available in `Framework` for general IPC needs, with multi-loop clean-EOF and restart safety fixed.

### Requirement: Log separation
**Reason**: Out-of-process cook worker stderr/stdout framing separation is retired.
**Migration**: Batch `AssetTool` writes standard diagnostics directly to stdout/stderr.

### Requirement: Protocol version handshake
**Reason**: Out-of-process cook worker protocol handshake is retired.
**Migration**: Stateless `AssetTool` CLI requires no IPC handshake.

### Requirement: Mode-agnostic cook completion
**Reason**: Only one in-process cook runner path remains in the editor; `CookMode` switching is retired.
**Migration**: Use `AssetBuilderManager` / `AssetCookService`.

### Requirement: Request and response correlation
**Reason**: Out-of-process worker request correlation IDs are retired.
**Migration**: In-process cooks correlate directly via per-request completion callbacks.

### Requirement: Worker shares the editor context
**Reason**: Persistent worker process sharing editor state is retired.
**Migration**: Editor cooks run in-process on `AssetExecutor::cookPool`; offline cooks run via stateless `AssetTool`.

### Requirement: Worker capability parity
**Reason**: Out-of-process worker parity requirement is superseded by unified `modules_asset_tool.json` and `AssetBuilderManager`.
**Migration**: Ensure builders and metadata modules are registered in `modules_asset_tool.json` and `modules_editor.json`.

### Requirement: Post-cook index visibility
**Reason**: Cross-process worker index reload synchronization is retired; `AssetManager` updates and invalidates `ProductIndexCache` directly after publish or portable reuse.
**Migration**: Call `AssetManager::RefreshProductIndex()` after external/cache index writes.

### Requirement: Worker lifecycle and failure handling
**Reason**: Persistent cook worker daemon lifecycle management is retired.
**Migration**: Stateless `AssetTool` exits with nonzero status on any build failure.

## MODIFIED Requirements

### Requirement: Project and asset cook configuration
`CookConfig` SHALL keep `targets` (platform/quality targets supporting `extends` inheritance with cycle detection and `domainSettings`) orthogonal from `bundles` (product output directories), support case-insensitive target/platform lookup, clear stale `distributions` on reload, and provide default presets for `windows`, `macos`, `linux` (`tex_pc`), `ios`, `android`, and `harmonyos` in `configs/asset_build_presets.json`.

#### Scenario: Target inheritance merges settings and rejects cycles
- **WHEN** a target specifies `"extends"` referencing a parent target
- **THEN** child settings override parent settings while cyclic `extends` chains fail configuration loading

### Requirement: Effective cook settings resolution
Effective cook settings SHALL resolve bundle defaults overlaid with per-target `domainSettings` and per-asset sparse overrides consistently across in-process editor cooking and stateless `AssetTool` batch cooking.

#### Scenario: Sparse asset override beats target and bundle defaults
- **WHEN** an asset specifies sparse cook settings for a target
- **THEN** overridden keys take precedence while unset keys inherit from the target/bundle preset

### Requirement: Manifest write API for cook overrides
`AssetDataBase::SetCookJson` SHALL validate that any non-empty cook JSON payload parses as a valid JSON object before persisting it to `assets.jsonl`.

#### Scenario: Malformed or non-object cook JSON is rejected
- **WHEN** a caller passes invalid JSON or a JSON array to `SetCookJson`
- **THEN** `SetCookJson` rejects the write without modifying the directory manifest

### Requirement: mip 生成与压缩管线
`ImageCompressor` SHALL synchronize `ispc_texcomp` dynamic module initialization with a mutex for wave-parallel cooking, validate RGBA8/mip bounds, and report explicit failure status (`HasSucceeded()`/`GetError()`) on missing symbols or `astcenc_*` errors instead of emitting zeroed blocks. `AuroraImageBuilder` SHALL skip 8-bit LDR block compression for `RGBA32_SFLOAT` HDR sources and SHALL propagate `ImageCompressor` errors as `AssetBuildRetCode::FAILED`. `ImageSource` (`ParseKtx1`/`ParseKtx2`) SHALL bounds-check header lengths, dimensions, mip/layer counts, layer-stride OOM, and slice offsets without clobbering output on failure.

#### Scenario: HDR texture under compressed bundle preset preserves float format
- **WHEN** a `.hdr` source is cooked against a bundle configured for BC7 or ASTC compression
- **THEN** `AuroraImageBuilder` emits uncompressed `RGBA32_SFLOAT` instead of feeding float data into an 8-bit LDR encoder

#### Scenario: Malformed KTX header is rejected before allocation
- **WHEN** `LoadKtx` receives a truncated KTX1/KTX2 buffer or one with oversized `kvBytes`/`layers`/`levelCount`
- **THEN** `LoadKtx` returns `false` without allocating oversized buffers or clobbering caller output

### Requirement: per-bundle 格式策略与产品 bundle
`AuroraImageBuilder` SHALL return `IsPlatformDependent() == true`, resolve image build presets using `request.bundle` (falling back to `request.target` only when `request.bundle` is empty), and ship valid `Quality` enumerators in `configs/image_build_presets.json`.

#### Scenario: Image products are marked platform-dependent
- **WHEN** `CookCache` evaluates a texture cooked for `windows` (`BC7`) while cooking `android` (`ASTC`)
- **THEN** `AuroraImageBuilder::IsPlatformDependent() == true` prevents cross-target portable reuse

### Requirement: builder 注册与 presets
`AuroraMeshBuilder` SHALL resolve mesh build presets using `request.bundle` (falling back to `request.target` only when `request.bundle` is empty). `AssetBuilderManager` SHALL guard builder lookups with `std::shared_mutex`, detach before draining on `UnRegisterBuilder`, and deduplicate/reject self-loops in `AssetBuilder::AddAssetDependency`.

#### Scenario: Mesh builder resolves presets by bundle key
- **WHEN** `AuroraMeshBuilder::Request` receives distinct `request.target` and `request.bundle`
- **THEN** it resolves presets using `request.bundle`

### Requirement: Multi-file sublayer filtering and incremental cook fingerprinting
Builders with auxiliary disk inputs (including `UsdSceneBuilder`, `SoftBodyBuilder`, and `NaviMeshBuilder`) SHALL implement `CollectAdditionalInputFiles` so `CookCache` fingerprints all referenced source files and invalidates cached products when any auxiliary input changes or becomes unreadable.

#### Scenario: Editing a referenced mesh or world invalidates dependent cook key
- **WHEN** a `.softbodyrig` source mesh or `.navmesh` source world is modified on disk
- **THEN** `CollectAdditionalInputFiles` supplies its path and `CookCache` computes a new `CookKey`

## ADDED Requirements

### Requirement: Versioned SHA-256 CookCache and cross-target portable reuse
`CookCache` SHALL compute deterministic length-prefixed SHA-256 `CookKey` fingerprints (incorporating `sourceUuid`, builder id/version, `IsPlatformDependent`, target, effective settings, source bytes, additional input hashes, and direct dependency cook keys), persist atomic per-`(target, bundle)` `.cookstate` files with collision-free filenames, skip unchanged cooks after fast 64B `SPRD v2` header validation, and reuse portable (`!IsPlatformDependent()`) products across targets via native hardlink (or atomic byte copy fallback) while refreshing `ProductIndexCache`.

#### Scenario: Warm cook skips unchanged assets and cross-target reuses portable outputs
- **WHEN** `AssetTool --cook-all` runs a second time unchanged, and then runs for another target platform
- **THEN** the warm run skips all unchanged assets and the cross-target run reuses portable products while re-cooking only platform-dependent assets

### Requirement: Orphan product reclamation
`CookCache::ReclaimOrphanProducts` SHALL remove stale `<uuid>.bin` files and stale `product.idx` entries not present in the active product set for every targeted bundle (including bundles whose sources were all deleted), reporting explicit failure if directory traversal or existing `product.idx` loading fails.

#### Scenario: Deleting a source reclaims its orphan product and index entry
- **WHEN** a source asset is deleted and `AssetTool --cook-all` completes with zero failures
- **THEN** its orphan `.bin` file and `product.idx` entry are removed from the targeted bundle

### Requirement: Stateless batch AssetTool CLI
`AssetTool` SHALL operate as a stateless batch CLI supporting `--cook-all`, `--cook-ids <csv>`, `--target`/`--platform <name>`, `--bundles <csv>`, `--audit-products <manifest>`, `--dump-index <product.idx>`, `--migrate`, and `--help`, executing independent sources within each topological wave concurrently on `AssetExecutor::cookPool`.

#### Scenario: Batch CLI inspects binary product.idx and filters bundles
- **WHEN** `AssetTool --cook-all --target macos --bundles common` and `AssetTool --dump-index <path>` are invoked
- **THEN** only the `common` bundle is cooked and `--dump-index` prints all `SPDI v1` entries

### Requirement: Builder Path Validation and Thread-Safe Registries
`SoftBodyBuilder` SHALL resolve materials using `request.bundle` (fallback `request.target`) and resolve source mounts via `AssetDataBase::CaptureSource`. `NaviMeshBuilder` SHALL validate `source.scene` via `NormalizeLogicalPath` (rejecting traversal/absolute/colon paths), guard null `GetWorkSpaceFs()`, check `NaviMeshExportMode::END`, load the source world headlessly with `skipMetadataOnlyComponents = true` (skipping registered metadata-only components without runtime factories while still rejecting unknown or duplicate component types), and record `source.scene` only as a build-time source dependency (not a runtime product dependency). `UsdComponentAdapterRegistry` SHALL protect adapter maps with `mutable std::shared_mutex`.

#### Scenario: NaviMeshBuilder rejects path traversal without polluting runtime dependencies
- **WHEN** a `.navmesh` source specifies `scene` as `"../outside.world"`
- **THEN** `NaviMeshBuilder::Request` fails with `AssetBuildRetCode::FAILED` without reading files outside the workspace

#### Scenario: Headless navigation cook skips registered metadata-only components
- **WHEN** `AssetTool` cooks a `.navmesh` referencing a `.world` containing render components registered only as persistent metadata (`Aurora.Metadata` without `Aurora.Render`)
- **THEN** `LoadWorldJson(..., skipMetadataOnlyComponents = true)` instantiates available physics/navigation components, skips registered metadata-only components, and still rejects unknown or duplicate component types
