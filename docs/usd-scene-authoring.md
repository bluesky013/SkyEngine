# SkyEngine OpenUSD Scene Authoring & Multi-Agent Collaboration Contract

## Architecture

- **Edit time**: Standard OpenUSD (`.usda` / `.usd`) files under `<project>/assets/` backed by `plugins/usd`:
  - `SkyUsd.Core`: Pure OpenUSD stage wrapper (Assembly Root + Sublayers, atomic saves, cross-layer prim operations, `UsdNotice` observation, SHA-256 deterministic prim UUIDs). No Aurora or Framework dependencies.
  - `SkyUsd.Builder`: Generic `SerializationContext` reflection bridge (`UsdReflectionBridge`), unified `UsdComponentAdapterRegistry`, strict `WorldAssetData` compiler (`UsdWorldCompiler`), and `UsdSceneBuilder` loaded by `AssetTool` and `SandboxEditor` (gated by `SKY_BUILD_USD`).
  - `SkyUsd.Editor`: Thin `SceneDocument` implementation (`UsdSceneDocument`) with layer-bound Undo/Redo and PIE isolation.
- **Runtime**: 100% zero-USD binary `WorldAssetData` cooked offline by `AssetTool --cook-all` and loaded in `ProductsOnly` mode by `GameApplication` (`configs/modules_game.json` never loads `SkyUsd.*`).

## Assembly Root + Sublayer Layout (LIVRPS)

In OpenUSD, the root layer is strictly stronger than every sublayer. To prevent root opinions from shadowing collaborator or AI agent sublayers, every SkyEngine USD scene uses an **Assembly Root + Base Sublayer** layout:

```text
assets/levels/
  town.usda                          # Assembly root (defaultPrim = "World", subLayers only — do not author prim opinions here)
  layers/town/
    base.usda                        # Base scene layer (weakest; default initial edit target)
    alice.usda                       # Human user work sublayer (stronger than base)
    agent_lighting.usda              # AI agent lighting sublayer (stronger; independent file, zero merge conflict)
    agent_props.usda                 # AI agent prop dressing sublayer
```

### Sublayer Rules
1. Sublayer files live under a `layers/` directory, end with `.layer.usda`, or declare `customLayerData = { string skyRole = "sublayer" }`.
2. `AssetDataBase` skips sublayers as standalone `World` assets, while `AssetBuilderManager` hashes every local sublayer in the root stage's `LayerStack` into the root scene's `inputFingerprint` so editing any sublayer triggers incremental re-cook.
3. Root `subLayers` list order is **strongest first** (index `0` overrides later entries).

## Readable Authoring Schema

- **Hierarchy & Transform**: Standard `UsdGeomXform` with canonical `xformOpOrder = ["xformOp:translate", "xformOp:orient", "xformOp:scale"]`.
- **Stable Identity**: Prim paths are cross-layer addresses; renaming authors `custom string sky:displayName` without changing the Sdf path so collaborator `over` specs never break. Prims without `custom string sky:uuid` receive deterministic SHA-256 derived UUIDs.
- **Standard USD Schemas**:
  - `CameraComponent` ↔ `UsdGeomCamera` (`focalLength`, `horizontalAperture`, `verticalAperture`, `clippingRange`).
  - `DirectLightComponent` ↔ `UsdLuxDistantLight` (`inputs:color`, `inputs:intensity`) + `custom bool sky:comp:DirectLightComponent:castShadow`.
- **Generic Reflected Components** (including `StaticMeshComponent`, `SkeletalMeshComponent`, `PointLightComponent`, `SpotLightComponent`, `SimpleRotateComponent`, Particle, Physics, etc.):
  - Authored sparsely as `custom <type> sky:comp:<ComponentName>:<FieldName> = <value>` with `custom bool sky:comp:<ComponentName>:present = true` (set `false` in a stronger sublayer to suppress a weaker layer's component).
  - Asset references (`Uuid` and `std::vector<Uuid>`) use uniform readable `asset` / `asset[]` paths (`@meshes/crate.gltf@`); enums and enum arrays serialize by whitelist-checked symbolic enumerator names; scalar/math/narrow-int/Color/Name arrays map to native OpenUSD `VtArray` attributes; nested reflected structs expand recursively (`sky:comp:<Comp>:<Struct>:<Field>`); composite/struct sequences expand with `:count` and indexed prefixes (`sky:comp:<Comp>:<Seq>:count`, `:i0:<Field>`, ...) and are editable with full Undo/Redo and Clear Authored Opinion in the editor Inspector.
- **World Subsystem Configs**: Authored under `def Scope "__SkyWorldConfig"` as `sky:cfg:<SubSystemName>:present`, `:enabled`, and `:<FieldName>`.

## Multi-User & Multi-Agent Workflow

1. **Assign one sublayer per user or agent** (`layers/<scene>/<agent_id>.usda`) and register it in the root `subLayers` list.
2. **Author sparse overrides only**: use `over "World" { over "Target" { ... } }` to touch only the fields you own (e.g., an agent adjusting lighting writes only `inputs:intensity` or `inputs:color`, leaving transforms untouched).
3. **Use atomic writes** (write temp file in the same directory + rename) when modifying `.usda` files outside the editor; in the editor, use `File -> USD Layers -> Save Active Layer` and `File -> Reload External USD Layers`.
4. **Validate & Cook** after agent edits:
   ```bash
   AssetTool --project <project_dir> --engine <engine_dir> --cook-all --platform <platform>
   ```
   Unknown component/subsystem schemas or unresolved asset paths fail cook explicitly rather than silently stripping scene data.
