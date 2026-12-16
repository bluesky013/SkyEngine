# Design: Particle MCP Authoring & Deterministic PIE Stepping

## Architecture & Module Ownership

- `Particle.Editor.Mcp.Static` resides under `engine/particle/editor/mcp/{include,src,test}` and links only `Particle`, `Particle.Assets.Static`, `Mcp`, `EditorCore`, `Framework`, `Core`, and `3rdParty::stb` (no `EditorUi`, `EditorWidgets`, `Aurora`, or `USD` dependencies).
- `Particle.Editor` links `Particle.Editor.Mcp.Static` when `SKY_DEVELOP AND TARGET Mcp` and defines `SKY_PARTICLE_EDITOR_HAS_MCP=1`. `ParticleEditorModule::Init()` / `Shutdown()` symmetrically register/unregister `ParticleMcpProvider` (`particle.editor`) on `McpRegistry::Get()`.
- `ParticleProceduralTexture.cpp` compiles `stb_image_write.h` with `STB_IMAGE_WRITE_STATIC` + `STB_IMAGE_WRITE_IMPLEMENTATION` to keep internal linkage and avoid duplicate-symbol clashes with `SandboxModule`'s `ScreenshotWriter.cpp`.

## Particle Core & Sprite Render Extension

- `ParticleCompiledModule` expands `randomMaximum` from 3 to 4 floats (`randomMask <= 15u`) to cover `angularVelocity` (slot 3) alongside `lifetime` (0), `size` (1), and `rotation` (2), and adds `positionSpread`, `velocitySpread` (`Vector3`, non-negative), and `radialRadius` / `radialSpeed` (`ParticleRange`, non-negative uniform 3D sphere shell emission).
- `ParticleSolver::SpawnOne` only draws PRNG samples for `positionSpread` / `velocitySpread` / `radialRadius` / `radialSpeed` when non-zero, preserving exact seed determinism for existing effects.
- `ParticleRendererDesc` / `ParticleCompiledRenderer` adds `velocityStretch` (`float` in `[0, 10]`, default `0`). `ParticleSystem::BuildFrame` computes world-space `stretch = velocity * velocityStretch` into `ParticleRenderInstance::stretch`; `PackParticleSpriteInstance` packs it into the existing unused `rotationSubUv.yzw` channels (preserving the 64-byte `ParticleSpriteInstance` layout); `ParticleSprite.slang` projects `stretch` onto the camera screen plane so streaks foreshorten in 3D without edge-on collapse.
- `ParticleEffectAssetData` increments binary product `VERSION` from `3` to `4` and validates all new parameters in `ValidateParticleProgram` and `HashParticleProgram`.

## MCP Contracts & Safety

- `sky://particle/schema` reads `ParticleModuleSchemas()` dynamically so schema discovery cannot drift from `ParticleSchema.cpp`.
- `particle_create` and `particle_edit` validate via `ParseParticleSource` + `CompileParticleEffect`, enforce `kMaxInteractiveTotalCapacity = 100000`, and pre-check writable mounts and `SceneDocument` editability BEFORE writing files on disk (no orphan assets on rejected requests).
- `particle_edit` parses `upsertEmitters` entries by wrapping each object into a single-emitter document and invoking `ParseParticleSource`, reusing the canonical + shorthand parser with zero duplicated parsing logic.
- `particle_create_texture` writes binary PNG bytes via `AssetMutationService::SaveGeneratedSource` and queues `AssetCookService::RequestCook`, letting `AuroraImageBuilder` produce standard `Texture` products referenced by `.particle` `renderer.texture` UUIDs.

## Deterministic PIE Step & Camera Fallback

- `PlaySession::Step(seconds, fixedDt)` enforces finite bounds (`seconds` in `(0, 10]`, `fixedDt` in `[1/240, 0.25]`, and total step count `<= 600`), starts play from `Editing` if needed, advances `world->Tick(dt)` deterministically, and transitions to `Paused`.
- `SandboxModule` binds `EditorHostServices::stepPlaySession`: it enters PIE in `Paused` state, runs warmup frames (`6` on fresh start, `2` from `Paused`) with zero-dt ticks so `EditorRenderer` binds `displayWorld` / `ParticleRenderSource` views and `ParticleSystem` finishes async `LoadAsset<ParticleEffectAsset>`, steps up to `4 * fixedDt` per frame until `remainingSeconds <= 0`, then runs `4` settle frames on the frozen `Paused` state so async GPU texture/shader uploads finish before invoking the completion callback after `renderer.Tick(delta)`.
- `EditorRenderer::SetFallbackCamera` is consulted in PIE only when `editorCamera` is empty AND `sceneBridge->Camera(...)` returns no `CameraComponent`, preserving full compatibility with scenes that define game cameras.
