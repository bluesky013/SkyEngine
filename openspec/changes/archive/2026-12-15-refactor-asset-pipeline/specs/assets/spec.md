## REMOVED Requirements

### Requirement: Cook supports in-process and out-of-process runners
**Reason**: Replaced by stateless in-process `AssetBuilderManager` execution on `AssetExecutor::cookPool` and stateless batch `AssetTool` CLI; persistent streaming worker IPC is removed.
**Migration**: Use `AssetCookService` / `AssetBuilderManager` in the editor and `AssetTool --cook-all` / `--cook-ids` in offline/CI builds.

### Requirement: Registered derived-data builders
**Reason**: Framework `DerivedDataCache` was only used for editor SVG icon rasterization and has been removed from `Framework`.
**Migration**: Editor UI icons use Sandbox `UiIconCache` (`EditorCore`) + `UiIconBuilder` (`SandboxModule`).

### Requirement: Content-addressed caching
**Reason**: Framework `DerivedDataCache` is replaced by SHA-256 `CookCache` for asset cooking and Sandbox `UiIconCache` for editor icons.
**Migration**: Use `CookCache` for incremental cook reuse and `UiIconCache` for editor UI icons.

### Requirement: Failure is reported without caching
**Reason**: Framework `DerivedDataCache` is removed; failure-without-caching semantics now live in `CookCache` and `UiIconCache`.
**Migration**: `CookCache` records state only for verified successful cooks; `UiIconCache` writes cache files only after rasterization succeeds.

## MODIFIED Requirements

### Requirement: Single-pass all-mount scan
`AssetDataBase::RebuildCacheFromScan` SHALL scan all registered mounts using per-directory `assets.jsonl` manifests as the sole source identity authority (without `assets.db` or `markedName` registries) and SHALL prune stale/ghost entries whose source files were deleted externally.

#### Scenario: Externally deleted source is pruned on rescan
- **WHEN** a previously indexed source file is deleted on disk and `RebuildCacheFromScan` runs
- **THEN** the ghost entry is pruned from in-memory lookup maps (`idMap`, `pathMap`, and generated-asset caches)

### Requirement: Loading is always from cooked products
Runtime asset loading SHALL always read cooked product files from mounted `AssetProductBundle` instances rather than authoring source files or `assets.jsonl` manifests.

#### Scenario: Runtime loads strictly from mounted product bundles
- **WHEN** `AssetManager::LoadAsset` runs with `AssetLoadPolicy::ProductsOnly`
- **THEN** only mounted product bundles are consulted and missing products fail without accessing source directories

### Requirement: On-demand cook when a product is missing
When `AssetLoadPolicy::AllowCook` is requested and a product is missing from mounted bundles, `AssetManager` SHALL check `ISourceCatalog` (backed by `AssetDataBase` manifests) and trigger an on-demand cook through `ICookRunner` after releasing any per-UUID load slot lock.

#### Scenario: On-demand cook does not hold per-UUID load slot lock
- **WHEN** `LoadAsset(uuid, AssetLoadPolicy::AllowCook)` misses in product bundles and invokes `LoadAssetOnDemand`
- **THEN** the per-UUID slot mutex is unlocked and released before on-demand cook submission so synchronous cook callbacks cannot deadlock

### Requirement: Cook completion is reported as an event
In-process cook completion SHALL raise the framework build completion event carrying `AssetBuildResult` (`SUCCESS`, `FAILED`, or `SKIPPED`).

#### Scenario: Skipped and succeeded cooks notify listeners consistently
- **WHEN** a cook completes with `SUCCESS`, `SKIPPED`, or `FAILED`
- **THEN** registered build listeners receive the completion result with its final `retCode` and error message

### Requirement: Concurrency safety for load and cook
`AssetManager` SHALL coalesce concurrent header loads per UUID using non-blocking per-UUID `InFlightLoad` slots (released via RAII before dependency recursion or on-demand cook, without recursive orchestration locks), allowing distinct UUIDs to perform `ioPool` reads in parallel. `AssetManager` SHALL detect dependency cycles across both direct loads and on-demand deserialization via `inFlightDepEdges` under `slotMutex`, SHALL assign `AssetBase::dependencies` under `slotMutex` to prevent races with `BuildDependencyGraph`, and SHALL publish product mutations through `ProductChangeFeed` (`ConsumeProductChanges` reading `productChangeSerial` under `slotMutex`).

#### Scenario: Concurrent loads of independent UUIDs execute I/O in parallel
- **WHEN** multiple threads call `LoadAsset` or `LoadAssetAsync` for distinct UUIDs
- **THEN** their header reads execute concurrently without blocking on a single global recursive lock

#### Scenario: Cyclic product dependencies fail cleanly without deadlocking
- **WHEN** product A depends on product B and product B depends on product A
- **THEN** `AssetManager` detects the cycle via `inFlightDepEdges`, completes the load as `FAILED`, and unblocks all waiters

### Requirement: Migration preserves existing references
`AssetDataBase::MigrateLegacyIdentity` SHALL deterministically seed legacy `(bundle, path)` UUIDs into per-directory `assets.jsonl` manifests without reading or writing `assets.db`, preserving any existing manifest UUIDs idempotently.

#### Scenario: Repeated migration is idempotent
- **WHEN** `MigrateLegacyIdentity` runs twice on a workspace
- **THEN** the second run leaves existing `assets.jsonl` UUIDs unchanged

### Requirement: Source identity resolution
`AssetDataBase` SHALL resolve source UUIDs, logical paths, mounts, and generated-child owners strictly from in-memory COW snapshots backed by per-directory `assets.jsonl` manifests.

#### Scenario: Generated child resolves to its owning source
- **WHEN** a caller queries `GetOwner(childUuid, owner)` for a generated sub-asset
- **THEN** `AssetDataBase` returns the owning source UUID from the manifest catalog

### Requirement: Runtime lookup is independent of assets.db
Runtime path-to-UUID lookup in mounted product bundles SHALL read the binary `SPDI v1` `product.idx` file (32B header + FNV-1a64 sorted entry table + string table + body checksum) with lock-free `O(log N)` binary search on the validated buffer. `ProductIndex::Upsert` SHALL prune any stale path previously mapped to the same UUID. `ProductIndexCache::Get` SHALL NOT cache an empty snapshot when an existing `product.idx` fails to read or parse, and writers (`PublishProducts`, `CookCache`) SHALL fail explicitly rather than overwriting an existing unreadable/corrupt `product.idx`.

#### Scenario: Binary product.idx resolves paths without JSON parsing
- **WHEN** `AssetManager::ResolveProductPath` or `LoadAssetFromPath` queries a mounted bundle containing `product.idx`
- **THEN** it performs `O(log N)` binary search directly on the `SPDI v1` buffer without JSON parsing

#### Scenario: Corrupt existing product.idx is not silently wiped on publish
- **WHEN** an existing `product.idx` on disk is corrupt and a new product is published
- **THEN** publication reports `CommittedNeedsRepair` instead of overwriting the index with only the new entry

### Requirement: Asset dependency provider
`AssetDependencyGraph` SHALL synchronize reverse-edge construction (`EnsureReverse`), deduplicate edges while rejecting self-loops, and expose `TopologicalWaves(waves, cycleNodes)` using Kahn's algorithm to produce parallel cook waves and report any cycle nodes.

#### Scenario: Independent sources are grouped into parallel topological waves
- **WHEN** `TopologicalWaves` runs on a DAG with independent sources and downstream dependents
- **THEN** independent sources appear in the same wave before any dependent wave, and cyclic graphs return `false` with `cycleNodes` populated

### Requirement: Dependency data provenance
Runtime dependency traversal SHALL read dependency UUID lists from `SPRD v2` product headers and resolve paths through binary `product.idx` without touching authoring sources.

#### Scenario: Runtime resolves transitive dependencies solely from cooked products
- **WHEN** a cooked product header lists dependency UUIDs
- **THEN** `AssetManager` loads all transitive dependencies from mounted bundles and `product.idx`

### Requirement: Move and rename preserve identity
`AssetDataBase::MoveAsset` SHALL preserve the source UUID, update both logical `path` and `ext` via COW `AssetSourceInfo` replacement, and prune any stale path entry from writable bundle `product.idx` files via `AssetManager::RemoveProductPathFromWritableBundles`.

#### Scenario: Moving a source updates extension and prunes stale product index path
- **WHEN** a source is moved or renamed via `MoveAsset`
- **THEN** its UUID is preserved, `ext` reflects the new filename, concurrent readers holding previous `AssetSourcePtr` snapshots see immutable state, and the old path is removed from writable `product.idx`

### Requirement: Delete removes identity
`AssetDataBase::DeleteAsset` SHALL remove the source and its generated records from the manifest catalog and invoke `AssetManager::RemoveProductsFromWritableBundles` to delete writable `<uuid>.bin` products, prune `product.idx`, and notify `ProductChangeFeed`.

#### Scenario: Deleting a source cleans writable bundle products
- **WHEN** `DeleteAsset` removes a source with cooked products in a writable bundle
- **THEN** the source manifest entry, writable `<uuid>.bin` files, and `product.idx` entries are removed

### Requirement: Duplicate assigns a new identity
`AssetDataBase::DuplicateAsset` SHALL acquire the source directory lock before reading source bytes and cook configuration, then assign a fresh UUID in the destination directory manifest.

#### Scenario: Concurrent edit during duplication sees consistent source bytes
- **WHEN** `DuplicateAsset` duplicates an asset in a writable mount
- **THEN** the source directory is locked while reading source content and cook settings

### Requirement: Flat products have a checked versioned identity envelope
Cooked products SHALL use the `SPRD v2` binary envelope (`ProductCodec`): a 64-byte fixed little-endian prefix (`magic`, `version=2`, `flags`, `codecId`, `uuid`, `headerSize`, `headerChecksum`, `bulkSize`, `bulkChecksum`), an optionally LZ4-compressed header section (strictly bounded by `MAX_HEADER_BYTES`), and a raw bulk section. Runtime header loading (`ProductCodec::ReadPrefixAndHeader`) SHALL validate and read only the 64B prefix + header section via `IFile::ReadRange` without scanning or copying the bulk section.

#### Scenario: Header inspection skips multi-megabyte bulk payload
- **WHEN** `ProductCodec::ReadPrefixAndHeader` opens a `SPRD v2` product with a large bulk payload
- **THEN** only the prefix and header section are read and checksum-verified while `bulkOffset` and `bulkSize` are recorded for lazy reads

### Requirement: Checked product saves report the actual publication result
`AssetManager::PublishProducts` SHALL encode and stage product files outside bundle locks, verify staged writes via `WriteFileExclusive` and `GetSize()`, atomically replace final `<uuid>.bin` files under the bundle lock, update `product.idx`, and return structured `ProductStatus` with recovery diagnostics on failure.

#### Scenario: Staging occurs before acquiring bundle lock
- **WHEN** `PublishProducts` writes a product batch to a writable bundle
- **THEN** encoding and staging run without holding the bundle lock and partial failures report explicit commit state and cleanup diagnostics

### Requirement: Loaded asset instances retain active data
Loaded `AssetBase` instances SHALL bind product bulk ranges lazily via `BindProductBulk`, supporting `ReadBulk`, `ReadBulkAsync` (on `ioPool`), and `ReleaseBulk`. Before replacing or deleting a product `.bin`, `AssetManager` SHALL pin active bulk handles (`PinBulkForReload`) so in-flight readers complete safely, and SHALL broadcast `OnAssetReload` and append to `ProductChangeFeed`.

#### Scenario: Lazy bulk reads work across concurrent product hot-reload
- **WHEN** an active asset reads bulk bytes via `ReadBulkAsync` while a new product version is published
- **THEN** the pinned file handle serves the in-flight read cleanly and `ProductChangeFeed` records the updated UUID

### Requirement: Versioned cook publication
`AssetManager::PublishProducts` SHALL honor versioned `AssetPublicationGuard` metadata when committing in-process or batch cooks, rejecting stale publications that conflict with newer snapshots without referencing removed external worker protocols.

#### Scenario: Stale cook publication does not overwrite a newer product
- **WHEN** an older publication token attempts to commit after a newer revision has been recorded
- **THEN** `PublishProducts` rejects or skips stale index updates without regressing the bundle

### Requirement: Separate asset memory and file-lock phases
`AssetDataBase` SHALL return mount lists and filesystems (`GetMounts`, `GetEngineFs`, `GetWorkSpaceFs`) by value under `assetMutex`, clear `manifests` on filesystem swap, and mutate source metadata exclusively via copy-on-write `AssetSourceInfo` replacement so readers never observe torn state or hold locks across disk I/O.

#### Scenario: Filesystem swap clears cached manifests safely
- **WHEN** `SetWorkSpaceFs` or `SetEngineFs` replaces a mounted filesystem
- **THEN** cached directory manifests are cleared and prior callers holding by-value filesystem handles remain safe

## ADDED Requirements

### Requirement: Bounded Binary Asset Deserialization & Exclusive Enum Validation
Binary asset decoders (`TerrainAssetData`, `VegetationAssetData`, `MaterialAssetData`, `MaterialInstanceAssetData`, `LodGroupAssetData`, `NaviMeshData`, `SkinAssetData`, and `PhysicsAssetCodec`) SHALL validate format versions, exclusive `END` enum upper bounds (and legal bitmasks such as `cullMode`) on raw integer values before casting, and declared element/byte counts against both explicit upper limits and remaining stream bytes before allocating memory. On failure, decoders SHALL invalidate the input archive (or return an error status) without clobbering pre-existing valid output data.

#### Scenario: Truncated, oversized, or out-of-range enum payload fails safely without clobbering
- **WHEN** a binary asset stream declares an oversized count, truncated payload, invalid bitmask, or enum value `>= END`
- **THEN** deserialization fails without allocating the oversized container, marks the archive invalid, and leaves any prior valid target object unmodified

### Requirement: Headless AssetTool Terrain Metadata Availability
`configs/modules_asset_tool.json` SHALL include `TerrainRender` (gated by `SKY_BUILD_TERRAIN`) as a dependency of `SkyTerrain.Builder`, and `plugins/terrain/plugin.json` SHALL declare `AssetTool` and `SandboxEditor` as consumers of `TerrainRender` so `.terrain` assets cook cleanly in headless `AssetTool`. `TerrainBuilderModule` SHALL register `TerrainBuilder` once in `RegisterMeta()` in compliance with `modules/spec.md`.

#### Scenario: AssetTool cooks a terrain source asset end-to-end
- **WHEN** `AssetTool --cook-all` runs on a project containing a `.terrain` source asset with `SKY_BUILD_TERRAIN=ON`
- **THEN** `TerrainRender` registers the `Terrain` asset handler before `SkyTerrain.Builder` runs and the `.terrain` product is written and indexed in `product.idx`
