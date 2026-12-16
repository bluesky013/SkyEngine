## REMOVED Requirements

### Requirement: AssetTool hosts unified offline USD-to-World cooking under SKY_BUILD_USD
**Reason**: Edit-time scene authoring and offline World cooking are now decoupled from OpenUSD; native layered `.world` scenes (with Sublayers and Prefab references) are cooked directly by `Content.Builder`'s `WorldBuilder` across all platforms with zero USD SDK dependency, while `plugins/usd` becomes an optional Interchange export/import plugin.
**Migration**: Replace `.usda` scene cooking with native layered `.world` scenes cooked by `WorldBuilder`; use `SkyUsd.Interchange` via `AssetTool --import-scene` / `--export-scene` for USD file exchange.

## MODIFIED Requirements

### Requirement: Multi-file sublayer filtering and incremental cook fingerprinting

Builders with auxiliary disk inputs (including `WorldBuilder`, `SoftBodyBuilder`, and `NaviMeshBuilder`) SHALL implement `IsPrimarySource` (where auxiliary files share an extension) and `CollectAdditionalInputFiles` so `AssetDataBase` skips auxiliary sublayers/prefabs as standalone products and `CookCache` fingerprints all transitively referenced source files (including every local sublayer and every referenced `.prefab.world`) to invalidate cached products whenever any auxiliary input changes or becomes unreadable.

#### Scenario: Editing a sublayer or referenced Prefab invalidates the dependent World cook key
- **WHEN** `assets/levels/town.world` references `layers/town/base.layer.world` and `prefabs/lamp.prefab.world`, and either auxiliary file is modified on disk
- **THEN** `AssetDataBase::Load` SHALL register only `town.world` as a standalone `World` source asset
- **AND** `WorldBuilder::CollectAdditionalInputFiles` SHALL report both auxiliary paths so `CookCache` computes a new `CookKey` and re-cooks `town.world`

### Requirement: Strict USD World compilation fails closed on missing schemas or unresolved references

Compiling a composed native layered `SceneStage` to `WorldAssetData` (via `CompileSceneStageToWorld` and `WorldBuilder::Request`) SHALL fail explicitly with diagnostic messages when encountering unregistered components, unregistered World subsystem configs, cyclic sublayer or Prefab references, duplicate prim UUIDs, out-of-range narrow integers, unregistered enum tokens, cyclic parent references, or non-empty asset references that cannot be resolved.

#### Scenario: Unknown component, cyclic Prefab, or missing asset reference aborts cook
- **WHEN** a layered `.world` scene declares an unregistered component, introduces a cyclic Prefab reference, or references a missing mesh/material path
- **THEN** `CompileSceneStageToWorld` and `WorldBuilder::Request` SHALL return an explicit failure without publishing a partial or silently stripped `World` product

## ADDED Requirements

### Requirement: AssetTool supports plugin-backed scene export and import without linking OpenUSD

`AssetTool` SHALL expose `--export-scene <scene.world> --format <id> --output <path>` (with `--flatten`, `--no-meshes`, `--no-materials` flags) and `--import-scene <input> --format <id> --output <scene.world>` dispatched through `SceneInterchangeRegistry`. When `SKY_BUILD_USD=ON`, `AssetTool` SHALL load `SkyUsd.Metadata` and `SkyUsd.Interchange` (validating the compiled SDK manifest once per process and preserving third-party licenses in distribution packages) to provide `format=usd`; when `SKY_BUILD_USD=OFF`, `AssetTool` SHALL continue cooking all native `.world` scenes and SHALL return an explicit error only if a `usd` export/import command is invoked.

#### Scenario: AssetTool cooks native scenes without USD and exports USD when SkyUsd.Interchange is enabled
- **WHEN** `AssetTool --cook-all` runs with `SKY_BUILD_USD=OFF` on a project containing layered `.world` scenes and Prefabs
- **THEN** all `World` products SHALL cook cleanly without loading any `SkyUsd.*` module
- **AND** when `SKY_BUILD_USD=ON` and `AssetTool --export-scene` runs with `--format usd`, `SkyUsd.Interchange` SHALL write standard `.usda`/`.usd` output without `AssetTool` linking `3rdParty::usd`
