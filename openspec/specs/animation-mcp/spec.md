# animation-mcp Specification

## Purpose

Define the schema-driven, UI-free MCP resource and tool surface for SkyEngine's animation subsystem (`Animation.Editor.Mcp.Static`), covering skeleton/socket authoring, declarative auto-skinning, clip frame generation and inspection, Graph v3 authoring, scene binding/attachments, and live playback telemetry.
## Requirements
### Requirement: UI-Free Schema-Driven Animation MCP Surface

`Animation.Editor.Mcp.Static` (`engine/animation/editor/mcp`, linking only `Animation`, `Animation.Authoring.Static`, `Animation.Assets.Static`, `Mcp`, `EditorCore`, `Framework`, and `Core`, with zero UI/World/Aurora/USD dependencies and registered symmetrically on `McpRegistry::Get()` by `AnimationEditorModule`) SHALL expose 6 read-only Resources (`sky://animation/schema`, `sky://animation/assets`, `sky://animation/skeleton/{assetUuid}`, `sky://animation/clip/{assetUuid}`, `sky://animation/graph/{assetUuid}`, `sky://animation/runtime/world`) and 7 orthogonal Tools (`animation_skeleton`, `animation_skin`, `animation_clip`, `animation_clip_inspect`, `animation_graph`, `animation_scene_edit`, `animation_preview`).

#### Scenario: Schema and asset discovery expose reflected types, presets, budgets, and live asset summaries

- **WHEN** an MCP client reads `sky://animation/schema`, `sky://animation/assets`, or an asset resource (`skeleton`/`clip`/`graph`)
- **THEN** `sky://animation/schema` returns reflected component schemas (`McpSchemaBuilder`), Graph v3 node/parameter/condition enums, auto-skinning methods, procedural clip presets, and safety limits, while asset resources return current `.skeleton`/`.anim`/`.graph` summaries without mutating disk state

#### Scenario: Consolidated asset tools pre-validate before disk writes and preserve UUIDs

- **WHEN** a client invokes `animation_skeleton` (`create`/`edit`), `animation_skin` (`create`/`edit`), `animation_clip` (`create`/`edit`), `animation_clip_inspect`, or `animation_graph` (`create`/`edit`)
- **THEN** inputs are pre-validated against schema rules, safety budgets, and writable mounts before touching disk, `create` and `edit` save atomically via `AssetMutationService::SaveGeneratedSource` preserving existing asset UUIDs on edit, and `animation_clip` supports FK delta keying, IK pose baking, procedural presets, events, and post-processing

#### Scenario: Scene binding, socket attachments, and playback preview execute safely with atomic undo and telemetry

- **WHEN** a client invokes `animation_scene_edit` (`skeletalMesh`, `animation`, and/or `attachment`), invokes `animation_preview`, or reads `sky://animation/runtime/world`
- **THEN** `animation_scene_edit` commits all requested actor/component updates through `SceneDocument` and a single `CommandService` undo transaction (rolling back cleanly on error), `animation_preview` controls play/pause/step/reset/parameters/triggers/slot-montages deterministically, and `sky://animation/runtime/world` reports active instances, states, pose revisions, bone/socket samples, and parallel evaluation metrics

