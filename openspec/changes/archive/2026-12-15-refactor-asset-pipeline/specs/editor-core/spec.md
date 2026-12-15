## MODIFIED Requirements

### Requirement: Cook targets from platform preset bundles
Editor cook target queries SHALL resolve each target name to its output product bundle via `CookConfig::ResolveBundleForTarget(target)` rather than assuming target names equal bundle names.

#### Scenario: Target maps cleanly to its configured output bundle
- **WHEN** `CookConfig` maps target `"windows"` to bundle `"tex_pc"`
- **THEN** editor cook queries resolve `"tex_pc"` when checking or cooking that target

### Requirement: Per-target cook state
`EditorAssetCatalog::GetTargetInfos` SHALL resolve `bundle = cookCfg.ResolveBundleForTarget(target)` before querying `AssetManager::HasProduct(uuid, bundle)`.

#### Scenario: Product readiness checks the resolved bundle
- **WHEN** a texture product exists in bundle `"tex_pc"` for target `"windows"`
- **THEN** `GetTargetInfos` queries `HasProduct(uuid, "tex_pc")` and reports the product as present
