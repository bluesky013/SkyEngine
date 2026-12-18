## 1. Particle Core, Assets & Sprite Render
- [x] Add optional `positionSpread`, `velocitySpread`, `angularVelocity`, `radialRadius`, and `radialSpeed` parameters to `INITIALIZE` in `ParticleSchema.cpp`, `ParticleProgram.h`, `ParticleCompiler.cpp`, and `ParticleSolver.cpp`
- [x] Add `velocityStretch` on `ParticleRendererDesc` / `ParticleCompiledRenderer` / `ParticleEffectSource` / `ParticleSystem` / `ParticleSpritePacking` / `ParticleSprite.slang` for 3D screen-plane velocity-aligned streaks
- [x] Bump `ParticleEffectAssetData` product version to `4` and serialize/deserialize new fields
- [x] Add deterministic solver, validation, render packing, and JSON/binary round-trip unit tests (`ParticleTest`, `ParticleEffectAssetTest`, `ParticleRenderPackingTest`)

## 2. Deterministic PIE Step & Fallback Camera
- [x] Implement `PlaySession::Step(seconds, fixedDt)` with bounds checks and unit tests (`PlaySessionTest`)
- [x] Add `EditorHostServices::stepPlaySession` and frame-paced stepping + cancellation in `SandboxModule`
- [x] Add `EditorRenderer::SetFallbackCamera` for PIE scenes without a `CameraComponent`
- [x] Extend `McpEditorProvider`'s `pie_control` tool with `action: "step"` + async teardown cancellation and `McpEditorTest` coverage

## 3. Particle MCP Provider (`Particle.Editor.Mcp.Static`)
- [x] Implement procedural RGBA8 PNG sprite generator (`ParticleProceduralTexture.{h,cpp}`) with 6 presets and optional SubUV grid
- [x] Implement `ParticleMcpProvider` (`sky://particle/schema`, `particle_inspect`, `particle_create`, `particle_edit`, `particle_create_texture`)
- [x] Wire `Particle.Editor.Mcp.Static` and `Particle.EditorMcpTest` in `engine/particle/editor/CMakeLists.txt` and `ParticleEditorModule.cpp`
- [x] Add end-to-end headless tests in `ParticleMcpTest.cpp`

## 4. Verification
- [x] Reconfigure CMake (`build_rebase_develop`) and verify `CMakeSourceOwnership` + `test_cmake_source_ownership.py`
- [x] Build and run `ParticleTest`, `Particle.AssetsTest`, `Particle.BuilderTest`, `Particle.WorldTest`, `Particle.EditorTest`, `Particle.EditorMcpTest`, `EditorCoreTest`, `McpEditorTest`, `SandboxModule`, `SandboxEditor`
- [x] Run live `SandboxEditor` + `SkyMcpBridge` visual demo (campfire + sparks + smoke + beacon glow, `pie_control(step)`, `viewport_capture`, `particle_edit` hot-reload)
