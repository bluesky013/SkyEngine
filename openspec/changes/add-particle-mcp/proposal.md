# Proposal: Add Particle Subsystem MCP Authoring & Deterministic PIE Step Verification

## Why

SkyEngine's Particle subsystem already has a complete Core compiler, `.particle` JSON source format, offline `ParticleEffectBuilder`, `ParticleComponent` reflection, and Aurora `ParticleRenderFeature` sprite rendering, all loaded by default in `SandboxEditor`. Exposing Particle authoring through MCP enables AI-driven creation and visual refinement of dynamic VFX (fire, smoke, sparks, rain/snow, beacon glow) directly inside SkyEngine without external authoring tools.

Three minimal gaps must be closed alongside the Particle MCP provider so AI can produce realistic, visually verifiable effects end-to-end:
1. **Domain-owned Particle MCP Provider (`Particle.Editor.Mcp.Static`)**: Following `AGENTS.md` and `Aurora.Editor.Mcp.Static`, particle MCP tools and schema discovery belong inside `engine/particle/editor/mcp` and register symmetrically from `ParticleEditorModule` when `SKY_DEVELOP` and `Mcp` are enabled—keeping `plugins/mcp/editor` completely free of Particle dependencies.
2. **Procedural Sprite Textures + `INITIALIZE` Velocity/Position Spread & Spin**: Without a texture, sprites default to 1x1 white quads; without velocity/position spread and angular velocity initialization, all emitted particles travel on a single rigid line. Adding procedural RGBA8 `.png` sprite generation (`particle_create_texture`) and backward-compatible `positionSpread`, `velocitySpread`, and `angularVelocity` parameters to `INITIALIZE` unlocks expressive CPU billboard VFX immediately.
3. **Deterministic PIE Step Freeze (`pie_control(step)`) & Camera Fallback**: Particles only simulate when PIE runs (`ParticleSystem::StartSimulation()`). Adding deterministic fixed-timestep stepping (`PlaySession::Step` + frame-paced host callback `stepPlaySession` + `pie_control(action: "step")`) and falling back to `EditorCamera` in PIE when a scene has no `CameraComponent` completes the AI visual feedback loop (`particle_create` -> `viewport_set_camera` -> `pie_control(step)` -> `viewport_capture` -> `particle_edit`).

## What Changes

- **Particle Core, Assets & Sprite Render (`engine/particle/{core,assets,adaptor}`)**:
  - Extended `INITIALIZE` schema/compiler/solver with optional backward-compatible `positionSpread`, `velocitySpread` (non-negative `Vector3` half-extents), `angularVelocity` (`SCALAR`, `CONSTANT | RANDOM` feeding `storage.angularVelocities`), and uniform 3D sphere/shell emission (`radialRadius`, `radialSpeed`, non-negative `SCALAR`, `CONSTANT | RANDOM`).
  - Extended `ParticleRendererDesc` / `ParticleCompiledRenderer` / `ParticleRenderInstance` / `ParticleSpritePacking` / `ParticleSprite.slang` with optional `velocityStretch` (`float` in `[0, 10]`, default `0`) for screen-plane 3D velocity-aligned stretched billboard filaments without increasing `ParticleSpriteInstance` size (reuses `rotationSubUv.yzw`).
  - Bumped `ParticleEffectAssetData` binary product format version `3 -> 4` to serialize the new fields cleanly.
- **Particle MCP Provider (`engine/particle/editor/mcp` -> `Particle.Editor.Mcp.Static`)**:
  - Added UI-free `Particle.Editor.Mcp.Static` registered symmetrically by `ParticleEditorModule` under `SKY_PARTICLE_EDITOR_HAS_MCP=1` (Provider ID: `particle.editor`).
  - Added `sky://particle/schema` resource (dynamically generated from `ParticleModuleSchemas()` plus compiler capability boundaries and procedural texture presets).
  - Added `particle_inspect`, `particle_create` (with optional `SceneDocument`-routed `spawnActor`/`attachToActorUuid`, component overrides, auto-enabling the `Particle` world subsystem, and single-step Undo), `particle_edit` (UUID-preserving incremental emitter patch), and `particle_create_texture` (deterministic procedural RGBA8 PNG sprite/SubUV atlas generator saved via `AssetMutationService` and cooked by `AuroraImageBuilder`).
  - Added headless `Particle.EditorMcpTest`.
- **Editor PIE Step & Fallback Camera (`EditorCore`, `EditorRender`, `SandboxModule`, `plugins/mcp/editor`)**:
  - Added `PlaySession::Step(seconds, fixedDt)` (bounded, deterministic, leaves session `Paused`).
  - Added `EditorHostServices::stepPlaySession` and frame-paced host pumping in `SandboxModule` (warming up async asset loads and renderer views before stepping and invoking completion after the final stepped frame renders).
  - Added `EditorRenderer::SetFallbackCamera` so PIE scenes without a `CameraComponent` render from `EditorCamera` instead of hardcoded `(0, 0, 5)`.
  - Extended `pie_control` in `McpEditorProvider` with `action: "step"` (`seconds`, `fixedDt`) and safe teardown cancellation.

## Non-Goals

- GPU particle simulation (`add-particle-gpu`), mesh particle rendering, sub-emitter event routing (secondary explosions), lit/soft depth-fade particles, and dynamic user parameter bindings remain out of scope for this change.
