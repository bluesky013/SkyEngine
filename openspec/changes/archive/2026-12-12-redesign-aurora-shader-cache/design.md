# Design: Decoupled Development Shader DDC & Cross-Platform Shipped Products

## Context

Aurora's shader stack serves **two fundamentally different workflows** across desktop and mobile platforms:

1. **Development & Cross-Platform Cook Compilation Caching (DDC)** — runs in `DEVELOPMENT` (`SKY_DEVELOP=1`) builds across **both Desktop (`Windows` / `macOS` / `Linux`) and Mobile (`Android` / `iOS` / `HarmonyOS`)** as well as CI cook hosts where shader sources (`assets/shaders/`) and Slang (`Aurora.ShaderCompiler`) are present. Its job is to avoid redundant Slang compilation across editor/app restarts, on-device mobile debugging iterations, branch switches, multi-backend testing, and incremental cross-platform cooks. It is **source-hash-driven**, concurrent, writable, rebuildable, and self-healing.
2. **Publish / Release Runtime Product Consumption (`PRODUCTS`)** — runs in publish builds (`SKY_DEVELOP=0`, Desktop or Mobile) where **neither shader sources nor Slang/DXC compilers need to be shipped**. Its job is to map logical shader requests (`sourcePath`, `entry`, `stage`, canonical `selection`, `schemaFp`, `TargetEnvironment`) directly to pre-cooked bytecode + reflection in read-only packaged assets, failing closed on any missing or corrupt entry.

The existing implementation conflated both workflows into a single monolithic `index.bin` store, never wired a local cache root in any runtime host, bypassed `ShaderResolver` for UI shaders, invoked Slang `InspectVariants` before cache lookup, hashed whole shader bundles (`BundleFingerprint()`), and used a crash-leaking `.shadercache.lock` directory sentinel.

### Constraints (`AGENTS.md` & Existing Architecture)
- **Aurora foundation layering**: `Aurora.Core.Static` depends only on `Core`, `Aurora.RHI.Static`, and `rapidjson`—it MUST NOT depend on `Framework` or `Platform`. Platform cache-path discovery lives in `Framework` (`Platform::GetCachePath()`); host cache wiring lives in `Aurora.Adaptor` / `Sandbox.Render`.
- **Cross-DLL singleton discipline**: `Aurora.Core.Static` is linked into multiple module DLLs (`Aurora.Render`, `Aurora.Shader`, `SandboxModule`, `Weather`, `Particle`, `UI`). Process-wide shared cache state MUST inherit `sky::Singleton<T>`.
- **No exceptions / no RTTI downcasts / exclusive `END` enums**: Explicit error returns only; no `throw`, `try/catch`, or `dynamic_cast`; all new/updated enums declare an exclusive `END` upper bound.
- **Strict `PRODUCTS` compatibility & fail-closed contract**: Keep `ShaderCacheIndex::kFormatVersion == 10` untouched for `products/shaders/`; `PRODUCTS` mode remains strictly read-only, compiler-free, source-free, and fail-closed.
- **Test isolation**: Unit tests that do not explicitly configure a local DDC MUST NOT read or write the developer's machine-local cache directory.

---

## Decisions

### 1. Two-Track Storage Separation: Content-Addressed Dev DDC vs. Read-Only `PRODUCTS`

```
┌──────────────────────────────────────────────────────────────────────────────┐
│                 Track 1: Development / Cook Local Cache (DDC)                │
│  Hosts: Desktop & Mobile DEVELOPMENT builds + CI Cook (sources + Slang)      │
│  Root:  <Platform::GetCachePath()>/shaders/v1/<platform>-<target>/           │
│         ├── meta/<metaKey>.bin          (variantBindings + observed deps)    │
│         ├── artifacts/<codeKey>.bin     (key + observed deps -> artifactId)  │
│         └── blobs/<artifactId>.bin      (immutable EncodeBlob v10 payload)   │
│  Properties: lock-free atomic files, zero global index.bin, multi-process    │
│              safe, per-entry self-healing, bounded mtime LRU eviction        │
└──────────────────────────────────────────────────────────────────────────────┘
                                       │
              Cook reads DDC on hit, compiles misses, packs target platform
                                       ▼
┌──────────────────────────────────────────────────────────────────────────────┐
│                  Track 2: Publish Offline Products (PRODUCTS)                │
│  Targets: Publish Desktop & Mobile builds (no source, no Slang compiler)     │
│  Root:    <bundle>/products/shaders/                                         │
│           ├── distribution.json         (single target platform + envs)      │
│           └── <target>/                                                      │
│               ├── index.bin             (format v10, read-only, O(1) in RAM) │
│               └── blobs/<artifactId>.bin (content-addressed, ArtifactID)     │
│  Properties: read-only, logical-key lookup, strictly fail-closed             │
└──────────────────────────────────────────────────────────────────────────────┘
```

#### Resolution Order by Mode
- **`DEVELOPMENT` mode** (sources + compiler present):
  1. **L0 — Process RAM Cache (`ShaderCacheService`)**: Bounded LRU in-memory artifact + `variantBindings` cache.
  2. **L2 — Read-Only Offline `products` Seed** (optional; attached only if valid in bundle or explicitly supplied): index parsed once into RAM, checked against current per-shader source closure + `producer` + `environment` + `selection` (no copy into local DDC unless explicit Cook output is requested).
  3. **L1 — Writable `ShaderLocalCache` (Dev DDC)**: per-key lock-free lookup in `<cache>/v1/<platform>-<target>/{meta,artifacts,blobs}/` using `staticClosureHash` + O(1) `depHashes` verification + cached `variantBindings`. **0 Slang calls, 0 disk writes, 0 locks on warm hit.**
  4. **L3 — Slang Compiler**: runs only on true miss, inspects variants at most once, records observed dependencies via `SlangFileSystemAdapter`, seals `ArtifactID`, inserts into L0, and publishes atomically to `ShaderLocalCache` (plus Cook output `products` when cooking).
- **`PRODUCTS` mode** (end-user Desktop / Mobile shipping runtime):
  1. **L0 — Process RAM Cache** (scoped to this `offlineRoot` + `PublishedRequest`).
  2. **L2 — Read-Only `products/shaders/`** (index parsed once per `(offlineRoot, target)` with O(1) lookup table).
  3. **Fail closed** on any miss, corruption, platform mismatch, or ABI/version incompatibility. Zero source reads, zero compiler calls, zero local DDC access.

### 2. Cross-Platform Strategy (Build-Mode Split, Not Desktop-vs-Mobile)

Mode selection is governed by **build intent (`SKY_DEVELOP` / `DEVELOPMENT` vs. Publish `PRODUCTS`)**, NOT hardcoded to Desktop vs. Mobile. Mobile devices (`Android`, `iOS`, `HarmonyOS`) fully support `DEVELOPMENT` mode with bundled `assets/shaders/` + `Aurora.ShaderCompiler` (Slang) + on-device `ShaderLocalCache` for shader debugging, while Publish builds (`SKY_DEVELOP=0`) on both Desktop and Mobile omit sources and Slang and consume read-only `PRODUCTS`.

| Build / Scenario | Active Mode | Cache Storage & Keying | Cross-Platform Handling |
|---|---|---|---|
| **Desktop `DEVELOPMENT` (`Win / macOS / Linux`)** | `DEVELOPMENT` (`SKY_DEVELOP=1`) | `ShaderLocalCache` under `Platform::GetCachePath()/shaders/v1/<platform>-<target>/` (default cap 512 MiB) | Bucketed by `(platform, target)` (`windows-d3d12`, `windows-vulkan`, `macos-metal`, `linux-vulkan`). Full `ShaderTargetEnvironment` + `ProducerIdentity` (Slang build tag + Windows DXC/DXIL DLL hashes) prevent cross-backend/project collisions. |
| **Mobile `DEVELOPMENT` (`Android / iOS / HarmonyOS` Debug)** | `DEVELOPMENT` (`SKY_DEVELOP=1`) | On-device `ShaderLocalCache` under `Platform::GetCachePath()/shaders/v1/<platform>-<target>/` (default cap 128 MiB on mobile) + optional read-only `products/shaders` seed | Ships `assets/shaders/` + `Aurora.ShaderCompiler` (Slang) for on-device shader debugging & live iteration. Warm restarts on phone hit device-local DDC (`android-vulkan`, `ios-metal`, `harmonyos-vulkan`) with 0 Slang recompilation; OS-cleared cache directories self-heal transparently. iOS uses `NSCachesDirectory` (iCloud-exempt, App Store compliant). |
| **Cross-Platform Offline Cook (Host → Target)** | Cook (`DEVELOPMENT` + `PRODUCTS` emit) | Reads/populates target bucket in `ShaderLocalCache` (e.g. `android-vulkan`, `ios-metal`, `harmonyos-vulkan`), writes single-platform `products/shaders/` | Host constructs target `ShaderTargetEnvironment` (e.g. `ANDROID_OS + SPIRV + spirv_1_3`, `IOS + MSL + metallib_2_3`, `WINDOWS + DXIL + sm_6_5`). Slang cross-compiles SPIR-V and MSL source from any desktop host; DXIL requires Windows DXC libraries; precompiled `METALLIB` (when enabled) requires macOS Metal toolchain and is isolated via `codeFormat`. |
| **Publish Builds (`Desktop & Mobile Release`)** | `PRODUCTS` (`SKY_DEVELOP=0`) | Read-only packaged `products/shaders/` + L0 RAM cache | Omits `assets/shaders/` and `Aurora.ShaderCompiler` (Slang) from the package. `LoadShaderProductEnvironment` enforces `environment.platform == CurrentShaderPlatform()`. Zero source hashing, zero local shader DDC writes, strictly fail-closed. |
| **GPU Driver PSO Compilation (Orthogonal Future Layer)** | RHI Backend | Separate `<Platform::GetCachePath()>/pipelines/` (NOT in this change) | `ShaderLocalCache` & `PRODUCTS` cache **GPU-independent IR** (SPIR-V / DXIL / MSL). Driver-level ISA PSO compilation (`VkPipelineCache`, `ID3D12PipelineLibrary`, `MTLBinaryArchive`) is hardware- and driver-version-specific and belongs in a dedicated future RHI Pipeline Cache change. |

### 3. Machine-Local Platform Cache Root (`Platform::GetCachePath()`)

Add `virtual std::string GetCachePath() const` on `PlatformBase` (`engine/framework/include/framework/platform/PlatformBase.h`) and forwarding `Platform::GetCachePath() const`:
- **Windows (`Win32Platform`)**: `SHGetKnownFolderPath(FOLDERID_LocalAppData)` / `SkyEngine` / `Cache` (non-roaming machine-local cache, separate from `FOLDERID_RoamingAppData` in `GetUserConfigPath()` and separate from ephemeral `output/bin/Debug`).
- **macOS (`MacosPlatform`) & iOS (`IOSPlatform`)**: `NSCachesDirectory` / `SkyEngine` (`~/Library/Caches/SkyEngine` on macOS; app sandbox `Library/Caches/SkyEngine` on iOS—explicitly NOT `NSDocumentDirectory`, complying with Apple cache/iCloud rules).
- **Linux (`LinuxPlatform`)**: `$XDG_CACHE_HOME/SkyEngine`, falling back to `$HOME/.cache/SkyEngine`.
- **Android (`AndroidPlatform`) & HarmonyOS (`OHOSPlatform`) / default fallback**: `<GetInternalPath()>/cache` (writable per-app internal cache directory that persists across app restarts during debugging).

Host override precedence (helper in `Aurora.Adaptor`, keeping `Aurora.Core` free of `Framework`):
1. CLI flags: `--no-shader-cache` (disables disk persistence), `--shader-cache <dir>` (explicit root).
2. Environment variables: `SKY_SHADER_CACHE=0` (disables disk persistence), `SKY_SHADER_CACHE_DIR=<dir>`.
3. Default: `<Platform::GetCachePath()>/shaders`.

### 4. Per-Shader Observed Dependency Closure & Lock-Free DDC Layout

#### Precomputed Bundle File Hashes + Static Closure + Observed Slang Dependencies
1. **`ShaderFileSystem::AddBundles`**: After CRLF normalization, compute and store `uint64_t contentHash` per `ShaderSourceFile` and an O(1) lookup map `path -> {bundle, file}`. Expose `FileHash(path, outHash)` and `ReadFileWithHash(path, outContent, outHash)`.
2. **Per-shader static transitive closure** (replaces whole-bundle `BundleFingerprint()` in `CaptureSources`):
   - Scan root `.slang`, companion `.slang.json`, explicit `request.depends`, transitive `#include "..."` / `#include <...>` (resolving `DirOf(path)` and `IncludeRoots()` within `Snapshot(relativePath)` dependency scope), and Slang `import foo.bar;` statements (`foo/bar.slang`).
   - Sort collected `(canonicalPath, contentHash)` pairs deterministically and compute `staticClosureHash` (completely order-independent across bundle registration order and unaffected by edits to unrelated sibling `.slang` files!).
3. **Compiler-observed dynamic dependencies via `SlangFileSystemAdapter`**:
   - Add an optional recorder sink (`std::vector<std::string> *recordedPaths`) to `CreateSlangFileSystem(files, &recordedPaths)`.
   - Every file successfully read by Slang during `Compile` (including macro-expanded `#define LOCAL "Local.slangh"\n#include LOCAL` and transitive Slang module imports) is recorded as its canonical logical path.
   - Merge static closure + recorded paths into canonical sorted `depHashes` (`std::vector<ShaderSourceDepHash>`) and compute exact `sourceHash = Hash(rootSourceHash, depHashes)`.
   - Carry `depHashes` on `ShaderCompileResult` and persist them in DDC `meta/` and `artifacts/` records.

#### Lock-Free `ShaderLocalCache` On-Disk Format (`v1/<platform>-<target>/`)
Every bucket directory uses `<platformJsonName>-<targetDirName>` (e.g. `windows-d3d12`, `windows-vulkan`, `android-vulkan`, `macos-metal`, `ios-metal`, `linux-vulkan`):
- **`meta/<metaKeyHex>.bin`**:
  - `metaKey = Hash(kLocalCacheVersion, sourcePath, sourceEntry, stage, staticClosureHash, schemaFp, environmentFp, producerFp)`.
  - Payload: magic + version + full identity check fields + `depHashes` + `variantBindings`.
  - Enables **zero-Slang variant projection** before `artifacts/` lookup! Even a brand-new native-specialization selection for an already-compiled shader reads `meta/` (or L0 RAM), projects `selection -> codeVariants` in pure CPU, and hits the exact shared `artifacts/<codeKeyHex>.bin` without ever calling Slang `InspectVariants`!
- **`artifacts/<codeKeyHex>.bin`**:
  - `codeKey = Hash(metaKey, layoutFp, codeVariants)`.
  - Payload: magic + version + full `ShaderCacheKey` (exact field comparison prevents hash collisions!) + `depHashes` + `artifactId`.
  - Independent file per compile-time variant: concurrent threads/processes compiling `SHADOWS=0` and `SHADOWS=1` write completely distinct files with **zero lock contention and zero read-modify-write merging**!
- **`blobs/<artifactIdHex>.bin`**:
  - Existing `EncodeBlob` / `DecodeBlob` format (`ShaderCacheBlob`: code + reflection + identity + `variantBindings`, sealed and verified against `ArtifactID`).
  - Immutable content-addressed file: skipped if already present on disk (`FileExist`).

#### Verification, Self-Healing, Concurrency & Bounded LRU Eviction
- **Lookup verification**: Verify exact identity fields AND check every `(depPath, expectedHash)` in `depHashes` via `sourceFs.FileHash(depPath)` (O(1) for bundles). Any mismatch (including a changed macro-expanded `#include LOCAL` file) triggers an immediate cache miss and atomic overwrite with the refreshed record.
- **Atomic writes (no lock needed for DDC)**: `WriteFileAtomic` writes to a unique temp path `<path>.<pid>.<tid>.<seq>.tmp` (using `WriteFileExclusive` where supported, falling back to `CreateOrOpenFile` for mock filesystems), commits via `Rename` (`MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` on Windows, `rename` on POSIX), and deletes the temp file on failure.
- **Self-healing**: If any `meta/`, `artifacts/`, or `blobs/` file in `ShaderLocalCache` is truncated, corrupt, wrong version, or fails `ArtifactID` check, log a warning, remove the corrupt file (best-effort), and fall through transparently to L3 compilation—never failing `DEVELOPMENT` startup.
- **Bounded LRU disk GC**: Configurable `maxDiskBytes` (default 512 MiB on desktop, 128 MiB on mobile `SKY_MOBILE`) across `<localCache>/v1/`. Warm hits update artifact mtime lazily (only if older than 1 hour, keeping normal warm launches at 0 writes). On `ConfigureLocalCache` / `ShutdownLocalCache` (or async maintenance when write volume crosses a threshold), if total disk size exceeds `maxDiskBytes`, evict oldest `artifacts/` by mtime down to 80% budget, then prune unreferenced `blobs/` and stale `meta/` files.

### 5. Cross-DLL `ShaderCacheService` & Zero-Slang `ShaderResolver` Fast Path

#### `ShaderCacheService` (`sky::Singleton<ShaderCacheService>` in `Aurora.Core.Static`)
- Process-wide cross-DLL singleton shared by `Aurora.Render`, `Aurora.Shader`, `SandboxModule`, `Weather`, `Particle`, and `UI`.
- Owns:
  1. **Default `ShaderLocalCache` handle** configured symmetrically by the host (`ConfigureLocalCache(FileSystemPtr root, ShaderCacheOptions)` / `ShutdownLocalCache()`). Remains null until configured so unit tests stay isolated.
  2. **L0 Bounded LRU RAM Artifact Cache** (default 1024 entries / 64 MiB bytecode budget) storing validated `ShaderStageArtifactPtr` + `depHashes`, indexed for both `DEVELOPMENT` and `PRODUCTS` hits.
  3. **L0 `variantBindings` RAM Cache** keyed by `metaKey` + `depHashes` — ensures `InspectVariants` runs at most once per unique shader across all variants and worker threads even on a cold cache.
  4. **Cached Immutable `PRODUCTS` Index Table**: parses each `(offlineRoot, target)` `index.bin` (v10) ONCE into an immutable `ShaderCacheIndex` + `ShaderCacheIndexLookup` (`unordered_map<string, size_t>` path index), eliminating per-stage `index.bin` disk reads in both `PRODUCTS` mode and `DEVELOPMENT` offline-seed lookups.
  5. **Atomic Telemetry (`ShaderCacheStats`)**: `memoryHits`, `offlineHits`, `localHits`, `compiles`, `inspectCalls`, `localRecoveries`, `blobsWritten`, `entriesWritten`.

#### Zero-Slang Fast Path & Single `InspectVariants` on Miss
In `ShaderResolver::PrepareShader` (`DEVELOPMENT`):
1. Validate schema, normalize `ShaderTargetEnvironment`, compute canonical full logical `selection` (pure CPU).
2. Capture root source + companion `.slang.json` + explicit `depends` + static transitive closure (`staticClosureHash`) via O(1) precomputed bundle file hashes.
3. Obtain cached `producer = compiler->GetProducerIdentity(target)`.
4. **Fast path BEFORE `InspectVariants`**:
   - If `schema->entries.empty()`: `codeVariants` is empty (`variantBindings` empty). Probe `L0` → `L2 offline (in-memory index)` → `L1 ShaderLocalCache (artifacts/<codeKey>.bin)` directly!
   - If `!schema->entries.empty()`:
     - Probe L0 RAM (exact selection + `depHashes`).
     - Probe L2 offline (in-memory index: exact `selection` match OR sibling `variantBindings` projection).
     - Probe L1 `ShaderLocalCache`: load `meta/<metaKey>.bin` (or L0 `variantBindings` cache), verify `depHashes`, project `selection -> codeVariants`, probe `artifacts/<codeKey>.bin`, verify `depHashes`, load `blobs/<artifactId>.bin` + verify `ArtifactID`!
   - On any valid hit: populate L0 and return `ShaderResolveStatus::Ready` with **0 `InspectVariants` calls, 0 `Compile` calls, and 0 writes** (unless offline cook output `mCookOutput` explicitly requires recording `selection` in `PRODUCTS` `index.bin`).
5. **Miss path**:
   - Reuse `variantBindings` if already found from L0 / `meta/` (e.g. compiling a second compile-time variant of the same unchanged shader), otherwise call `compiler->InspectVariants(...)` **once** and cache the result in L0 + `meta/`.
   - Pass `const std::vector<ShaderVariantBinding> *preinspectedBindings` on `ShaderCompileDesc` so `ShaderCompilerSlang::Compile` skips its duplicate second `InspectVariants()` call!

### 6. Crash-Safe Batched `ShaderCacheWriter` (For Offline Cook / `PRODUCTS` Assembly)

`ShaderCacheWriter` remains the single-writer publisher for **`PRODUCTS` `index.bin` assembly** (`ShaderCookTool`, project cook, and Cook unit tests):
- Replace `ScopedDirLock` (`.shadercache.lock` directory sentinel that leaks on crash) with OS kernel-managed `IFileSystem::AcquireFileLock` (with bounded retry; in-process mutex fallback for mock `IFileSystem`s returning `Unsupported`).
- Use unique temp filenames + `WriteFileExclusive` + `ReplaceFileAtomic` in `WriteFileAtomic`.
- Maintain `mMutableIndex[kTargetCount]` + `ShaderCacheIndexLookup` in memory on the writer thread; drain and batch-coalesce all pending submissions per target so `index.bin` (v10) is encoded and atomically replaced **once per batch per target** instead of once per artifact, skipping blob writes when immutable `blobs/<artifactId>.bin` already exists on disk, and skipping all writes when a selection is already published.

### 7. Unified `ShaderResources` & All Runtime / UI Call Sites

Extend `ShaderResources` (`engine/aurora/core/include/aurora/shader/ShaderFileSystem.h`):
```cpp
enum class ShaderResourceMode : uint8_t { DEVELOPMENT, PRODUCTS, END };

struct ShaderResources {
    ShaderResourceMode                mode = ShaderResourceMode::DEVELOPMENT;
    std::shared_ptr<ShaderFileSystem> sources;
    FileSystemPtr                     products;   // optional read-only seed in DEVELOPMENT; required in PRODUCTS
    std::shared_ptr<ShaderLocalCache> localCache; // writable local DDC in DEVELOPMENT; null in PRODUCTS
};
```
`LoadShaderResources(IFileSystem &bundle, API backend, ShaderResourceMode mode, std::shared_ptr<ShaderLocalCache> localCache = {})`:
- `PRODUCTS`: validates `products/shaders/distribution.json` + target `index.bin` (v10), fails closed on error, `localCache = nullptr`, `mode = PRODUCTS`.
- `DEVELOPMENT`: loads `assets/shaders` into `sources`; optionally probes `products/shaders` (attaches as read-only seed only if valid & matching `backend`, ignoring absence/staleness); attaches supplied `localCache` or `ShaderCacheService::Get().GetDefaultLocalCache()`.

All production call sites adopt `ShaderResources` / `ShaderLocalCache`:
- **`CompileShaderTechnique`** (`ShaderTechnique.h/.cpp`): accepts explicit `ShaderResources` (using `resources.mode`, `resources.products`, `resources.localCache`) instead of hardcoding `localRoot = nullptr` and `products ? PRODUCTS : DEVELOPMENT`.
- **`RegisterScenePass` / `SceneRenderFeature` + `SceneEnvironmentRenderer` / `SceneGiRenderer` / `SceneHighlightRenderer` / `SceneTsaaRenderer`**: propagate `ShaderResources`.
- **`CreateSceneAssetSource` / `SceneAssetSource`**: store `ShaderResources`; check `mode == PRODUCTS`; retain `std::shared_ptr<ShaderLocalCache>` inside async worker `ProgramInput` so async material jobs hit and populate L0 + L1 DDC safely across threads.
- **`ResolveMaterialDefinition` / `MaterialEditorView`**: propagate `ShaderResources`.
- **`EnvironmentRenderFeature` / `ParticleRenderFeature`**: pass their existing `ShaderResources files` directly into `CompileShaderTechnique`.
- **`EditorRenderer::CompileUi`** (`EditorRendererWindows.cpp`): resolve `aurora/adaptor/Ui.slang` (`VSMain` / `FSMain`) via `ShaderResolver` + `shaderResources.localCache` instead of calling raw `IShaderCompiler::Compile`.
- **`UIRenderer::Init`** (`engine/ui/render/src/UIRenderer.cpp`): resolve `ui/UIShader.slang` (`vs_main` / `fs_main` / `fs_round`) via `ShaderResolver` using `ShaderCacheService::Get().GetDefaultLocalCache()` (or optional injected `ShaderResources`) instead of calling raw `IShaderCompiler::Compile`.
- **`EditorRenderer::Init/Shutdown` & `AuroraModule::Init/Start/Shutdown`**: resolve host cache path from `Platform::GetCachePath()` + CLI/env overrides, symmetrically call `ConfigureLocalCache` / `ShutdownLocalCache`, and log concise startup hit/miss stats.
- **`ShaderCookTool`**: optionally attaches `ShaderLocalCache` (from `--ddc <dir>` or `SKY_SHADER_CACHE_DIR`) so cross-platform offline cooking reuses cached bytecode across runs while emitting clean single-platform v10 `PRODUCTS` via batched `ShaderCacheWriter`.

---

## Risks / Trade-offs

- **Two formats vs. one**: Introducing `ShaderLocalCache` (`v1/<platform>-<target>/{meta,artifacts,blobs}/`) alongside `PRODUCTS` (`index.bin` v10 + `blobs/`) adds one focused store class (~300 LOC), but **eliminates** `PRODUCTS` v11 migration churn, global index locking in development, O(N²) rewrites, and cross-process index merge complexity.
- **Filesystem entry count in `ShaderLocalCache`**: Storing 1 `meta` + 1 `artifact` + 1 `blob` per unique shader variant produces ~300–2000 small files on a typical project, well within NTFS/APFS/ext4 sweet spots; optional 2-hex-char fan-out subdirs (`artifacts/ab/<hash>.bin`) or flat per-bucket dirs keep directory lookups fast, and bounded 512 MiB LRU GC prevents unbounded growth.
- **Macro-only header changes without touching root `.slang`**: Because `metaKey` / `codeKey` use `staticClosureHash`, a macro-only include (`#include LOCAL`) keeps the same filename and relies on `depHashes` verification to detect staleness and atomically overwrite the entry. Normal `#include` / `import` changes produce distinct `staticClosureHash` keys so git branch switches stay hot on both branches.
- **Cross-platform toolchains**: Slang can cross-compile SPIR-V and MSL source from any desktop OS, but DXIL still requires Windows DXC libraries and future precompiled `METALLIB` requires macOS Xcode tools; `ShaderTargetEnvironment` + `ProducerIdentity` enforce this cleanly without silent miscompilation.
