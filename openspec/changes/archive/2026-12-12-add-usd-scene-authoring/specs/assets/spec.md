## ADDED Requirements

### Requirement: Edit-time OpenUSD authoring is strictly isolated from runtime binary world loading

Edit-time scene sources SHALL use standard OpenUSD `.usda` or `.usd` files under project `assets/`, while runtime worlds SHALL load only cooked binary `WorldAssetData` products through `AssetManager` in `ProductsOnly` mode. Game runtime manifests (`modules_game.json`), product audit hosts (`modules_asset_audit.json`), and runtime product payloads SHALL neither link nor load `SkyUsd.*` modules or the OpenUSD SDK.

#### Scenario: Layered edit-time USD cooks to zero-USD runtime binary World
- **WHEN** a layered `.usda` scene is cooked into a binary `World` product and the source catalog is detached
- **THEN** runtime `ProductsOnly` loading SHALL instantiate the composed `World` by UUID without accessing `.usda` files or loading the USD SDK

### Requirement: Assembly Root and Base Sublayer layout enables conflict-free multi-user and multi-agent collaboration

Newly created USD scenes SHALL default to an Assembly Root (`<scene>.usda`) containing only stage metadata and `subLayers` (starting with `layers/<stem>/base.usda`), with the active edit target defaulting to the strongest sublayer rather than the root layer so stronger collaborator or AI agent sublayers override weaker layers via OpenUSD LIVRPS without root shadowing. Sublayers SHALL carry `customLayerData { string skyRole = "sublayer" }` or reside under a `layers/` / `*.layer.usda` convention.

#### Scenario: Collaborator and agent sublayers override base opinions cleanly
- **WHEN** a user authors base scene content in `layers/<stem>/base.usda` and an external user or AI agent writes sparse overrides in a stronger sublayer
- **THEN** stage composition SHALL resolve the stronger sublayer's opinions without mutating the base layer
- **AND** clearing an opinion in the stronger sublayer SHALL remove the empty property spec, prune empty `over` ancestors, and reveal the base opinion

### Requirement: Stable cross-layer prim identity and non-mutating external USD loading

Sdf prim paths SHALL remain stable across display renames by authoring `custom string sky:displayName` so collaborator `over` specs never break. Prims lacking `custom string sky:uuid` SHALL receive deterministic SHA-256 derived UUIDs from their canonical prim path without mutating or dirtying external `.usda` files on open.

#### Scenario: Opening external USD files produces deterministic identity without dirtying disk state
- **WHEN** an external `.usda` file without `sky:uuid` attributes is opened independently by multiple users or tools
- **THEN** every open SHALL derive identical UUIDs for the same prim paths and leave the stage clean (`IsDirty() == false`)

### Requirement: Readable reflected component and World subsystem schema without renderer coupling

Standard OpenUSD schemas (`UsdGeomXformable`, `UsdGeomCamera`, `UsdLuxDistantLight`) and generic persistent reflected components (`sky:comp:<ComponentName>:*`) plus World subsystem configs (`/__SkyWorldConfig` `sky:cfg:<SubSystemName>:*`) SHALL share one unified `UsdComponentAdapterRegistry` and `UsdReflectionBridge` without linking renderer/Aurora libraries into `plugins/usd`. Reflected values SHALL round-trip symmetrically for scalars, range-checked narrow integers, symbolic enum names (whitelist-validated), recursive nested structs, readable relative asset paths (`@...@`), native OpenUSD `VtArray` sequences (scalar, math, narrow-int, enum, `Color`, `Name`, and `Uuid` `asset[]`), and composite/struct sequences (`:count` + `:i0:*` with prefix clearing and dense element writes so cross-layer shrinks never leak weaker fields) within bounded nesting depth and element limits.

#### Scenario: Multi-component actor, symbolic enum, and composite sequences round-trip cleanly
- **WHEN** an actor carries both `CameraComponent` and `DirectLightComponent` alongside reflected components with nested structs, `Uuid`/enum/narrow-int arrays, or struct sequences overridden and shrunk in a stronger sublayer
- **THEN** exporting to `.usda` and compiling back to `WorldAssetData` SHALL preserve every component and composed sequence value without prim-type, attribute-name, or stale-field collision
- **AND** unsupported reflected field types (such as associative maps or raw pointers), out-of-range narrow integers, and unregistered enum tokens SHALL fail explicitly instead of being silently dropped
