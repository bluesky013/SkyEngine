## ADDED Requirements

### Requirement: AssetTool hosts unified offline USD-to-World cooking under SKY_BUILD_USD

When `SKY_BUILD_USD` is enabled on a supported desktop Develop host, `AssetTool` SHALL load `SkyUsd.Metadata` and `SkyUsd.Builder` so `AssetTool --cook-all` and `python/package_project.py` cook `.usda`/`.usd` scenes directly into standard binary `WorldAssetData` products alongside all other project assets. Each process SHALL initialize OpenUSD SDK resources once via `SkyUsd.Metadata` from the staged SDK deployment matching the compiled manifest, and distribution packages SHALL preserve pinned third-party licenses.

#### Scenario: Unified packaging cooks USD scenes without an Editor export path
- **WHEN** `AssetTool --cook-all` runs on a project containing `.usda` scenes
- **THEN** `UsdSceneBuilder` SHALL produce standard binary `World` products with resolved asset dependencies recorded in the product index
- **AND** `SKY_BUILD_USD=OFF` builds and game runtime configurations SHALL exclude all `SkyUsd.*` modules

### Requirement: Multi-file sublayer filtering and incremental cook fingerprinting

`AssetBuilder` SHALL expose `IsPrimarySource` and `CollectAdditionalInputFiles` hooks consumed by `AssetDataBase` and `AssetBuilderManager`. `UsdSceneBuilder` SHALL exclude USD sublayer files from standalone `World` source registration during scans and SHALL report all non-root local sublayers so `PrepareRequest` folds their file content hashes into `inputFingerprint` and stale-publication guards.

#### Scenario: Editing only a sublayer invalidates the parent scene build fingerprint
- **WHEN** a project contains `assets/level.usda` referencing `assets/layers/level/base.usda` and `assets/layers/level/agent.usda`
- **THEN** `AssetDataBase::Load` SHALL register only `level.usda` as a `World` source asset
- **AND** modifying only `agent.usda` SHALL change `PrepareRequest`'s `inputFingerprint` for `level.usda`

### Requirement: Strict USD World compilation fails closed on missing schemas or unresolved references

Compiling a composed USD stage to `WorldAssetData` SHALL fail explicitly with diagnostic messages when encountering unregistered `sky:comp:*` components, unregistered `sky:cfg:*` World subsystem configs, out-of-range narrow integers, unregistered enum tokens, cyclic parent references, or non-empty asset references that cannot be resolved.

#### Scenario: Unknown component or missing asset reference aborts cook
- **WHEN** a `.usda` scene declares an unregistered component or references a missing mesh/material path
- **THEN** `CompileUsdStageToWorld` and `UsdSceneBuilder::Request` SHALL return a failure status without publishing a partial or silently stripped `World` product
