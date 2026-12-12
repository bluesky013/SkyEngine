# Change: Redesign Aurora Shader Cache (Decoupled Dev DDC & Shipped Products)

## Why

Even when zero `.slang` / `.slangh` sources change, every launch of `SandboxEditor` or the runtime launcher recompiles 100% of scene, material, weather, particle, and UI shaders from scratch through Slang/DXC.

Root-cause audit of the current codebase uncovered **seven compounding defects**, rooted in both missing runtime wiring and an architectural conflation between **development compilation cache** and **published product packaging**:

1. **Persistent local cache is never wired in production**: `ShaderBlobStore` / `ShaderCacheWriter` exist in `engine/aurora/core/src/aurora/shader/`, yet `ShaderCacheWriter` has **zero production callers**. `CompileShaderTechnique()` (`ShaderTechnique.cpp:51`), `SceneAssetSource` (`SceneAssetSource.cpp:649`), and `MaterialDefinition` (`MaterialDefinition.cpp:98`) all hardcode `localRoot = nullptr`, and `ShaderResources` (`ShaderFileSystem.h:54`) carries no writable local cache or mode.
2. **`DEVELOPMENT` mode conflates `products != nullptr` with strict `PRODUCTS` mode**: `LoadShaderResources(..., DEVELOPMENT)` never attaches a local cache or optional read-only `products` seed, and callers infer mode via `products ? ShaderResolveMode::PRODUCTS : ShaderResolveMode::DEVELOPMENT`.
3. **UI shaders bypass `ShaderResolver` completely**: `EditorRendererWindows.cpp:40-70` (`CompileUi`) and `UIRenderer.cpp:72-98,197` invoke `IShaderCompiler::Compile` directly on every startup.
4. **Development cache and published `PRODUCTS` were conflated into one monolithic `index.bin`**:
   - Development compilation caching is a **content-addressed, source-hash-driven, concurrent, rebuildable derived data cache (DDC)** used wherever `DEVELOPMENT` mode runs with shader sources and Slang—including desktop editors/launchers, **mobile (`Android` / `iOS` / `HarmonyOS`) debug/develop builds**, and CI cross-platform cooks.
   - Publish (`PRODUCTS`) is a **read-only, source-free, compiler-free, logical-key-indexed package** deployed to release/publish builds across Desktop and Mobile without shipping sources or Slang.
   - Forcing mutable development writes through a single monolithic `index.bin` caused O(N²) full-index disk reads/rewrites, redundant writes on cache hits (`publishSelection()`), cross-process lock contention, and fragile format coupling.
5. **Pre-cache Slang front-end parsing (`InspectVariants`) runs before cache lookup**: `ShaderResolver::PrepareShader` (`ShaderResolver.cpp:341-354`) calls `compiler->InspectVariants(...)` before checking cache. `ShaderCompilerSlang::InspectVariants` acquires the global serial `gCompilerMutex`, creates a Slang `ISession`, and parses the entire shader and its includes—even on a cache hit (and `Compile()` repeats `InspectVariants` a second time on misses).
6. **Whole-bundle hashing (`BundleFingerprint()`) causes invalidation avalanches**: `ShaderResolver.cpp:98-105` hashes the entire bundle and all dependency bundles for every bundled shader, so editing one unrelated `.slang` file invalidates every shader in `aurora`, `weather`, and `particle`.
7. **Crash-leaking lock & non-self-healing persistence**: `ScopedDirLock` (`ShaderCacheStore.cpp:24-65`) uses a `.shadercache.lock` directory sentinel that leaks permanently after crashes or `taskkill /F`, stalling future runs for 1 s and failing writes—even though `Core` already provides OS kernel-managed `IFileSystem::AcquireFileLock`. `WriteFileAtomic` also uses a fixed `.tmp` suffix, and disk cache growth is unbounded.

## What Changes

- **Decouple Development Local Cache (DDC) from Shipped `PRODUCTS` Format**:
  - **Track 1 — Development / Cook Local DDC (`ShaderLocalCache`)**: Independent content-addressed per-entry store under `<localCache>/v1/<platform>-<target>/{meta,artifacts,blobs}/` (no monolithic `index.bin`, no global directory lock, natural multi-process safety, single-file self-healing, bounded mtime LRU eviction). Bucketing by `<platform>-<target>` cleanly isolates desktop multi-backend runs (`windows-d3d12`, `windows-vulkan`, `macos-metal`, `linux-vulkan`), **on-device mobile `DEVELOPMENT` debugging** (`android-vulkan`, `ios-metal`, `harmonyos-vulkan` with bundled sources + Slang), and cross-platform cooks.
  - **Track 2 — Publish `PRODUCTS` (`products/shaders/`)**: Keep existing read-only `distribution.json` + `<target>/index.bin` (**format v10 preserved, zero recook breakage**) + `blobs/<artifactId>.bin` strictly for source-free, compiler-free publish builds (Desktop and Mobile) and optional read-only seed in `DEVELOPMENT`. Accelerate reads with once-per-process parsed O(1) index caching in RAM, and upgrade Cook's `ShaderCacheWriter` to batched index flushes + OS-managed `AcquireFileLock` + unique atomic temp files.
- **Cross-DLL Process-Wide `ShaderCacheService` (`sky::Singleton`)**:
  - Coordinate L0 bounded LRU RAM artifact cache, cached immutable `PRODUCTS` indices, cached `variantBindings`, the configured `ShaderLocalCache` (DDC), and hit/miss telemetry across all module DLLs without adding any `Framework` dependency to `Aurora.Core.Static`. Keep unconfigured unit tests 100% isolated from the machine-local cache.
- **Machine-Local Platform Cache Path (`Platform::GetCachePath()`)**:
  - Add `PlatformBase::GetCachePath()` / `Platform::GetCachePath()` returning OS-standard non-roaming local cache roots (`FOLDERID_LocalAppData\SkyEngine\Cache` on Windows, `NSCachesDirectory/SkyEngine` on macOS and iOS, `$XDG_CACHE_HOME/SkyEngine` / `~/.cache/SkyEngine` on Linux, `<InternalPath>/cache` on Android/OHOS). Wire host configuration in `EditorRenderer` and `AuroraModule` (covering both Desktop and Mobile `SKY_DEVELOP` builds) with `--shader-cache`, `--no-shader-cache`, `SKY_SHADER_CACHE_DIR`, and `SKY_SHADER_CACHE=0` overrides.
- **Zero-Slang Warm Hits & Per-Shader Observed Dependency Hashing**:
  - Precompute per-file hashes in `ShaderSourceBundle` at load time; replace `BundleFingerprint()` with per-shader static transitive closure (`#include` + Slang `import` + companion `.slang.json`) plus compiler-observed dynamic dependencies recorded via `SlangFileSystemAdapter` (covering macro-expanded `#include`).
  - Lookup L0 → L1 Local DDC (`meta/` + `artifacts/` + `blobs/`) → optional L2 read-only `products` seed BEFORE calling `InspectVariants`. Warm hits (including native-specialization bytecode reuse) perform **zero Slang calls**, **zero disk writes**, and **zero lock acquisitions**. Cold misses call `InspectVariants` at most once and pass `preinspectedBindings` into `ShaderCompilerSlang::Compile`.
- **Uniform Adoption Across All Runtime, Cook, and UI Call Sites**:
  - Propagate explicit `ShaderResources` (`mode`, `sources`, `products`, `localCache`) through `CompileShaderTechnique`, `RegisterScenePass` / `SceneRenderFeature` (+ Environment/GI/Highlight/TSAA), `SceneAssetSource` (sync + async), `MaterialDefinition` / `MaterialEditorView`, `EnvironmentRenderFeature`, `ParticleRenderFeature`, and `ShaderCookTool`.
  - Route `EditorRenderer::CompileUi` and `UIRenderer::Init` through `ShaderResolver` + `ShaderLocalCache` instead of raw `IShaderCompiler::Compile`.

## Impact

- **Affected specs**: `aurora-shaders`, `platform`
- **Affected code**:
  - `engine/framework/include/framework/platform/PlatformBase.h`, `engine/framework/platform/*` (`GetCachePath`)
  - `engine/aurora/core/{include,src}/aurora/shader/*` (`ShaderLocalCache`, `ShaderCacheService`, `ShaderCacheStore`, `ShaderCacheWriter`, `ShaderResolver`, `ShaderFileSystem`, `ShaderSourceBundle`, `ShaderTechnique`, `ShaderCompile`, `ShaderCompileTask`)
  - `engine/aurora/shader/{include,src}/aurora/shader/*` (`SlangFileSystemAdapter`, `ShaderCompilerSlang`), `engine/aurora/shader/tool/ShaderCookTool.cpp`
  - `engine/aurora/pipeline/{include,src}/*` (`SceneRenderFeature` & sub-renderers)
  - `engine/aurora/adaptor/{include,src}/*` (`AuroraModule`, `SceneAssetSource`, `MaterialDefinition`, host cache config helper)
  - `engine/aurora/editor/src/MaterialEditorView.cpp`
  - `engine/sandbox/render/src/EditorRendererWindows.cpp`
  - `engine/ui/render/src/UIRenderer.cpp`
  - `engine/weather/render/src/EnvironmentRenderFeature.cpp`, `engine/particle/adaptor/render/src/ParticleRenderFeature.cpp`
- **Backward compatibility**: Shipped `PRODUCTS` format remains **`ShaderCacheIndex::kFormatVersion == 10`** (no forced recook of existing product bundles). Development local DDC uses its own independent versioned directory (`<cache>/v1/<platform>-<target>/`).
- **Explicit non-goal (separate future layer)**: GPU driver PSO/binary caches (`VkPipelineCache` / `ID3D12PipelineLibrary` / `MTLBinaryArchive`), which are device- and driver-version-specific and belong to the RHI backend layer (`<CachePath>/pipelines/`), remain out of scope for this Slang bytecode cache change.
