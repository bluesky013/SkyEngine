# Tasks: Add SceneDocument-First MCP Scene Authoring & Aurora Procedural Model/Material Tools

- [x] Wire `getSceneDocument`, `beforeSceneEdit`, and `afterSceneEdit` into `EditorHostServices` and `SandboxEditorSetup.cpp`.
- [x] Implement procedural primitives, modifiers, and `.skymesh` evaluator/patcher in `AuroraProcedural.Static` under `engine/aurora/cook/procedural/`.
- [x] Implement `AuroraProceduralMeshBuilder` for `.skymesh` in `engine/aurora/cook/mesh/` and register it in `AuroraCookModule::RegisterMeta()`.
- [x] Add `World::GetSubSystemNames()` for active subsystem inspection.
- [x] Refactor `McpEditorProvider` and M1 scene authoring tools in `plugins/mcp/editor` to be `SceneDocument`-first (keeping `plugins/mcp/editor` strictly Aurora-free), adding `sky://scene/layers`, `scene_layer_manage`, `actor_rename`, `actor_add_component`, `actor_remove_component`, `actor_set_parent`, `actor_duplicate`, `world_subsystem_set_enabled`, `component_set_property(clearOpinion)`, `scene_batch_edit`, and async `asset_cook(wait: true)`.
- [x] Implement Aurora-owned MCP provider `AuroraMcpProvider` in `engine/aurora/editor/mcp` (`Aurora.Editor.Mcp.Static`) with `material_inspect`, schema-validated `material_create_instance`, `model_create_procedural`, `model_edit_procedural`, and `model_import`, registered symmetrically by `AuroraEditorModule`.
- [x] Add unit tests across `Aurora.CookTest`, `McpEditorTest` (including `SceneDocument`-first layered authoring, `clearOpinion`, read-only rejection, and domain decoupling), and `Aurora.EditorMcpTest` (including `.mati`/`.skymesh` cook round-trips and `SceneDocument` mesh spawning).
- [x] Run full CMake build, CTest verification, `test_cmake_source_ownership.py`, and code hygiene checks.
