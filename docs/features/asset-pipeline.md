---
title: "Asset Pipeline"
description: "Source identities, the mounted source namespace, product bundles, loading, cook configuration and the dependency graph."
module: "framework"
updated: "2026-10-27"
---

## Overview

The asset pipeline separates **source assets** (authoring files) from **product assets** (cooked outputs). References to
assets are always `Uuid`; the pipeline resolves a stable identity once, cooks sources into per-platform products, and
loads only products at runtime and in the editor.

Two planes participate:

- **Authoring plane** (`AssetDataBase`): source catalog, manifests, mutation, build entry. Editor/build only.
- **Loading plane** (`AssetManager`): product bundles, product index, deserialization. Editor and runtime.

The loader never reads source data; it only queries a narrow source-catalog interface to decide whether to cook.

## Source identity: `assets.jsonl`

Each physical source directory (per mount) carries an `assets.jsonl` manifest committed to version control:

```jsonl
{"file":"rock.png","id":"3f9a1c2e-4b8d-4a11-a1b2-2f6e9c0d8e77","cook":{"targets":["pc_bc"]}}
{"file":"wood.png","id":"0a1b2c3d-4e5f-6789-abcd-ef0123456789"}
```

- JSON Lines: one JSON object per line, sorted by `file`, UTF-8 / LF. One object per line keeps merges line-based.
- `file` is the directory-scoped key; `id` is the stable `Uuid`; `cook` is the optional asset cook block.
- `AssetDataBase::RegisterAsset` resolves the UUID from the manifest (a hit wins), seeds a legacy value when
  migrating, or generates `Uuid::Create()` for a new asset. Source files with no manifest entry get a fresh identity.
- `AssetIndexFile` / `AssetIndexFileCache` implement parse/serialize, atomic save (temp + rename) and a parsed cache.

## Mounted source namespace

Source roots are ordered mounts composed in a `MultiFileSystem`:

- **workspace** (writable) is mounted first; **engine** (read-only) second; custom/pak/DLC add more.
- The asset key is a single logical `FilePath path`; earlier mounts shadow later ones.
- Manifests are per physical directory per mount; resolving a logical path reads the owning mount's manifest.

## Asset type identity

The type is a single `AssetTypeId` string shared by the builder registry, the handler registry and the product header.

- Source side: `AssetDataBase::QueryType(ext)` derives the type from the file extension via `AssetBuilderManager`.
- Product side: the product header records the type; the loader selects the handler by it.
- No `category` is persisted on the source record.

## Product bundles and layout

```
<workspace>/
|-- assets/                     # source tree (mounts; each dir has assets.jsonl)
`-- products/
    |-- common/                 # cross-platform bundle
    |   |-- product.index       # JSON Lines {"path","id"}
    |   `-- 3f/3f9a1c2e-....bin
    `-- tex_pc/                 # platform bundle
        |-- product.index
        `-- ...
```

- Product payloads are `<uuid[0:2]>/<uuid>.bin`, keyed by UUID; the header carries type, dependencies and codec.
- `AssetIndexFile` (keyed on `path`) maps a canonical logical path (`/` separators) to a UUID. It is platform-independent; only bundle
  membership varies by preset.

## Two-level path resolution

`AssetManager::LoadAssetFromPath` resolves a path to a UUID:

1. **Product index** (level 1, shipped): merged across all added bundles.
2. **Source catalog** (`ISourceCatalog`, level 2, editor only): `ResolvePath` / `Exists` / `GetType` / `GetTarget` /
   `GetSourcePath`, backed by `AssetDataBase`; the runtime injects an empty catalog.

## Loading and on-demand cook

`AssetManager::LoadAsset(uuid)`:

1. **Product exists** -> deserialize on the asset thread pool, loading dependencies first.
2. **Product missing + source exists** (editor) -> create the typed asset, return it in **LOADING**, and schedule an
   in-process cook on a dedicated cook pool (coalesced per UUID). On success the asset becomes **LOADED**; on failure it
   becomes **FAILED** and a later load re-attempts.
3. **Product missing + no source / runtime** -> hard error.

The wait handle (a future) is established before the cook is scheduled so `BlockUntilLoaded` unblocks on
LOADED/FAILED. `BlockUntilLoaded` must not be called from the executor's loader or cook pool threads.

## Cook configuration

`CookConfig` resolves the effective target for an asset:

- Project-level `configs/asset_cook.jsonc` (JSONC): `platforms` (platform -> target), `targets`
  (target -> bundle + per-kind settings), and `distributions` (export-preset name -> bundles) for packaging.
  Quality tiers use **distinct bundle names** (e.g. `tex_low` vs `tex_hd`) so a shipped package never mixes tiers
  under one asset uuid (the runtime resolves an asset from the first bundle that has it).
- Asset-level `cook` block in `assets.jsonl`: `targets`, per-kind overrides and a free-form `user` block.
- Effective target = asset override x project preset x current platform, defaulting to the primary bundle `common`.

## Dependency graph

`IAssetDependencyProvider` exposes forward `Dependencies`, reverse `Dependents` (by inversion) and full-graph
iteration. `AssetDependencyGraph` is the concrete store. Forward edges come from product headers at runtime and from
`AssetSourceInfo::dependencies` in the editor; dependencies are not stored in `assets.jsonl` or `product.index`.

## World asset roots and package audit

A World lists its shipped asset roots explicitly in `assetRoots`:

```json
{"actors": [], "assetRoots": [
  {"uuid": "...", "type": "AuroraMesh"},
  {"uuid": "...", "type": "AuroraSkin"},
  {"uuid": "...", "type": "AuroraSkeleton"},
  {"uuid": "...", "type": "AnimationGraph"}
]}
```

- `package_project.py` collects these roots (plus ordinary asset references) and writes
  `products/asset-roots.json` next to the bundles. A World without `assetRoots` is a legacy format: re-save it
  instead of inferring Mesh -> Skin/Skeleton edges.
- `AssetTool --audit-products <asset-roots.json>` loads only the staged products and verifies the full dependency
  closure (mesh, skin, skeleton, clip, graph, material, image) without sources or a cook. Type mismatches, corrupt
  product payloads, missing dependencies and unknown bundles fail the audit.
- The audit and cook invocations accept script-style arguments (`--group value`, no program name); `AssetTool`
  pads the cxxopts program slot when the first argument already starts with `-`.

## Generated products and checked publication

The source catalog records generated products with stable source-local keys, UUIDs, types and their owner source.
Recook and source moves preserve matching identities; copies allocate independent identities. Child dependencies
retain the child UUID while cook requests resolve the actual source owner. Requests for children of one source
coalesce per target, and each waiter fails if its requested product was removed or not produced.

Runtime products use only `<bundle>/<uuid[0:2]>/<uuid>.bin`. A 40-byte prefix stores magic `0x44525053` (SPRD),
version `1`, UUID, exact body length and FNV-1a64 body checksum. The body contains type, UUID dependencies,
optional codec, typed header and bulk bytes. Loading and inspection reject invalid version, identity, length
or checksum before accepting content.

`SaveAsset` and `SaveProducts` return `ProductStatus`. All batch inputs are encoded/validated and all temporary
files are written, flushed and read back before atomic per-file replacement. Failure before replacement leaves
destinations untouched. A partial replacement or index failure invalidates the affected batch and propagates
failure through cook/package; it does not promise restoration of the previous complete batch. Checked cleanup
errors remain failures. No runtime ProductGroup, owner manifest or generation directory is used.

A later load after a successful save creates a fresh immutable object with `GetInstanceId()` / `GetRevision()`.
Retained objects keep their active CPU data and already-bound bulk stream/bytes. Bulk reads do not reopen the UUID
path to select a newer file. Existing GPU leases/pins still determine submitted resource retirement.
`LoadAsset(..., AssetLoadPolicy::ProductsOnly)` never starts cook; `InspectProduct` returns checked type,
dependencies, formatVersion, checksum and payload without loading dependencies or mutating the asset cache.

This first-release change deliberately removes product-format compatibility. Clear old `groups`/`.groups` and
headerless cook output, then recook/package all required bundles; no dual reader, fallback or automatic migration
is provided. Stable source UUIDs and generated child identities remain authoring contracts. Format migration
will be considered separately after the first formal release. See `simplify-asset-product-storage` for the
current contract; it supersedes the product-group portions of `refactor-asset-product-transactions`.

## Async execution

`AssetExecutor` owns two `sky::ThreadPool` instances: the **loader pool** for deserialization and the **cook pool** for
in-process cooking, so a cook never occupies a loader worker. `Asset::AsyncTask` is a task node plus a future.
`Framework`'s public headers no longer expose taskflow.

## Source-asset mutation

`AssetDataBase` provides framework mutation APIs (editor UI wiring is deferred):

- `MoveAsset(from, to)` keeps the UUID and relocates the manifest entry.
- `DuplicateAsset(from, to)` copies the file and assigns a new UUID.
- `RemoveAsset(id)` removes the file's manifest entry and identity; products are reclaimed by a later build.

## Runtime product index

At runtime the only lookup table is the per-bundle **`product.index`** (JSON Lines `{"path","id"}`); the source
tree, manifests and `assets.db` are absent.

- **Register bundles**: `AssetManager::AddAssetProductBundle(new HashedAssetBundle(bundleFs, bundleKey))`
  (e.g. `GameApplication` for the `common` bundle). Adding a bundle reads its `product.index` into the
  in-memory `productPathMap[canonicalPath] = uuid`; `RefreshProductIndex()` rebuilds it across all bundles.
- **Product paths**: `<bundleFs>/<uuid[0:2]>/<uuid>.bin`; each file carries the checked version/UUID/length/checksum envelope.
- **By path**: `LoadAssetFromPath(path)` -> `MakeCanonicalPath(path)` -> `productPathMap` -> `LoadAsset(uuid)`.
- **By UUID**: `LoadAsset(uuid)` validates the flat product envelope, then deserializes the typed header and binds its bulk bytes
  (with optional per-product decompression via `CompressionManager`).
- Runtime sets **no source catalog**, so there is no path fallback beyond `product.index`; a miss fails.
- Single-file packaging (`PackageAssetBundle`, `.pak`) is a stub.

## Source identity and legacy migration

Source identity lives in the per-directory **manifest** (`assets.jsonl`, JSON Lines `{"file","id"[,"cook"]}`,
sorted, committed). `assets.db` is a regenerable dev cache and an optional cross-check, never the source of truth.

Because the old identity was derived from `(bundle, path)`, the migration **reproduces the legacy UUID exactly**:

```cpp
// legacy: Uuid::CreateWithSeed(HashCombine32(bundle, Fnv1a32(path)))
// legacy SourceAssetBundle ordinals: INVALID=0, ENGINE=1, WORKSPACE=2
uint32_t hash = 0;
HashCombine32(hash, bundle);          // mount -> legacy role (engine -> ENGINE, else WORKSPACE)
HashCombine32(hash, Fnv1a32(path));
uuid = Uuid::CreateWithSeed(hash);
```

- `AssetDataBase::MigrateLegacyIdentity()` scans every mount (builder-known extensions **plus `.world`**) and seeds
  each directory manifest with the legacy UUID. Existing manifest entries and `assets.db` rows win, so it is
  **idempotent**; only directories containing assets get a manifest.
- Entry point: `AssetTool --project <dir> --engine <dir> --migrate` (one-shot, then exits).
- **Rollback**: delete the manifests; path-derived identity (`CalculateUuidByPath`) resumes.

## Streaming product fields

Image products are schema v3. `ImageAssetData` carries `fallbackMip` and `fallbackBytes`, chosen by the cook from the
block-aware mip tail (1/16 byte fraction, 64-texel minimum extent); v2 products require a recook. Mesh products are
schema v7 and carry per-submesh `uvArea`, `localSurfaceArea` and `densityValid` for projected texel-density selection;
v6 products require a recook. Runtime prefers the cooked fallback metadata and derives it only when the fields are
zero.

## Key types

| Type | Role |
|---|---|
| `AssetDataBase` | Source catalog, manifests, mutation, build entry |
| `ISourceCatalog` | Narrow editor-side query interface used by the loader |
| `AssetIndexFile` / `AssetIndexFileCache` | Generic keyed JSON-Lines index file + parsed cache (backs `assets.jsonl` and `product.index`) |
| `AssetManager` | Product bundles, product index, loading |
| `CookConfig` | Project + asset cook target resolution |
| `AssetDependencyGraph` | Forward/reverse dependency queries |
| `AssetExecutor` | Loader/cook thread pools |

## Packaging

A shipped game package contains the **cooked product bundles** for the target platform (`product.index` +
`<uuid>.bin` payloads, under `common/` and `tex_*`/platform bundles) plus the engine and game modules. It does
**not** contain the raw `assets/` source files, and the runtime has no source catalog: it resolves every asset
from product bundles only. Packaging therefore runs the cook for the project's sources with that platform's
`CookConfig` target and ships the resulting bundle. Running from a project directory (`--project <dir>`) reads
`assets/` and cooks on demand in the editor — that is a development convenience, not the shipping layout.

A package ships only the **distribution's** selected bundles (export preset `bundles`, else the cook config's
`distributions` entry): `python/package_project.py` runs the headless cook (`AssetTool --cook-all --platform <p>`),
stages the bundles under `products/` (Android → APK `assets/products/`; desktop/iOS → next to the launcher), and
writes a `products/bundles.json` manifest. The runtime reads that manifest (`GameApplication`) and mounts exactly
the listed bundles, falling back to `common` when it is absent.

### Packed runtime (`assetPackaging: pkg`)

An export preset may set `assetPackaging: "pkg"` to ship the staged `configs/` and `products/` as read-only
`resourceNNN.pkg` volumes instead of loose files. Packaging packs in canonical path order and splits volumes at
`assetPackagingVolumeBytes` (0 = a single volume): a file never spans volumes, and a file larger than the limit gets
its own volume. `resource.meta` (JSON) at the bundle root lists `formatVersion`, `packageId`, `volumeCount`, and the
volumes; it is the fixed-path discovery entry (needed on Android, where directory enumeration is unavailable).
`Platform::GetBundleFileSystem()` reads `resource.meta` (and optional `shader.meta`) and mounts all volumes into one
O(1) `PackageFileSystem` index, so the runtime keeps using the same logical paths and `product.index` lookups. Only
non-development builds are packed; `--project`/`SKY_DEVELOP` stay loose. On Android the volumes stay in `assets/` (not
`lib/<abi>/`) and Gradle disables compression for `pkg`/`meta` so `AAsset` random access works; HarmonyOS mounts them
from `resources/rawfile/`. Packing itself is platform-independent. On Linux `Aurora.Cook` runs material/lodgroup/skeleton,
mesh (assimp + meshoptimizer), and image cookers; Linux image cook uses ASTC (`tex_mobile`), while BC7 via `ispc_texcomp`
is not built on Linux yet.

`shaderCachePackaging` controls where the cooked shader products go: `embedded` (default) keeps
`products/shaders/` in the resource volumes; `separate` emits a second group `shader.meta` + `shaderNNN.pkg` and
excludes `products/shaders/` from the resource group. Both groups use the same `assetPackagingVolumeBytes` limit and
are mounted together, so the shader cache can be replaced or shipped independently of the asset volumes.

## Limitations

- `assets.db` is rebuilt by scanning every mount for builder-known extensions plus `.world`; engine assets
  without a committed manifest fall back to path-derived identity.
- Out-of-process cooking is wired (the `AssetTool` background worker) and the asset-browser frontend triggers cooks,
  including batch (`Cook All Sources`). The packaging tool also runs a headless batch cook (`AssetTool --cook-all`).
