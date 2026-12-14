## MODIFIED Requirements

### Requirement: Runtime mounts exactly the manifest's bundles
Shipped runtimes SHALL mount every product bundle listed in `bundles.json` through the unified `AssetProductBundle` implementation backed by either loose files or a mounted `PackageFileSystem`.

#### Scenario: Unified AssetProductBundle mounts loose and packaged bundles identically
- **WHEN** the runtime mounts bundles declared in `bundles.json`
- **THEN** both loose and `.pkg`-backed bundles mount as `AssetProductBundle` instances reading binary `SPDI v1` `product.idx`

### Requirement: Packaging ships cooked products, not source assets
`python/package_project.py` SHALL forward explicit `--bundles` to `AssetTool --cook-all` (preserving unrelated bundles in `products/` when cooking a subset), audit package dependency closures via `AssetTool --audit-products`, prune staged `.bin` files and binary `SPDI v1` `product.idx` entries (with bounds-checked string offsets) to the audited `asset-closure.json`, and remove `asset-closure.json` from the final shipped package.

#### Scenario: Staged package ships only closure-pruned products and binary product.idx
- **WHEN** `package_project.py` packages a project containing unused cooked products
- **THEN** unreferenced `.bin` files and their `product.idx` entries are pruned from the staged package and `asset-closure.json` is deleted before finalizing

### Requirement: Configurable bundle id, signing, and IDE project generation
Export project generation SHALL support multi-ABI Android `abiFilters` (`{{ANDROID_ABIS_GROOVY}}`), read Android signing passwords exclusively from environment variables (`SKY_ANDROID_STORE_PASSWORD`, `SKY_ANDROID_KEY_PASSWORD`) without writing plaintext passwords into generated `build.gradle`, and include a default `windows` export preset in `engine/templates/game/export_presets.json`.

#### Scenario: Generated Android build.gradle contains multi-ABI config and zero plaintext passwords
- **WHEN** an Android release project is generated with multiple ABIs and signing configuration
- **THEN** `build.gradle` configures all requested `abiFilters` and references `System.getenv("SKY_ANDROID_STORE_PASSWORD")` / `System.getenv("SKY_ANDROID_KEY_PASSWORD")`
