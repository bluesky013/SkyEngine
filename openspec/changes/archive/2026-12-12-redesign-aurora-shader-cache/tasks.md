# Tasks: Redesign Aurora Shader Cache (Decoupled Dev DDC & Shipped Products)

## 1. Platform Machine-Local Cache Path
- [x] 1.1 Add `virtual std::string GetCachePath() const` to `PlatformBase` (`engine/framework/include/framework/platform/PlatformBase.h`) with `<GetInternalPath()>/cache` default and forwarding `Platform::GetCachePath() const` (`PlatformBase.cpp`).
- [x] 1.2 Override `GetCachePath()` on `Win32Platform` (`FOLDERID_LocalAppData\SkyEngine\Cache`), `MacosPlatform` (`NSCachesDirectory/SkyEngine`), `IOSPlatform` (`NSCachesDirectory/SkyEngine`), and `LinuxPlatform` (`$XDG_CACHE_HOME/SkyEngine` or `$HOME/.cache/SkyEngine`); retain `<GetInternalPath()>/cache` default for Android/OHOS.
- [x] 1.3 Add unit test verifying `Platform::GetCachePath()` returns a writable non-roaming directory on the current host.

## 2. Per-Shader Precomputed Hashes & Compiler-Observed Dependencies
- [x] 2.1 Precompute per-file FNV-1a `contentHash` and O(1) path lookup inside `ShaderFileSystem::AddBundles` (`ShaderFileSystem.h/.cpp`); add `FileHash()` and `ReadFileWithHash()` helpers.
- [x] 2.2 Add `ShaderSourceDepHash` (`{path, hash}`) and optional `const std::vector<ShaderVariantBinding> *preinspectedBindings` on `ShaderCompileDesc`, plus `std::vector<ShaderSourceDepHash> depHashes` on `ShaderCompileResult` (`ShaderCompile.h`).
- [x] 2.3 Extend `SlangFileSystemAdapter` (`SlangFileSystemAdapter.h/.cpp`) with an optional canonical loaded-path recorder and wire `ShaderCompilerSlang::Compile` to record all dynamically loaded dependencies (including macro-expanded `#include` and Slang `import`) and skip its duplicate `InspectVariants` call when `preinspectedBindings` is provided.
- [x] 2.4 Update `ShaderResolver::CaptureSources` / `HashSourceClosure` to compute per-shader static transitive closure (`#include "..."`, `#include <...>`, Slang `import`, companion `.slang.json`, explicit `depends`) using O(1) precomputed bundle hashes instead of whole-bundle `BundleFingerprint()`, preserving bundle dependency scope and mount-order invariance.

## 3. Track 1: Content-Addressed `ShaderLocalCache` (Dev & Cross-Platform Cook DDC)
- [x] 3.1 Implement `ShaderLocalCache` (`engine/aurora/core/{include,src}/aurora/shader/ShaderLocalCache.{h,cpp}`) with `<localCache>/v1/<platform>-<target>/{meta,artifacts,blobs}/` bucketed storage (independent per-entry files, no monolithic `index.bin`, no global lock).
- [x] 3.2 Implement `meta/<metaKey>.bin` (storing identity + `depHashes` + `variantBindings`), `artifacts/<codeKey>.bin` (storing full `ShaderCacheKey` + `depHashes` + `artifactId`), and content-addressed `blobs/<artifactId>.bin` reuse (`EncodeBlob`/`DecodeBlob` + `ArtifactID` verification), with O(1) `depHashes` validation on load and zero disk writes on warm hits.
- [x] 3.3 Implement unique temp-file atomic replacement (`<path>.<pid>.<tid>.<seq>.tmp`, `WriteFileExclusive` where supported + `ReplaceFileAtomic` + failure cleanup) in `WriteFileAtomic` (`ShaderCacheStore.cpp`).
- [x] 3.4 Implement per-entry self-healing on version mismatch/corruption/missing blob in `ShaderLocalCache` (log warning, remove broken entry, return miss) and configurable bounded LRU disk GC (`maxDiskBytes`, default 512 MiB on desktop / 128 MiB on `SKY_MOBILE`, lazy mtime touch + oldest-entry/orphan-blob pruning).

## 4. Track 2: Crash-Safe Batched `PRODUCTS` Store & Cross-DLL `ShaderCacheService`
- [x] 4.1 Keep `ShaderCacheIndex::kFormatVersion == 10` compatible for `PRODUCTS`; add `ShaderCacheIndexLookup` (O(1) path lookup table) built once per loaded/published `ShaderCacheIndex`.
- [x] 4.2 Replace `ScopedDirLock` in `ShaderCacheStore.cpp` with OS kernel-managed `IFileSystem::AcquireFileLock` (with bounded retry and in-process mutex fallback for mock filesystems returning `Unsupported`).
- [x] 4.3 Upgrade `ShaderCacheWriter` (`ShaderCacheWriter.h/.cpp`) for Cook / `PRODUCTS` assembly: hold an in-memory incremental `ShaderCacheIndex` + `ShaderCacheIndexLookup` per target, batch-coalesce pending items per target, skip rewriting already-existing immutable `.bin` blobs, and write `index.bin` once per batch without re-reading it from disk.
- [x] 4.4 Implement cross-DLL `ShaderCacheService` (`sky::Singleton<ShaderCacheService>` in `engine/aurora/core/{include,src}/aurora/shader/ShaderCacheService.{h,cpp}`) managing L0 bounded LRU RAM artifact cache, cached immutable `PRODUCTS` indices, cached `variantBindings`, host-configured default `ShaderLocalCache` (`ConfigureLocalCache` / `ShutdownLocalCache`), `ShaderCacheStats` telemetry, and `ResetForTesting`.

## 5. Zero-Slang `ShaderResolver` Fast Path & `ShaderResources` Decoupling
- [x] 5.1 Update `ShaderResources` (`ShaderFileSystem.h/.cpp`) to carry explicit `ShaderResourceMode` (`DEVELOPMENT`, `PRODUCTS`, `END`), `sources`, `products`, and `std::shared_ptr<ShaderLocalCache> localCache`; update `LoadShaderResources` so `DEVELOPMENT` optionally attaches a valid `products/shaders` seed without failing if absent/outdated, and attaches explicit or `ShaderCacheService` default `localCache`.
- [x] 5.2 Refactor `ShaderResolver::PrepareShader` (`ShaderResolver.h/.cpp`) to accept `ShaderLocalCache` and execute the zero-Slang fast path (`L0 RAM -> optional L2 products -> L1 ShaderLocalCache`) via `staticClosureHash` + `depHashes` + cached `variantBindings` BEFORE calling `InspectVariants`.
- [x] 5.3 Eliminate redundant disk writes on cache hits (local DDC hits perform 0 writes; Cook `PRODUCTS` hits with already-recorded selections perform 0 writes; new native selections in Cook update metadata without rewriting existing blobs).

## 6. Unified Production Call-Site Wiring (Scene, Material, Weather, Particle, UI, Cook, Hosts)
- [x] 6.1 Update `CompileShaderTechnique` (`ShaderTechnique.h/.cpp`) to accept explicit `ShaderResources` (mode + sources + products + localCache) instead of hardcoding `localRoot = nullptr` and `products ? PRODUCTS : DEVELOPMENT`.
- [x] 6.2 Propagate `ShaderResources` through `RegisterScenePass`, `SceneRenderFeature`, `SceneEnvironmentRenderer`, `SceneGiRenderer`, `SceneHighlightRenderer`, and `SceneTsaaRenderer`.
- [x] 6.3 Propagate `ShaderResources` (retaining `std::shared_ptr<ShaderLocalCache>`) through `CreateSceneAssetSource` / `SceneAssetSource` (sync + async worker `ProgramInput`), replacing `products ? PRODUCTS : DEVELOPMENT` with `mode == PRODUCTS`.
- [x] 6.4 Propagate `ShaderResources` through `ResolveMaterialDefinition`, `MaterialEditorView`, `EnvironmentRenderFeature`, and `ParticleRenderFeature`.
- [x] 6.5 Route `EditorRenderer::CompileUi` (`EditorRendererWindows.cpp`) and `UIRenderer::Init` (`UIRenderer.cpp`) through `ShaderResolver` + `ShaderLocalCache` instead of raw `IShaderCompiler::Compile`.
- [x] 6.6 Add host shader cache configuration helper in `Aurora.Adaptor` (`--shader-cache`, `--no-shader-cache`, `SKY_SHADER_CACHE_DIR`, `SKY_SHADER_CACHE=0`, defaulting to `<Platform::GetCachePath()>/shaders` with platform-appropriate disk cap) and wire symmetric `ConfigureLocalCache` / `ShutdownLocalCache` + startup hit/miss summary logging in `EditorRenderer` and `AuroraModule` (active in `SKY_DEVELOP=1` on both Desktop and Mobile; skipped in `SKY_DEVELOP=0` publish builds).
- [x] 6.7 Update `ShaderCookTool` (`ShaderCookTool.cpp`) to support optional `ShaderLocalCache` (`--ddc <dir>` / `SKY_SHADER_CACHE_DIR`) for cross-platform incremental cooking while emitting standalone v10 `PRODUCTS` bundles via batched `ShaderCacheWriter`.

## 7. Verification & Regression Suite
- [x] 7.1 Add/expand `Aurora.CoreTest` (`ShaderLocalCacheTest`, `ShaderCacheStoreTest`, `ShaderCacheWriterTest`, `ShaderResolverTest`, `ShaderSourceBundleTest`) covering:
  - Cross-platform bucket isolation (`windows-d3d12`, `windows-vulkan`, `android-vulkan`, `macos-metal`, `ios-metal`)
  - Zero `InspectVariants`, zero `Compile`, and zero disk writes on warm `ShaderLocalCache` hits (including `COMPILE` + `NATIVE` schemas and new native-specialization selections sharing cached bytecode)
  - Per-shader invalidation: editing one `.slang` does not invalidate sibling shaders, while editing direct `#include`, Slang `import`, or macro-expanded `#include` invalidates dependent shaders
  - Concurrent multi-thread variant writes to `ShaderLocalCache` and batched multi-thread Cook writes via `ShaderCacheWriter` + crash-safe OS `AcquireFileLock`
  - `ShaderLocalCache` self-healing on corrupt `meta/` / `artifacts/` / `blobs/` and bounded LRU disk GC
  - `PRODUCTS` v10 compatibility & strict fail-closed verification without sources, compiler, or local DDC
  - Default test isolation (zero machine-local cache I/O when unconfigured)
- [x] 7.2 Expand `Aurora.ShaderTest` (`ShaderBundleTest`) verifying `SlangFileSystemAdapter` observed dependencies (including `#define LOCAL ...; #include LOCAL`) and single `InspectVariants` per cold miss.
- [x] 7.3 Add integration check verifying cold launch populates `ShaderLocalCache` and warm restart (`SandboxEditor.exe --frames 120` on Vulkan and DX12) hits cache with 0 disk writes and 0 Slang compilations across UI and Scene/Material shaders, plus `--no-shader-cache` disables disk writes.
- [x] 7.4 Run `CMakeSourceOwnership` (`python python/tests/test_cmake_source_ownership.py`) and affected test targets (`FrameworkTest`, `Aurora.CoreTest`, `Aurora.ShaderTest`, `Aurora.PipelineTest`, `Aurora.AdaptorTest`, `EditorShellTest`).
