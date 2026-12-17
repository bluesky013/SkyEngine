# assets Specification

## Purpose

Define source identity, mutation, provenance, product loading, content data and derived-data caching.
## Requirements
### Requirement: Ordered mount list

The asset database SHALL expose its source mounts as an ordered list, each carrying a stable id, a
display name, and a writability flag, in the same order used to resolve logical paths (earlier mounts
shadow later ones).

#### Scenario: Mounts exposed in order
- **WHEN** the database's mounts are queried
- **THEN** it SHALL return the mounts in resolution order with id, display name, and writable flag

#### Scenario: Single source of order
- **WHEN** a mount is added or removed
- **THEN** both path resolution and the exposed mount list SHALL reflect the same order

### Requirement: Per-source owning mount

The asset database SHALL record each source's owning mount id at registration and SHALL expose it, so
consumers do not re-derive provenance by probing filesystems.

#### Scenario: Owning mount reported
- **WHEN** a source is registered from a given mount
- **THEN** its owning mount id SHALL be reported and SHALL match the mount that contains the file

#### Scenario: No filesystem probing by consumers
- **WHEN** a consumer needs a source's provenance
- **THEN** it SHALL obtain it from the recorded owning mount, not by testing each filesystem

### Requirement: Single-pass all-mount scan
`AssetDataBase::RebuildCacheFromScan` SHALL scan all registered mounts using per-directory `assets.jsonl` manifests as the sole source identity authority (without `assets.db` or `markedName` registries) and SHALL prune stale/ghost entries whose source files were deleted externally.

#### Scenario: Externally deleted source is pruned on rescan
- **WHEN** a previously indexed source file is deleted on disk and `RebuildCacheFromScan` runs
- **THEN** the ghost entry is pruned from in-memory lookup maps (`idMap`, `pathMap`, and generated-asset caches)

### Requirement: Read-only identity without writes

Sources discovered in a read-only mount SHALL receive stable identity derived from their logical path
and SHALL NOT cause any manifest write; writable mounts SHALL read and write their directory manifests
as before.

#### Scenario: Read-only not written
- **WHEN** a source is registered from a read-only mount
- **THEN** no manifest file SHALL be created or modified and its identity SHALL be stable across scans

#### Scenario: Writable keeps manifest identity
- **WHEN** a source is registered in the writable mount
- **THEN** its identity SHALL come from (and be persisted to) the directory `assets.jsonl`

### Requirement: Loading is always from cooked products
Runtime asset loading SHALL always read cooked product files from mounted `AssetProductBundle` instances rather than authoring source files or `assets.jsonl` manifests.

#### Scenario: Runtime loads strictly from mounted product bundles
- **WHEN** `AssetManager::LoadAsset` runs with `AssetLoadPolicy::ProductsOnly`
- **THEN** only mounted product bundles are consulted and missing products fail without accessing source directories

### Requirement: Product payloads reference assets by UUID only

A product payload that references another asset SHALL store a UUID and MUST NOT store a source-relative path, so the loader never consults the source catalog for data.

#### Scenario: Material payload uses UUID references

- **WHEN** a material product references a texture
- **THEN** the payload SHALL contain the texture's UUID, and loading SHALL NOT resolve a source path

### Requirement: Path resolution has an editor-only source fallback

For AllowCook path loads with an editor source catalog, the loader SHALL resolve the selected source identity first and consult product indexes only on a source miss. ProductsOnly and runtime loads SHALL consult product indexes only. Missing paths and product paths resolving to different UUIDs across indexes SHALL report missing. Adding an uncooked source SHALL NOT itself rewrite a published product index.

#### Scenario: Built asset resolves via the product index
- **WHEN** a ProductsOnly path load matches one unambiguous product identity
- **THEN** the loader SHALL resolve that identity without consulting the source catalog

#### Scenario: Uncooked source resolves via the editor fallback
- **WHEN** an AllowCook path load matches an uncooked Project source overlaying an Engine product
- **THEN** the loader SHALL select the Project UUID and proceed to on-demand cook

#### Scenario: Runtime path miss reports missing
- **WHEN** a runtime path load misses the product index
- **THEN** the load SHALL fail without consulting source catalogs

#### Scenario: Product path is ambiguous
- **WHEN** product lookup is required and the path matches different UUIDs across product indexes
- **THEN** the load SHALL report missing rather than selecting an arbitrary product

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

### Requirement: Generated child requests have individual terminal results

Framework SHALL route a generated child cook request to its source owner and coalesce concurrent requests by owner and target. Every child waiter SHALL complete according to the presence and validity of its own requested member. Failed cooks and removed children SHALL produce explicit failure rather than indefinite Loading or inherited owner success.

#### Scenario: Concurrent children of one source
- **WHEN** two generated children require the same owner cook and target
- **THEN** one cook serves both requests and each child receives its own terminal result

#### Scenario: Child omitted by a successful cook
- **WHEN** the owner succeeds but the requested child no longer exists
- **THEN** that child completes with failure

### Requirement: Per-directory source manifest

The system SHALL persist source-asset identity in a per-directory manifest named `assets.jsonl` in every directory that contains registered source assets.

The manifest SHALL be UTF-8 with LF line endings and use **JSON Lines**: one JSON object per line, `{"file":"<filename>","id":"<uuid>"}`, optionally carrying a `"cook"` block (the asset cook config; its semantics are defined by the `asset-cook-config` capability). Lines MUST be sorted by `file` so output is deterministic and multi-branch merges stay line-based. The manifest SHALL be committed to version control in each writable source mount.

#### Scenario: Manifest created on first registration

- **WHEN** a source asset in a directory with no manifest is registered
- **THEN** the system SHALL create `assets.jsonl` in that directory containing a line with the new asset's filename and UUID

#### Scenario: Deterministic sorted output

- **WHEN** a directory manifest is written after adding or moving entries
- **THEN** its entries SHALL be ordered by filename and the file SHALL end with a newline

### Requirement: Stable one-time UUID assignment

Registering a source asset SHALL resolve its UUID from the directory manifest if an entry exists, otherwise SHALL generate a new UUID and persist it. After migration, the UUID of a source asset MUST NOT be recomputed from its path.

#### Scenario: Repeated registration is stable

- **WHEN** the same source path is registered more than once
- **THEN** the system SHALL return the same UUID each time

#### Scenario: Manifest entry is authoritative

- **WHEN** an asset already has a manifest entry and is registered again without a manifest change
- **THEN** the system SHALL return the manifest UUID and MUST NOT derive a new UUID from the path

### Requirement: Migration preserves existing references
`AssetDataBase::MigrateLegacyIdentity` SHALL deterministically seed legacy `(bundle, path)` UUIDs into per-directory `assets.jsonl` manifests without reading or writing `assets.db`, preserving any existing manifest UUIDs idempotently.

#### Scenario: Repeated migration is idempotent
- **WHEN** `MigrateLegacyIdentity` runs twice on a workspace
- **THEN** the second run leaves existing `assets.jsonl` UUIDs unchanged

### Requirement: Generated sources obtain identity through the resolver

Source documents whose identity was previously computed from their path (world documents) SHALL be registered as source assets and obtain their UUID through the same resolver, and migration SHALL cover them.

#### Scenario: World keeps its identity

- **WHEN** a world document resolves its identity after migration
- **THEN** its persist ID SHALL come from the resolver and match the pre-migration path-derived value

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

### Requirement: Mount-based logical namespace

Source roots SHALL be ordered mounts in the engine `MultiFileSystem` (workspace writable first, engine read-only next, with custom/pak/DLC adding more). Assets SHALL be keyed by a single logical path with no bundle field, and precedence SHALL be the mount order.

#### Scenario: Override by mount order

- **WHEN** the same logical path exists in two mounts
- **THEN** the earlier mount SHALL win

#### Scenario: Manifest from the owning mount

- **WHEN** a logical path is resolved
- **THEN** its UUID SHALL come from the `assets.jsonl` of the mount that owns the file

### Requirement: Single asset type identifier

The asset type SHALL be identified by one `AssetTypeId` shared by the type/handler registry and the product header. A source asset MUST NOT persist a separate type/category field.

#### Scenario: Source type is derived

- **WHEN** the system needs the type of a source asset
- **THEN** it SHALL derive it from the asset's extension through the builder registry, and SHALL NOT read a stored category field

#### Scenario: Product type comes from the header

- **WHEN** a product is loaded
- **THEN** the handler SHALL be selected by the `AssetTypeId` recorded in the product header

#### Scenario: No persisted category

- **WHEN** a manifest or dev-cache entry is written for a source asset
- **THEN** it SHALL contain no type/category field

### Requirement: Type identifier consistency

The `AssetTypeId` SHALL be the same identifier string across `AssetTraits<T>::ASSET_TYPE`, the builder registry's `QueryType(ext)`, the `AssetManager` handler-registry key, the product header `type`, and the editor property metadata (`SET_ASSET_TYPE`).

#### Scenario: Builder type resolves to a handler

- **WHEN** a builder reports a type for an extension
- **THEN** that type SHALL resolve to a registered handler and SHALL equal the type written into the product header

#### Scenario: Unknown builder type is rejected

- **WHEN** a builder reports a type for which no handler is registered
- **THEN** the registration or build SHALL be rejected rather than producing a product with an unloadable type

#### Scenario: Property type matches the asset type

- **WHEN** a property declares an asset type
- **THEN** that declared type SHALL equal the `AssetTypeId` of the assets it accepts, so type-based selection and validation agree with the handler and header type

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

### Requirement: Dependency impact reporting

The provider SHALL allow tooling to query an asset's dependents before a destructive operation.

#### Scenario: Removing a referenced asset reports dependents

- **WHEN** an asset that other assets depend on is about to be deleted
- **THEN** the provider SHALL report its dependents so the operation can warn or be blocked

### Requirement: Generated catalog records preserve child identity and ownership

The existing source manifest and catalog SHALL record generated children by stable source-local key, UUID and type, together with their source owner and optional default-binding metadata. Recook and source moves SHALL preserve matching child identities; copying a source SHALL allocate independent child identities. Removed children SHALL no longer resolve as current catalog entries. Ambiguous or conflicting identity assignments SHALL fail explicitly.

#### Scenario: Move and copy a generated source
- **WHEN** a source with generated children is moved and subsequently copied
- **THEN** the move preserves its child UUIDs and the copy owns distinct child UUIDs

#### Scenario: Child dependency routes through its owner
- **WHEN** a builder registers a dependency on a generated child
- **THEN** the dependency retains the child UUID while recook routing resolves the actual owner source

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

### Requirement: Content 模块与 adaptor / builder 分层

Content SHALL retain its existing adaptor, offline builder and runtime targets. Content.Adaptor SHALL provide Clip schema/conversion and the Clip source implementation using Animation and Framework interfaces. Content.Metadata SHALL own ContentReflection and persistent Clip handlers once per process definition. Content.Builder.Module SHALL depend on metadata and register Clip builders through RegisterMeta; it SHALL NOT depend on the runtime service. Content.Module SHALL depend on metadata and publish/revoke IAnimationClipSource in Init/Shutdown without registering reflection again. Graph schema/handlers SHALL belong to Animation.GraphAssets and Graph builders SHALL belong to Animation.Builder under engine/animation. Animation core SHALL remain independent of rendering and Framework implementation.

#### Scenario: Offline cook without runtime service
- **WHEN** Content.Metadata and Content.Builder.Module load without Content.Module
- **THEN** Clip schema, handler and builder are available without starting a runtime Clip provider

#### Scenario: Runtime session restart
- **WHEN** Content.Module shuts down and initializes again
- **THEN** its service is revoked and republished while the same metadata definition remains registered

### Requirement: 动画资产（AnimationClip / Animation graph）

Content Adaptor SHALL 保留 AnimationClipAssetData、AssetTraits<AnimationClip>、Clip handler、反射和 CreateAnimationClipFromAsset。Clip 产品 SHALL 保存版本、name/frameRate、权威 sourceFrameCount、Skeleton UUID、通道 header/bulk，并校验格式与通道。ContentReflection SHALL 只注册其拥有的 Clip 资产，不再注册空 AnimationAssetData 或 AnimationGraph handler。Graph 的 schema/handler/反射 SHALL 唯一归 engine/animation 的 Animation.GraphAssets；原资产类型字符串 AnimationGraph 与源 UUID SHALL 保持。

#### Scenario: 动画资产往返
- **WHEN** 一个有效新版本 Clip 产品完成 Save/Load
- **THEN** name/frameRate/sourceFrameCount/Skeleton UUID 与通道数据 SHALL 保持一致，压缩 SHALL 不改变源时长

#### Scenario: 版本不匹配
- **WHEN** 加载不支持的 Clip 产品版本
- **THEN** loader SHALL 返回格式/recook 诊断，SHALL NOT 按新布局读取旧 payload

#### Scenario: Graph owner 唯一
- **WHEN** Content.Module 与 Animation.World 加载
- **THEN** Content SHALL 仅提供 Clip handler，AnimationGraph SHALL 由 Animation.GraphAssets 唯一注册

### Requirement: Animation builder（.clip / .graph）

Content 的 AnimationBuilder SHALL 仅声明 .clip，QueryType SHALL 返回 AnimationClip 资产类型。Request SHALL 读取支持的 Clip 源版本，验证压缩前长度/原始通道、压缩后保持 sourceFrameCount，并登记 Skeleton 产品 UUID 与其真实 owner source 依赖。产品发布 SHALL 使用显式结果，失败 SHALL 不被 FinishProduct 报告为成功。Content.Builder.Module SHALL 注册 Clip builder；.graph SHALL 唯一由 Animation.Builder 提供。Content.Module SHALL 不注册任何 builder。

#### Scenario: .clip 产出 AnimationClip
- **WHEN** 构建有效 .clip 源
- **THEN** SHALL 输出保持原始长度的压缩 Clip 并登记 Skeleton 依赖，包括 generated Skeleton 的 owner source

#### Scenario: 注册 builder
- **WHEN** Content.Builder.Module 初始化但 Animation.Builder 未加载
- **THEN** .clip SHALL 可构建，Content SHALL 不提供 .graph 的占位成功路径

#### Scenario: Graph builder 接管
- **WHEN** Animation.Builder 随工具模块加载
- **THEN** .graph SHALL 由其唯一处理，卸载或缺失时 SHALL 明确不可用而非退回旧空 Graph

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

### Requirement: Host World cooking consumes existing component metadata owners

When the Jolt builder is enabled, AssetTool SHALL load the existing `JoltPhysicsModule` through ModuleManager before cooking World documents containing PhysicsBody or Physics subsystem configuration. That module SHALL remain the unique metadata registration owner. The integration SHALL NOT introduce duplicate reflection, a new metadata target or module-loading protocol, or a builder target dependency on runtime/adaptor implementation. Physics schema and config validation SHALL apply to each target platform cooked by the host tool.

#### Scenario: Physics World cooked for mobile targets
- **WHEN** the host tool cooks a complete authored PhysicsBody and Physics subsystem config for iOS or Android
- **THEN** the existing metadata owner supplies their schemas and the tool publishes a checked flat binary World product

#### Scenario: Invalid physics World rejected
- **WHEN** a PhysicsBody omits a required persisted field or its Physics config requests an unsupported deterministic backend
- **THEN** cooking fails explicitly and publishes no World product

### Requirement: Index readers retain immutable published state
Manifest and product-index readers SHALL retain immutable snapshots for the lifetime of borrowed entry views. Authoritative reload SHALL NOT publish candidates. Failed persistence SHALL NOT publish candidate state. Cache initialization, refresh and writes SHALL serialize publication or reject stale publication generations.

#### Scenario: A reader outlives cache replacement
- **WHEN** a writer saves, invalidates or clears the cache while a reader retains a snapshot
- **THEN** the reader SHALL retain unchanged valid entries and subsequent readers SHALL observe the newly published or reloaded state

### Requirement: Damaged source directories remain read only
Partial parsing SHALL retain only independently valid entries and report physical line diagnostics. Duplicate key or identity participants SHALL be isolated. Damaged directories SHALL NOT be seeded, migrated or rewritten by scanning. Legitimate manifest identities SHALL supersede stale development-cache identities.

#### Scenario: Valid and malformed lines share a directory
- **WHEN** a directory manifest contains valid entries and malformed or conflicting lines
- **THEN** scanning SHALL report the blocked directory, retain independently valid identities and leave persisted bytes unchanged

### Requirement: Mutation completion distinguishes durable commit from repair
Source operations SHALL distinguish no commit, durable commit and durable commit needing derived-state repair. Failed compensation SHALL identify residual paths and stages. Generated catalog repair SHALL replay authoritative source metadata; product repair SHALL validate or rebuild products before indexing them.

#### Scenario: Derived publication fails after source commit
- **WHEN** source metadata commits but generated catalog publication fails
- **THEN** the operation SHALL report committed state requiring repair and SHALL NOT claim a rollback or silently delete the committed source

#### Scenario: Delete commits but staged-byte cleanup fails
- **WHEN** the source identity removal commits and deleting the staged source file fails
- **THEN** the source remains unpublished and the result reports CommittedNeedsRepair with the staged path
- **AND** it does not restore the deleted identity merely to hide a cleanup failure

#### Scenario: Move compensation fails
- **WHEN** a move cannot complete and restoring its files or manifests fails
- **THEN** the result reports RollbackFailed with affected paths and stages
- **AND** the in-memory catalog does not continue advertising the old source location

### Requirement: Cook submission captures owned source fields

Cook submission SHALL capture source fields and their owning filesystem under memory protection before performing input I/O or queue submission. Captured field values SHALL survive subsequent source moves, metadata changes and removal. Registration SHALL release its asset-memory lock before opening the cook input and submitting the request. This field snapshot does not replace the separate input-version and publication validation protocol.

#### Scenario: Source changes after capture
- **WHEN** a registered source is moved, renamed or removed after its fields are captured
- **THEN** the retained snapshot SHALL preserve its original path, name, dependencies and owning filesystem

#### Scenario: Registration schedules a cook
- **WHEN** registration opens its cook input
- **THEN** a concurrent memory-only source reader SHALL not wait for that input I/O to finish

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

### Requirement: Edit-time OpenUSD authoring is strictly isolated from runtime binary world loading

Edit-time scene authoring SHALL be decoupled from the OpenUSD SDK and SHALL use SkyEngine's native OpenUSD-inspired layered `.world` JSON format (`skySceneVersion: 1`) under project `assets/`, while runtime worlds SHALL load only cooked binary `WorldAssetData` products through `AssetManager` in `ProductsOnly` mode. Neither core editing (`Content.Assets.Static`, `Content.Builder`, `Content.Editor`, `SandboxModule`) nor game runtime manifests (`modules_game.json`), product audit hosts (`modules_asset_audit.json`), or runtime product payloads SHALL require linking or loading `SkyUsd.*` modules or the OpenUSD SDK.

#### Scenario: Native layered scene edits and cooks to zero-USD runtime binary World even with SKY_BUILD_USD=OFF
- **WHEN** a project is authored and cooked into a binary `World` product with `SKY_BUILD_USD=OFF` (including on Linux) and the source catalog is detached
- **THEN** authoring and offline cooking SHALL succeed without OpenUSD SDK binaries or `SkyUsd.*` modules
- **AND** runtime `ProductsOnly` loading SHALL instantiate the composed `World` by UUID from the binary product

### Requirement: Assembly Root and Base Sublayer layout enables conflict-free multi-user and multi-agent collaboration

Newly created layered `.world` scenes SHALL default to an Assembly Root (`<scene>.world`, `role: "assembly"`) containing only stage metadata and `subLayers` (starting with `layers/<stem>/base.layer.world`), with the active edit target defaulting to the strongest non-muted sublayer rather than the root layer so stronger collaborator or AI agent sublayers override weaker layers via LIVRPS without root shadowing. Sublayers SHALL carry `"role": "sublayer"` or reside under a `layers/` / `*.layer.world` convention, and layer stacks SHALL support sublayer reordering, muting, and removal.

#### Scenario: Collaborator and agent sublayers override base opinions cleanly
- **WHEN** a user authors base scene content in `layers/<stem>/base.layer.world` and an external user or AI agent writes sparse overrides in a stronger sublayer
- **THEN** `SceneStage` composition SHALL resolve the stronger sublayer's opinions without mutating the base layer
- **AND** clearing an opinion in the stronger sublayer SHALL remove the property spec, prune empty `over` ancestors, and reveal the base opinion

### Requirement: Stable cross-layer prim identity and non-mutating external USD loading

Canonical prim paths SHALL remain stable across display renames by authoring `displayName` without changing the prim path so collaborator and prefab `over` specs never break. Prims lacking an explicit local `uuid` (including imported scenes and descendants expanded from referenced Prefabs) SHALL receive deterministic SHA-256 derived UUIDs from their canonical composed prim path without mutating or dirtying files on open, ensuring multiple instances of the same Prefab never collide on UUID.

#### Scenario: Multiple instances of one Prefab yield collision-free deterministic UUIDs
- **WHEN** a scene references the same `*.prefab.world` under two sibling prim paths `/World/Lamp_A` and `/World/Lamp_B`
- **THEN** each instance root and every expanded descendant prim SHALL resolve to a distinct deterministic UUID across reloads
- **AND** opening the scene SHALL leave all layers clean (`IsDirty() == false`)

### Requirement: Readable reflected component and World subsystem schema without renderer coupling

Native layered scenes SHALL map all persistent reflected components (`components.<ComponentName>`) and World subsystem configs (`worldConfig.<SubSystemName>`) through one shared `SceneReflection` codec in `Content.Assets.Static` without linking renderer/Aurora libraries or OpenUSD. Reflected values SHALL round-trip symmetrically for scalars, range-checked narrow integers, whitelist-validated symbolic enum names, recursive nested structs (merging sparse field overrides across layers), readable relative asset paths (`{"$asset": "..."}`), and native JSON sequences (atomic layer replacement preventing stale-field leaks on shrink) within bounded nesting depth and element limits.

#### Scenario: Reflected components, nested structs, and sequences compose cleanly across layers
- **WHEN** a prim carries reflected components with nested structs, `Uuid`/enum/narrow-int arrays, or struct sequences overridden and shrunk in a stronger sublayer or on a Prefab instance
- **THEN** composing and compiling to `WorldAssetData` SHALL preserve every component and composed value without stale-field collision
- **AND** unsupported reflected field types (such as associative maps or raw pointers), out-of-range narrow integers, and unregistered enum tokens SHALL fail explicitly instead of being silently dropped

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

### Requirement: Native Prefab references compose under LIVRPS with per-instance sparse overrides

`SceneStage` SHALL support `*.prefab.world` (`role: "prefab"`) assets composed onto prims via ordered `references` (`{ "asset": "<relative-path>", "primPath": "<optional-target>" }`), including nested Prefabs up to a bounded depth with explicit fail-closed cycle detection. Opinions authored in the referencing scene's local layer stack (including sparse transform channels, component fields, component suppression `present: false`, and child deactivation `active: false`) SHALL override referenced Prefab opinions without mutating the Prefab file, and clearing an opinion SHALL reveal the Prefab baseline.

#### Scenario: Prefab instance overrides a nested child field and reverts via ClearOpinion
- **WHEN** `/World/Lamp_01` references `prefabs/street_lamp.prefab.world` (defining `/Lamp/Bulb`) and the scene's active layer authors a sparse override on `/World/Lamp_01/Bulb`
- **THEN** `SceneStage` composition and compiled `WorldAssetData` SHALL reflect the overridden value on `/World/Lamp_01/Bulb` while leaving `prefabs/street_lamp.prefab.world` and sibling instances unchanged
- **AND** clearing that opinion in the active layer SHALL restore the Prefab's original value

### Requirement: Pluggable SceneInterchangeRegistry and standard export-only OpenUSD plugin

`Content.Assets.Static` SHALL expose a cross-DLL `SceneInterchangeRegistry` (`Singleton<SceneInterchangeRegistry>`) for pluggable scene exporters without engine-to-plugin dependencies. When `SKY_BUILD_USD=ON`, `SkyUsd.Exporter` SHALL register an export-only OpenUSD exporter capable of writing any native `SceneStage` directly to standard `.usda`/`.usd` in both **Layered** mode (preserving Assembly Root, Sublayers, References/Prefabs, and sparse `over` specs) and **Flattened** mode, mapping `TransformComponent` (`UsdGeomXformable`), `CameraComponent` (`UsdGeomCamera`), `DirectLightComponent` (`UsdLuxDistantLight`), `PointLightComponent` (`UsdLuxSphereLight`), `SpotLightComponent` (`UsdLuxSphereLight` + `UsdLuxShapingAPI`), `StaticMeshComponent` (`UsdGeomMesh` + `UsdGeomSubset` + `UsdShadeMaterialBindingAPI`), `SkeletalMeshComponent` (`UsdSkelRoot` + `UsdSkelBindingAPI`), and `Aurora` materials (`UsdShadeMaterial` + `UsdPreviewSurface` + `UsdUVTexture`), with optional `sky:comp:*` / `sky:cfg:*` metadata when requested.

#### Scenario: Layered native scene with meshes, materials, lights, and Prefabs exports directly to DCC-readable OpenUSD
- **WHEN** a native layered `.world` scene referencing a `.prefab.world` and actors with `StaticMeshComponent`, `MaterialInstance`, `CameraComponent`, and `PointLightComponent` is exported via `SceneInterchangeRegistry` (`format="usd"`)
- **THEN** Layered export SHALL produce valid OpenUSD Assembly Root, sublayer, and referenced prefab `.usda` files containing standard `UsdGeomMesh`, `UsdShadeMaterial` (`UsdPreviewSurface`), `UsdGeomCamera`, and `UsdLuxSphereLight` prims without stray `/World` prims in asset layers
- **AND** Flattened export SHALL produce a single self-contained `.usda`/`.usd` file preserving the composed hierarchy and geometry/material bindings

