## MODIFIED Requirements

### Requirement: Edit-time OpenUSD authoring is strictly isolated from runtime binary world loading

Edit-time scene authoring SHALL be decoupled from the OpenUSD SDK and SHALL use SkyEngine's native OpenUSD-inspired layered `.world` JSON format (`skySceneVersion: 1`) under project `assets/`, while runtime worlds SHALL load only cooked binary `WorldAssetData` products through `AssetManager` in `ProductsOnly` mode. Neither core editing (`Content.Assets.Static`, `Content.Builder`, `Content.Editor`, `SandboxModule`) nor game runtime manifests (`modules_game.json`), product audit hosts (`modules_asset_audit.json`), or runtime product payloads SHALL require linking or loading `SkyUsd.*` modules or the OpenUSD SDK.

#### Scenario: Native layered scene edits and cooks to zero-USD runtime binary World even with SKY_BUILD_USD=OFF
- **WHEN** a project is authored and cooked into a binary `World` product with `SKY_BUILD_USD=OFF` (including on Linux) and the source catalog is detached
- **THEN** authoring and offline cooking SHALL succeed without OpenUSD SDK binaries or `SkyUsd.*` modules
- **AND** runtime `ProductsOnly` loading SHALL instantiate the composed `World` by UUID from the binary product

### Requirement: Assembly Root and Base Sublayer layout enables conflict-free multi-user and multi-agent collaboration

Newly created layered `.world` scenes SHALL default to an Assembly Root (`<scene>.world`, `role: "assembly"`) containing only stage metadata and `subLayers` (starting with `layers/<stem>/base.layer.world`), with the active edit target defaulting to the strongest non-muted sublayer rather than the root layer so stronger collaborator or AI agent sublayers override weaker layers via LIVRPS without root shadowing. Sublayers SHALL carry `"role": "sublayer"` or reside under a `layers/` / `*.layer.world` convention, and layer stacks SHALL support sublayer reordering, muting, and removal.

#### Scenario: Collaborator and agent sublayers override base opinions cleanly
- **WHEN** a user authors base scene content in `layers/<stem>/base.layer.world` and an external user or AI agent writes sparse overrides in a stronger sublayer
- **THEN** `SceneStage` composition SHALL resolve the stronger sublayer's opinions without mutating the base layer
- **AND** clearing an opinion in the stronger sublayer SHALL remove the property spec, prune empty `over` ancestors, and reveal the base opinion

### Requirement: Stable cross-layer prim identity and non-mutating external USD loading

Canonical prim paths SHALL remain stable across display renames by authoring `displayName` without changing the prim path so collaborator and prefab `over` specs never break. Prims lacking an explicit local `uuid` (including imported scenes and descendants expanded from referenced Prefabs) SHALL receive deterministic SHA-256 derived UUIDs from their canonical composed prim path without mutating or dirtying files on open, ensuring multiple instances of the same Prefab never collide on UUID.

#### Scenario: Multiple instances of one Prefab yield collision-free deterministic UUIDs
- **WHEN** a scene references the same `*.prefab.world` under two sibling prim paths `/World/Lamp_A` and `/World/Lamp_B`
- **THEN** each instance root and every expanded descendant prim SHALL resolve to a distinct deterministic UUID across reloads
- **AND** opening the scene SHALL leave all layers clean (`IsDirty() == false`)

### Requirement: Readable reflected component and World subsystem schema without renderer coupling

Native layered scenes SHALL map all persistent reflected components (`components.<ComponentName>`) and World subsystem configs (`worldConfig.<SubSystemName>`) through one shared `SceneReflection` codec in `Content.Assets.Static` without linking renderer/Aurora libraries or OpenUSD. Reflected values SHALL round-trip symmetrically for scalars, range-checked narrow integers, whitelist-validated symbolic enum names, recursive nested structs (merging sparse field overrides across layers), readable relative asset paths (`{"$asset": "..."}`), and native JSON sequences (atomic layer replacement preventing stale-field leaks on shrink) within bounded nesting depth and element limits.

#### Scenario: Reflected components, nested structs, and sequences compose cleanly across layers
- **WHEN** a prim carries reflected components with nested structs, `Uuid`/enum/narrow-int arrays, or struct sequences overridden and shrunk in a stronger sublayer or on a Prefab instance
- **THEN** composing and compiling to `WorldAssetData` SHALL preserve every component and composed value without stale-field collision
- **AND** unsupported reflected field types (such as associative maps or raw pointers), out-of-range narrow integers, and unregistered enum tokens SHALL fail explicitly instead of being silently dropped

## ADDED Requirements

### Requirement: Native Prefab references compose under LIVRPS with per-instance sparse overrides

`SceneStage` SHALL support `*.prefab.world` (`role: "prefab"`) assets composed onto prims via ordered `references` (`{ "asset": "<relative-path>", "primPath": "<optional-target>" }`), including nested Prefabs up to a bounded depth with explicit fail-closed cycle detection. Opinions authored in the referencing scene's local layer stack (including sparse transform channels, component fields, component suppression `present: false`, and child deactivation `active: false`) SHALL override referenced Prefab opinions without mutating the Prefab file, and clearing an opinion SHALL reveal the Prefab baseline.

#### Scenario: Prefab instance overrides a nested child field and reverts via ClearOpinion
- **WHEN** `/World/Lamp_01` references `prefabs/street_lamp.prefab.world` (defining `/Lamp/Bulb`) and the scene's active layer authors a sparse override on `/World/Lamp_01/Bulb`
- **THEN** `SceneStage` composition and compiled `WorldAssetData` SHALL reflect the overridden value on `/World/Lamp_01/Bulb` while leaving `prefabs/street_lamp.prefab.world` and sibling instances unchanged
- **AND** clearing that opinion in the active layer SHALL restore the Prefab's original value

### Requirement: Pluggable SceneInterchangeRegistry and standard OpenUSD export/import plugin

`Content.Assets.Static` SHALL expose a cross-DLL `SceneInterchangeRegistry` (`Singleton<SceneInterchangeRegistry>`) for pluggable scene exporters and importers without engine-to-plugin dependencies. When `SKY_BUILD_USD=ON`, `SkyUsd.Interchange` SHALL register an OpenUSD exporter capable of writing any native `SceneStage` directly to standard `.usda`/`.usd` in both **Layered** mode (preserving Assembly Root, Sublayers, References/Prefabs, and sparse `over` specs) and **Flattened** mode, mapping `TransformComponent` (`UsdGeomXformable`), `CameraComponent` (`UsdGeomCamera`), `DirectLightComponent` (`UsdLuxDistantLight`), `PointLightComponent` (`UsdLuxSphereLight`), `SpotLightComponent` (`UsdLuxSphereLight` + `UsdLuxShapingAPI`), `StaticMeshComponent` (`UsdGeomMesh` + `UsdGeomSubset` + `UsdShadeMaterialBindingAPI`), `SkeletalMeshComponent` (`UsdSkelRoot` + `UsdSkelBindingAPI`), and `Aurora` materials (`UsdShadeMaterial` + `UsdPreviewSurface` + `UsdUVTexture`) alongside lossless `sky:comp:*` / `sky:cfg:*` attributes. `SkyUsd.Interchange` SHALL also register an OpenUSD importer that converts external `.usda`/`.usd` files into native layered `.world` scenes.

#### Scenario: Layered native scene with meshes, materials, lights, and Prefabs exports directly to DCC-readable OpenUSD
- **WHEN** a native layered `.world` scene referencing a `.prefab.world` and actors with `StaticMeshComponent`, `MaterialInstance`, `CameraComponent`, and `PointLightComponent` is exported via `SceneInterchangeRegistry` (`format="usd"`)
- **THEN** Layered export SHALL produce valid OpenUSD Assembly Root, sublayer, and referenced prefab `.usda` files containing standard `UsdGeomMesh`, `UsdShadeMaterial` (`UsdPreviewSurface`), `UsdGeomCamera`, and `UsdLuxSphereLight` prims plus `sky:comp:*` metadata
- **AND** Flattened export SHALL produce a single self-contained `.usda`/`.usd` file preserving the composed hierarchy and geometry/material bindings
