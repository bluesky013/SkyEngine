## MODIFIED Requirements

### Requirement: 统一 cache key 与 ShaderCache 接口

开发/cook 缓存 SHALL 用规范化源码依赖（per-shader 根源码、companion、静态闭包与编译期实测依赖）、entry/stage、变体与 schema/interface、TargetEnvironment、实际 ProducerIdentity 计算 CompileKey。ProducerIdentity SHALL 包含参与工具链与反射转换规则身份，生产调用 SHALL NOT 用零占位。`ShaderResources` SHALL 显式区分 `ShaderResourceMode`（`DEVELOPMENT` / `PRODUCTS`）、只读 `products` 根与可写本地开发缓存 `localCache`；同一请求输入 SHALL 稳定命中，不同平台、目标环境或生产者 SHALL 隔离失效。Shipping (`PRODUCTS`) SHALL 从发布 index 解析 artifact，不依赖源码或当前安装编译器重算 CompileKey。

#### Scenario: 统一且稳定的 key
- **WHEN** 规范化输入相同，仅构建机器绝对路径或工程目录不同
- **THEN** CompileKey 相同，跨工程或跨重启可稳定命中机器本地开发缓存

#### Scenario: 工具链或目标环境变化
- **WHEN** 目标平台、编译器、DXC/DXIL 版本、profile、平台下限、影响布局的选项或反射转换规则改变
- **THEN** CompileKey 与分桶标识改变，旧开发产物不能被当作新请求命中

#### Scenario: 模式与产品根目录解耦
- **WHEN** `DEVELOPMENT` 模式同时提供了只读 `products` 种子与可写 `localCache`
- **THEN** 解析器保持 `DEVELOPMENT` 语义（验证缓存命中、未命中回退源码编译），SHALL NOT 因 `products != nullptr` 隐式切换为禁止编译的 `PRODUCTS` 模式

### Requirement: 解析优先级 离线 > 源码 > 本地实时

Resolution SHALL explicitly distinguish `DEVELOPMENT` and `PRODUCTS`. `DEVELOPMENT` SHALL validate the current per-shader source/dependency closure and actual producer identity, check layered caches in priority order **L0 process RAM > L2 read-only offline (`products`, when attached) > L1 writable local DDC (`localCache`)**, and compile via L3 only on a valid miss. `PRODUCTS` SHALL resolve complete published selections strictly from its selected read-only `offline` product root (accelerated by L0 RAM cache scoped to that product root) without source, compiler, or local DDC access. Missing, corrupt, incompatible, or ambiguous products in `PRODUCTS` mode SHALL fail explicitly; neither mode SHALL accept a blob merely because its file exists.

#### Scenario: Development warm cache hit without recompilation
- **WHEN** source closure, producer, target environment and normalized selection match a validated offline seed or local DDC entry
- **THEN** development loads that artifact without invoking shader compilation or variant inspection

#### Scenario: Development with offline seed and local DDC
- **WHEN** `DEVELOPMENT` mounts both a valid read-only `products` seed and a writable `localCache`
- **THEN** unchanged shaders hit the offline seed without duplicating blobs into `localCache`, while modified shaders compile on miss and persist into `localCache`

#### Scenario: Products without compiler
- **WHEN** a relocated product distribution contains the requested complete selection and compatible runtime ABI for `CurrentShaderPlatform()`
- **THEN** resolution succeeds without sources, local DDC, or the producer toolchain

#### Scenario: Unpublished selection
- **WHEN** `PRODUCTS` receives a selection absent from its manifest/index
- **THEN** it reports missing product without fallback compilation or substituting defaults

### Requirement: 内容寻址缓存（单 index + blobs）

Published `PRODUCTS` distributions SHALL preserve the existing versioned read-only target layout (`distribution.json` + `<target>/index.bin` at `ShaderCacheIndex::kFormatVersion == 10` + `<target>/blobs/<artifactId>.bin`) containing complete logical schema, allowed selections, code identities, target environment, and producer metadata, with code plus reflection verified as one `ArtifactID`. Parsed `PRODUCTS` indices SHALL be cached once in memory with O(1) path lookup instead of re-reading and re-decoding `index.bin` from disk on every stage query. Development and incremental cross-platform cook caching SHALL use a decoupled content-addressed local DDC (`ShaderLocalCache`) bucketed by `<platform>-<target>` so mutable development writes do not contend on or mutate a monolithic `index.bin`. Packaging SHALL combine selected owners' records with conflict validation instead of first-match mounting that hides another index. Incompatible `PRODUCTS` formats SHALL fail and require recook.

#### Scenario: Multiple shader owners in published products
- **WHEN** two selected owners contribute distinct requests for the same target
- **THEN** the distributed `PRODUCTS` index retains both; conflicting request identities fail

#### Scenario: Artifact corruption
- **WHEN** code or reflection differs from the recorded `ArtifactID`
- **THEN** loading rejects the artifact before native creation (`PRODUCTS` fails closed; `DEVELOPMENT` local DDC self-heals by evicting the corrupt entry and recompiling)

#### Scenario: Cached product index avoids per-stage index re-reads
- **WHEN** a process resolves multiple shader stages against the same read-only `products` root
- **THEN** `index.bin` is decoded into an indexed in-memory snapshot once rather than re-read from disk on every stage lookup

### Requirement: 编译键与 entry 级产物

Compile identity SHALL include normalized per-shader source/dependency closure, entry/stage, code-affecting selection, schema/interface, target environment, and actual producer identity. Complete logical selection identity SHALL remain distinct from stage code and native executable identity. Compatible native-specialization selections MAY share code while retaining independent stage-specific values and executable selection: in `DEVELOPMENT` local DDC, reusing shared bytecode for a new native selection SHALL require zero Slang calls and zero blob rewrites; in Cook/product assembly, recording an additional allowed selection SHALL update index metadata without rewriting the existing immutable blob file. Artifact identity SHALL bind exact code length and target reflection; reflection output SHALL NOT become a circular compile input.

#### Scenario: Native selections share code without blob rewrite
- **WHEN** two complete selections differ only in a supported native specialization value and the first selection is already cached
- **THEN** the second selection reuses the existing blob via cached `variantBindings` without invoking Slang compilation or rewriting the existing `.bin` blob file

#### Scenario: Dependency changes
- **WHEN** an included export, macro-expanded include, Slang module import, companion `.slang.json`, target option, or compiler adapter changes
- **THEN** affected compile identities invalidate old development results while unaffected sibling shaders remain cache hits

### Requirement: 单写者 IO 与原子落盘

`PRODUCTS` index publication (Cook / `ShaderCacheWriter`) SHALL serialize index changes using OS-managed file locks (`IFileSystem::AcquireFileLock` rather than crash-leaking directory sentinels), maintain an in-memory incremental index, batch-coalesce queued publications per target so `index.bin` is encoded and atomically replaced once per batch rather than once per artifact, and skip rewriting immutable content-addressed blobs that already exist on disk. `DEVELOPMENT` local DDC (`ShaderLocalCache`) SHALL publish independent per-entry files atomically using unique temporary filenames (`WriteFileExclusive` where supported + `ReplaceFileAtomic`) with zero global index lock contention and zero disk writes on cache hits. An unsupported or failed rename SHALL return failure, remove any temporary file, and leave prior published files intact. Async jobs SHALL retain owned compiler and cache endpoints until completion; errors SHALL remain observable through commit/flush results.

#### Scenario: Concurrent Cook submissions batched cleanly
- **WHEN** several worker threads publish distinct cooked artifacts through `ShaderCacheWriter`
- **THEN** successful flush retains all committed records and coalesces `index.bin` publication without losing concurrent writes

#### Scenario: Cache hit performs zero writes
- **WHEN** a `DEVELOPMENT` request hits `ShaderLocalCache` or an already-published `PRODUCTS` entry
- **THEN** resolution returns the validated artifact without acquiring locks, rewriting blobs, or rewriting index files

#### Scenario: Crash does not permanently lock cache
- **WHEN** a process holding a Cook index lock or writing a local DDC entry terminates unexpectedly
- **THEN** the OS releases the file lock automatically and subsequent launches continue without stalling or manual `.shadercache.lock` cleanup

#### Scenario: Rename fails
- **WHEN** final atomic replacement fails
- **THEN** publication reports failure, deletes the temporary file, and leaves any prior published file readable

## ADDED Requirements

### Requirement: Decoupled content-addressed development DDC with cross-platform bucketing

`Aurora.Core.Static` SHALL provide `ShaderLocalCache`, a content-addressed local development and incremental-cook cache decoupled from `PRODUCTS` `index.bin`. On-disk storage SHALL be versioned and bucketed by `<localCache>/v1/<platform>-<target>/` (with independent `meta/`, `artifacts/`, and `blobs/` directories) so desktop multi-backend sessions (`windows-d3d12`, `windows-vulkan`, `macos-metal`, `linux-vulkan`), on-device mobile `DEVELOPMENT` debugging (`android-vulkan`, `ios-metal`, `harmonyos-vulkan` with bundled sources and Slang), and cross-platform cooks share one uniform contract without interference. Concurrent writes for distinct shaders or distinct compile-time variants of the same shader SHALL write independent atomic files without global index locking. `ShaderCookTool` SHALL support consulting and populating `ShaderLocalCache` during cross-platform cooking before emitting single-platform read-only `PRODUCTS` bundles for publish builds.

#### Scenario: Multi-backend and cross-platform buckets do not collide
- **WHEN** one developer or CI host compiles the same shader for `windows-d3d12`, `windows-vulkan`, and `android-vulkan` (`spirv_1_3`) against the same local cache root
- **THEN** each `(platform, target)` stores and resolves its own bucketed entries without invalidating or colliding with the other environments

#### Scenario: Mobile development build supports source plus Slang with on-device DDC
- **WHEN** a mobile `DEVELOPMENT` (`SKY_DEVELOP=1`) build on Android, iOS, or HarmonyOS ships `assets/shaders/` and `Aurora.ShaderCompiler`
- **THEN** `AuroraModule` resolves shaders in `DEVELOPMENT` mode with an on-device `ShaderLocalCache` rooted under `Platform::GetCachePath()/shaders` (optionally reading any bundled `products/shaders` seed first), so warm restarts reuse cached bytecode without recompiling while edited shaders recompile on device

#### Scenario: Publish builds omit sources and Slang on Desktop and Mobile
- **WHEN** a publish (`SKY_DEVELOP=0`) build runs on Desktop or Mobile without `assets/shaders/` or `Aurora.ShaderCompiler`
- **THEN** `AuroraModule` resolves strictly in `PRODUCTS` mode from packaged read-only `products/shaders/` without initializing a writable local DDC or requiring a compiler

#### Scenario: Concurrent variant writes do not clobber each other
- **WHEN** two threads or two processes simultaneously compile different compile-time variants of the same shader against the same `ShaderLocalCache`
- **THEN** both variants persist distinct `artifacts/` and `blobs/` files atomically and both remain readable afterward

#### Scenario: Cross-platform Cook reuses DDC and emits standalone PRODUCTS
- **WHEN** `ShaderCookTool` runs with a `ShaderLocalCache` for target platform `ANDROID_OS` (`SPIRV`) on a warm cache
- **THEN** unchanged shaders resolve from the `android-vulkan` DDC bucket without invoking Slang, and the emitted `products/shaders/` output passes strict `PRODUCTS` verification without needing the DDC

### Requirement: Process-wide layered shader cache service

`Aurora.Core.Static` SHALL provide a cross-DLL process-wide `ShaderCacheService` inheriting `sky::Singleton<ShaderCacheService>` that coordinates the L0 bounded LRU RAM artifact cache, cached immutable `PRODUCTS` indices with O(1) lookup, cached per-shader `variantBindings`, the host-configured default `ShaderLocalCache`, and cache hit/miss telemetry. `ShaderCacheService` SHALL remain independent of `Framework` and `Platform`. Until a host explicitly calls `ConfigureLocalCache(...)`, the default local cache SHALL remain null so isolated unit tests never read or write the user's machine-local cache implicitly.

#### Scenario: Shared cache across module DLLs
- **WHEN** `SandboxModule`, `Aurora.Render`, `Weather`, `Particle`, and `UI` resolve shaders in the same process
- **THEN** all modules share the same `ShaderCacheService` singleton instance, L0 RAM entries, and configured `ShaderLocalCache`

#### Scenario: Symmetric host lifecycle
- **WHEN** a host calls `ConfigureLocalCache` during initialization and `ShutdownLocalCache` during teardown
- **THEN** any pending maintenance or bounded GC finishes cleanly and the default cache handle is released before module unload

#### Scenario: Test isolation by default
- **WHEN** a test creates a `ShaderResolver` without calling `ConfigureLocalCache`
- **THEN** no files are read from or written to the user's machine-local cache directory

### Requirement: Zero-compiler-invocation development cache hits

In `DEVELOPMENT` mode, `ShaderResolver::PrepareShader` SHALL probe L0 RAM, optional L2 read-only `products`, and L1 `ShaderLocalCache` (`meta/` + `artifacts/` + `blobs/`) using canonical logical selection, per-shader source/dependency hashes, schema fingerprint, target environment, and cached `ProducerIdentity` BEFORE invoking `IShaderCompiler::InspectVariants`. On any valid cache hit (including a new native-specialization selection projected via cached `variantBindings`), `InspectVariants` SHALL NOT be called. On a cache miss, `InspectVariants` SHALL execute at most once per unique `(source, entry, stage, closure, schema, environment, producer)` and pass pre-inspected `variantBindings` into `ShaderCompileDesc` so `ShaderCompilerSlang::Compile` does not re-parse the shader a second time.

#### Scenario: Warm startup triggers zero Slang parses
- **WHEN** a shader with a non-empty variant schema is already cached in `ShaderLocalCache` and the application restarts without modifying shader sources
- **THEN** resolving that shader hits cache with zero `InspectVariants` calls and zero `Compile` calls

#### Scenario: Cold miss inspects variants once
- **WHEN** a shader with a non-empty variant schema misses cache and compiles through `ShaderCompilerSlang`
- **THEN** `InspectVariants` runs once (not once in `ShaderResolver` plus a second time inside `ShaderCompilerSlang::Compile`) and subsequent compile-time variants of the same unchanged shader reuse cached `variantBindings`

### Requirement: Per-shader observed dependency closure hashing

`ShaderSourceBundle` registration SHALL precompute per-file content hashes and O(1) lookup tables. `DEVELOPMENT` dependency identity SHALL be computed per shader from its root source, companion `.slang.json`, explicit `request.depends`, static transitive `#include` / Slang `import` closure (`staticClosureHash`), and all canonical files dynamically loaded by `SlangFileSystemAdapter` during compilation (covering macro-expanded includes and module imports). Cache lookup SHALL verify every recorded `(depPath, depHash)` against the active `ShaderFileSystem`. Editing an unrelated shader file in the same bundle SHALL NOT invalidate cached artifacts of other shaders.

#### Scenario: Editing one shader does not invalidate sibling shaders
- **WHEN** one `.slang` file in the `aurora` bundle is edited while another `.slang` file in the same bundle does not include or import it
- **THEN** the edited shader misses cache and recompiles, while the unrelated shader remains a valid cache hit

#### Scenario: Editing a macro-expanded include invalidates dependent shaders
- **WHEN** a shader includes a header via a preprocessor macro (`#define LOCAL ...; #include LOCAL`) or Slang `import` and that dependency file changes
- **THEN** dependency verification detects the hash mismatch against the recorded compiler-observed dependency list and invalidates the cached artifact

#### Scenario: Bundle mount order independence preserved
- **WHEN** the same set of shader bundles is registered in reversed order
- **THEN** per-shader static closure hash, observed dependency list, and compiled cache key remain identical

### Requirement: Self-healing bounded local development cache

In `DEVELOPMENT` mode, `ShaderLocalCache` SHALL be treated as rebuildable derived data. If any `meta/`, `artifacts/`, or `blobs/` file in `ShaderLocalCache` has an incompatible version, is truncated/corrupt, or fails `ArtifactID` verification (or if a mobile OS purges the app cache directory), `ShaderLocalCache` SHALL log a warning, discard/evict that broken entry, and transparently fall back to compilation without failing startup. `ShaderLocalCache` SHALL also support a configurable maximum disk budget (default 512 MiB on desktop, 128 MiB on mobile) that evicts least-recently-used `artifacts/` entries by mtime and prunes unreferenced `blobs/` and stale `meta/` files without ever touching read-only `products` roots.

#### Scenario: Corrupt local entry or blob self-heals
- **WHEN** an `artifacts/*.bin`, `meta/*.bin`, or `blobs/*.bin` file in `ShaderLocalCache` is truncated or corrupted on disk
- **THEN** `DEVELOPMENT` resolution logs a warning, ignores/removes the broken local file, recompiles from source, and atomically writes a fresh valid entry

#### Scenario: Bounded disk eviction removes stale blobs
- **WHEN** total disk usage across `ShaderLocalCache` buckets exceeds the configured budget
- **THEN** oldest `artifacts/` entries and unreferenced `blobs/` / stale `meta/` files are pruned until storage is within budget, while recently used entries remain valid

### Requirement: Unified runtime and UI shader cache adoption

All production shader compilation paths—including `CompileShaderTechnique`, `RegisterScenePass` / `SceneRenderFeature` (ToneMap, Environment, GI, Highlight, TSAA), `SceneAssetSource` (synchronous and asynchronous worker compilation), `ResolveMaterialDefinition` / `MaterialEditorView`, `EnvironmentRenderFeature`, `ParticleRenderFeature`, `EditorRenderer::CompileUi`, and `UIRenderer::Init`—SHALL route through `ShaderResolver` and honor the active `ShaderResources` / `ShaderCacheService` local DDC in `DEVELOPMENT` mode (both Desktop and Mobile `SKY_DEVELOP=1`) and strict `PRODUCTS` in publish builds (`SKY_DEVELOP=0`). Production hosts (`EditorRenderer` and `AuroraModule`) SHALL configure the default local cache root from `Platform::GetCachePath()/shaders` in `DEVELOPMENT` mode with CLI (`--shader-cache`, `--no-shader-cache`) and environment (`SKY_SHADER_CACHE_DIR`, `SKY_SHADER_CACHE=0`) overrides, and emit concise startup cache hit/miss diagnostics.

#### Scenario: Warm restart of editor compiles zero shaders
- **WHEN** `SandboxEditor` starts once to populate `ShaderLocalCache`, exits cleanly, and starts a second time with no shader edits
- **THEN** all scene, material, weather, particle, and UI shaders resolve from cache with zero Slang compilations

#### Scenario: Cache disable override forces cold compile
- **WHEN** the user launches with `--no-shader-cache` or `SKY_SHADER_CACHE=0`
- **THEN** disk persistence is disabled for that session while L0 in-process reuse and normal compilation continue to function

#### Scenario: UI shaders persist across restarts
- **WHEN** `EditorRenderer::CompileUi` and `UIRenderer::Init` run on a second launch with unchanged embedded UI shader source and unchanged compiler identity
- **THEN** both resolve their vertex and fragment stages from `ShaderLocalCache` without calling `IShaderCompiler::Compile`
