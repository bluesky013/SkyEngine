# particle-mcp Specification

## Purpose

Define the reflection-driven MCP authoring, inspection, procedural texture generation, and live runtime telemetry surface for SkyEngine's multi-emitter 5-stage particle subsystem.

## Requirements

### Requirement: First-Class Multi-Emitter & Reflection-Driven Particle MCP Surface

`Particle.Editor.Mcp.Static` SHALL expose 5 reflection-driven Resources (`sky://particle/schema`, `sky://particle/systems`, `sky://particle/system/{assetUuid}`, `sky://particle/system/{assetUuid}/emitter/{emitterName}`, `sky://particle/runtime/world`) and 6 orthogonal Tools (`particle_system_inspect`, `particle_system_create`, `particle_system_edit`, `particle_emitter_edit_stage`, `particle_instance_edit`, `particle_create_texture`).

#### Scenario: Schema discovery is generated directly from SerializationContext via McpSchemaBuilder

- **WHEN** an MCP client reads `sky://particle/schema`
- **THEN** it receives JSON Schema Draft 2020-12 definitions for `ParticleState`, `ParticleSubEmitterRule`, and all registered 5-stage `*Op` and `*RendererConfig` types generated via `McpSchemaBuilder`, grouped by stage, along with built-in emitter presets, capacity/sub-emitter budgets, and host GPU capability status

#### Scenario: Multi-emitter system orchestration and stage-level reflective patching preserve UUID

- **WHEN** a client invokes `particle_system_edit` (`add`/`duplicate`/`remove`/`rename`/`reorder`/`set_state` for `enabled`/`simTarget`/`simSpace`/`capacity`/`subEmitters`, and `userParameters`) or `particle_emitter_edit_stage` (`add`/`patch`/`duplicate`/`remove`/`reorder`/`replaceStage` on any emitter stage)
- **THEN** updates are applied via generic reflection JSON patching, validated and compiled BEFORE writing to disk, saved preserving the existing asset UUID, and optionally queued for cook

#### Scenario: Scene instance overrides and live per-emitter telemetry are exposed

- **WHEN** a client invokes `particle_instance_edit` on an actor's `ParticleComponent` or reads `sky://particle/runtime/world`
- **THEN** reflected component fields (`userParamOverrides`, `rateScale`, `budget`, `cameraRelative`, `cameraOffset`, etc.) commit through `SceneDocument` / `CommandService` as one undoable transaction, and runtime telemetry reports per-emitter `aliveCount`, `capacity`, `lifecycleState`, `requestedSimTarget`, `actualSimTarget`, `effectiveSpawnBudget`, `budgetStarved`, `fallbackReason`, and `cpuSimMs`
