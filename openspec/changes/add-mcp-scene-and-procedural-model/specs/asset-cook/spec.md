## ADDED Requirements

### Requirement: Procedural `.skymesh` Recipe Cooking
The Aurora asset cook pipeline SHALL compile declarative `.skymesh` procedural model recipes directly into `AuroraMesh` products without external DCC or Assimp round-trips, declaring explicit `GetVersion()` and platform-independent `IsPlatformDependent() == false` metadata for portable `CookCache` reuse.

#### Scenario: Multi-material `.skymesh` cooks into an `AuroraMesh` product
- **WHEN** `AuroraProceduralMeshBuilder` receives a valid `.skymesh` source containing procedural primitives, `sdf_sculpt` organic SDF nodes, modifiers, pivot alignment, and material slots
- **THEN** it evaluates the recipe via `sky::aurora::cook::EvaluateProceduralMeshRecipe` (`AuroraProcedural.Static`), assembles interleaved vertex/index streams via `MeshAssembler`, runs `MeshOptimizer` when enabled, binds explicit or fallback material UUIDs, and writes a valid `AuroraMesh` product with recorded material dependencies

#### Scenario: Invalid `.skymesh` recipe or malformed material UUID is rejected
- **WHEN** a `.skymesh` source has malformed JSON, unsupported version, empty geometry output, or an invalid material `assetUuid`
- **THEN** `AuroraProceduralMeshBuilder` returns `AssetBuildRetCode::FAILED` with an explicit diagnostic message and writes no product
