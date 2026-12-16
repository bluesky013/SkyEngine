# SkyEngine Layered Scene Authoring, Prefabs & OpenUSD Export

## Architecture

SkyEngine decouples edit-time scene authoring and offline asset cooking from the OpenUSD SDK while adopting OpenUSD's composition architecture (SessionLayer + Assembly Root + Sublayers + ListOp Prefab References + sparse overrides):

- **Native Layered Scene Core (`engine/content/assets`, zero OpenUSD dependency)**:
  - `SceneStage` / `SceneLayer`: Pure C++20 JSON-backed (`skySceneVersion: 1`, RapidJSON) layered stage supporting Assembly Roots (`*.world`), Sublayers (`layers/<stem>/*.layer.world`), and Prefabs (`*.prefab.world`), with transient in-memory `SessionLayer` (muting & preview overrides without dirtying disk files), `L` (Local Sublayers) + `R` (ListOp References/Prefabs with memoized composition and strict anchor-layer path resolution), sparse per-channel overrides, `ClearOpinion`, deterministic multi-instance UUIDs, atomic saves, and `SceneChangeList` incremental diff emission.
  - `SceneReflection` & `SceneWorldCompiler`: Generic `SerializationContext` reflection bridge (scalars, math types, enums, asset refs, sequences, fixed arrays, optionals, maps/sets, nested structs) and strict compiler from `SceneStage` to runtime binary `WorldAssetData`.
  - `SceneInterchangeRegistry`: Cross-DLL `Singleton` plugin interface (`ISceneExporter`) consumed by `AssetTool` and `SandboxEditor` with zero engine-to-plugin dependency.
- **Zero-USD Offline Cook (`engine/content/builder`, works on Windows, macOS, Linux with `SKY_BUILD_USD=OFF`)**:
  - `WorldBuilder` cooks native layered `.world` assemblies (and legacy flat `.world` files) directly into binary `WorldAssetData`, automatically skipping auxiliary sublayers/prefabs as primary sources while hashing every local sublayer and transitively referenced Prefab into the root scene's input fingerprint.
- **Editor & MCP Integration (`engine/content/editor`, `engine/sandbox`, `plugins/mcp`)**:
  - `LayeredSceneDocument` registers for `.world` in `SceneDocumentBackendRegistry`, provides incremental `World` projection sync without full world rebuilds, live in-memory `ExportScene(...)` dispatch, layer-bound sparse Undo/Redo, Prefab instantiation/saving, session-level sublayer mute, reorder/remove, and read-only handling + upgrade flow for legacy flat `.world` files.
  - `McpEditorProvider` routes actor/component mutations through `EditorHostServices::activeSceneDocument` so AI agent edits land in the active edit layer with full Undo/Redo and atomic save safety.
- **Optional Export-Only OpenUSD Plugin (`plugins/usd`, `SKY_BUILD_USD=ON` on Windows/macOS Develop)**:
  - `SkyUsd.Core`: Lean export-only OpenUSD writer (Assembly Root, Sublayers, pure Asset Layers without stray `/World`, `UsdGeomMesh`/`UsdGeomSubset`, `UsdShadeMaterial`/`UsdPreviewSurface`/`UsdUVTexture`, `UsdSkel`, `UsdGeomCamera`, `UsdLuxDistantLight`/`UsdLuxSphereLight` + `UsdLuxShapingAPI`, references, atomic saves).
  - `SkyUsd.Exporter`: Registers `UsdSceneExporter` (`LAYERED` preserving sublayers + Prefab references + deduplicated `assets/meshes/*.usda` / `assets/materials/*.usda` / `assets/textures/*`, and `FLATTENED` single-file export) in `SceneInterchangeRegistry`. Export-only; does not import USD.
  - `SkyUsd.Editor`: Registers a standard `EditorExtension` contributing `File -> Export -> Export Scene as USD (Layered/Flattened)` in `EditorActionRegistry`, exporting the active live in-memory `SceneDocument`. Does **not** register `.usda` as a live editable scene document or provide USD import.
- **Runtime**: 100% zero-USD binary `WorldAssetData` cooked offline by `AssetTool --cook-all` and loaded in `ProductsOnly` mode (`configs/modules_game.json` and `configs/modules_asset_audit.json` never load `SkyUsd.*`).

## Assembly Root, Sublayers & Prefab Layout (LIVRPS)

```text
assets/levels/
  town.world                              # Assembly root (role = "assembly", defaultPrim = "/World", subLayers only)
  layers/town/
    base.layer.world                      # Base scene layer (weakest; default initial edit target)
    alice.layer.world                     # Human collaborator work sublayer (stronger than base)
    agent_lighting.layer.world            # AI agent lighting sublayer (stronger; independent file, zero merge conflict)
assets/prefabs/
  crate.prefab.world                      # Reusable Prefab (role = "prefab", defaultPrim = "/Crate")
```

### Composition & Authoring Rules

1. **Roles**: Every layered scene file declares `"skySceneVersion": 1` and `"role": "assembly" | "sublayer" | "prefab"`.
2. **Primary Sources & Dependencies**: `WorldBuilder` and `package_project.py` skip sublayers (`role == "sublayer"`, `.layer.world`, or under `layers/`) and prefabs (`role == "prefab"` or `.prefab.world`) as primary cook outputs, while collecting every local sublayer and transitively referenced Prefab as input dependencies of the owning assembly `.world`.
3. **Strongest-First Sublayers**: `subLayers[0]` overrides later entries (`L`), and local layer opinions override referenced Prefab opinions (`R`). Muted layers are excluded from composition without deleting files.
4. **Multi-Instance Prefabs**: Each Prefab instance derives deterministic collision-free UUIDs (`DeriveDeterministicPrimUuid(canonicalPrimPath)`) for instanced prims; per-instance sparse overrides (`specifier: "over"`) modify only changed channels/fields and support `ClearOpinion`.
5. **Reserved Schema Slots**: `payloads`, `variantSets`, and `variantSelections` are preserved losslessly on load/save for future `P` / `V` composition arcs.

## CLI Usage (`AssetTool`)

### Offline Cook (Zero OpenUSD Dependency)

```bash
AssetTool --project <project_dir> --engine <engine_dir> --cook-all --platform <platform>
```

### Export Native Scene to OpenUSD (requires `SKY_BUILD_USD=ON`)

```bash
# Layered USD export (Assembly Root + Sublayers + Prefabs + deduplicated meshes/materials/textures)
AssetTool --project <project_dir> --engine <engine_dir> \
          --export-scene assets/levels/town.world \
          --format usd --output exports/town/town.usda

# Flattened single-file USD export
AssetTool --project <project_dir> --engine <engine_dir> \
          --export-scene assets/levels/town.world \
          --format usd --output exports/town_flat.usda --flatten
```

Optional flags: `--no-meshes`, `--no-materials`, `--include-custom-components`.

## Multi-User & Multi-Agent Workflow

1. **Assign one sublayer per collaborator or agent** (`layers/<scene>/<agent_id>.layer.world`) and register it in the assembly root's `subLayers` list.
2. **Author sparse overrides only** (`"specifier": "over"`), touching only the channels/fields owned by that role so concurrent edits merge cleanly.
3. **Use atomic writes** when editing `.world`/`.layer.world` externally, and use `File -> Reload External Layers` (or MCP tools routed through `LayeredSceneDocument`) inside the editor.
4. **Export to OpenUSD on demand** for Blender / Houdini / Maya / `usdview` review without coupling editor or CI cooking to OpenUSD.
