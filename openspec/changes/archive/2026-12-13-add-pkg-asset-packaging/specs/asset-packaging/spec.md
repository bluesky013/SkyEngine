## MODIFIED Requirements

### Requirement: Cooked bundles are placed at the platform runtime location

Packaging SHALL place each selected bundle at the location the runtime bundle filesystem reads, and in `pkg` mode SHALL place the same logical `configs/` and `products/` contents inside a single runtime `.pkg` at that same platform bundle root.

#### Scenario: Android bundle in the APK
- **WHEN** an Android package is produced in loose mode
- **THEN** the selected bundles SHALL be readable from the APK's `assets/products/<bundle>/` at runtime

#### Scenario: Desktop bundle next to the launcher
- **WHEN** a desktop/iOS package is produced in loose mode
- **THEN** the selected bundles SHALL exist under `products/<bundle>/` relative to the runtime bundle filesystem root: the iOS app root, macOS `Contents/Resources`, or the non-bundled desktop executable directory

#### Scenario: pkg mode keeps the logical layout
- **WHEN** a package is produced with `assetPackaging: "pkg"`
- **THEN** the runtime `.pkg` at the platform bundle root SHALL expose the same `configs/...` and `products/<bundle>/...` paths at runtime

### Requirement: Package ships a bundles manifest

A package SHALL contain a `products/bundles.json` manifest, written by packaging, listing the included bundles (and the platform / distribution it was built for), and in `pkg` mode the manifest SHALL be an entry inside the runtime container at the same logical path.

#### Scenario: Manifest lists the packaged bundles
- **WHEN** a package is produced
- **THEN** `products/bundles.json` SHALL list exactly the bundles copied into the package

#### Scenario: Manifest inside the container
- **WHEN** a pkg-mode package is produced
- **THEN** the container SHALL contain `products/bundles.json` and it SHALL list exactly the packaged bundles

### Requirement: Runtime mounts exactly the manifest's bundles

The runtime SHALL read `products/bundles.json` through the platform bundle filesystem, add exactly the listed bundles through `AssetManager::AddAssetProductBundle` (no filesystem enumeration), fall back to `common` with a log when the manifest is missing, and work whether the bundle filesystem is the native directory or a read-only `.pkg` container.

#### Scenario: Mount from manifest
- **WHEN** the runtime starts from a package whose `products/bundles.json` lists `["common","tex_hd"]`
- **THEN** it SHALL mount `common` and `tex_hd` (and only those)

#### Scenario: Missing manifest
- **WHEN** `products/bundles.json` is absent
- **THEN** the runtime SHALL log a warning and mount `common` without crashing

#### Scenario: Mount from a pkg container
- **WHEN** the runtime's bundle filesystem is a `.pkg` containing `products/bundles.json`
- **THEN** the runtime SHALL mount the listed bundles exactly as it does for the loose layout
