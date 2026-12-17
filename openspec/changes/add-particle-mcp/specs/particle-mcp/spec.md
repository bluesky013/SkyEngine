## ADDED Requirements

### Requirement: Particle Core INITIALIZE Spread, Angular Velocity, Spherical Emission, and Velocity Stretch
The Particle schema, compiler, binary product codec, CPU solver, and sprite renderer SHALL support optional backward-compatible `positionSpread` (`VECTOR`, non-negative), `velocitySpread` (`VECTOR`, non-negative), `angularVelocity` (`SCALAR`, `CONSTANT | RANDOM`), `radialRadius` and `radialSpeed` (`SCALAR`, `CONSTANT | RANDOM`, non-negative uniform 3D sphere emission) on `ParticleModuleType::INITIALIZE`, and `velocityStretch` (`[0, 10]`) on `ParticleRendererDesc`.

#### Scenario: Spread, radial sphere emission, angular velocity, and velocity stretch round-trip deterministically
- **WHEN** a `.particle` effect specifies `positionSpread`, `velocitySpread`, `angularVelocity`, `radialRadius`, `radialSpeed` on `INITIALIZE`, and `velocityStretch` on a `SPRITE` renderer
- **THEN** `CompileParticleEffect` succeeds, JSON and `ParticleEffectAssetData` binary codecs round-trip with matching hash, `ParticleSolver` produces deterministic positions/velocities/rotations matching the spherical shell radius and speed, `PackParticleSpriteInstance` packs world-space stretch into `rotationSubUv.yzw` without changing the 64-byte instance layout, and negative or out-of-range values SHALL be rejected by validation

### Requirement: Particle-Owned MCP Provider and Schema Discovery
`engine/particle/editor/mcp` (`Particle.Editor.Mcp.Static`, registered symmetrically by `ParticleEditorModule` when `SKY_DEVELOP` and `Mcp` are enabled) SHALL expose `sky://particle/schema`, `particle_inspect`, `particle_create`, `particle_edit`, and `particle_create_texture` without coupling `plugins/mcp/editor` to Particle targets or linking UI libraries into `Particle.Editor.Mcp.Static`.

#### Scenario: Schema resource reflects live module schemas and unsupported boundaries
- **WHEN** a client reads `sky://particle/schema`
- **THEN** it receives all registered `ParticleModuleSchemas()` entries, current compiler capabilities (`CPU`, `WORLD`/`LOCAL`, `SPRITE`, `ADDITIVE`/`ALPHA`/`PREMULTIPLIED`), unsupported feature notices (`GPU`, `MESH`, `lit`, `soft`), interactive capacity limits, and procedural texture presets

#### Scenario: Particle creation validates, saves, attaches via SceneDocument, and supports single-step Undo
- **WHEN** `particle_create` is invoked with a valid `.particle` definition and `spawnActor: true` (or `attachToActorUuid`)
- **THEN** compilation, interactive capacity budget (`<= 100000`), writable mount checks, and scene editability checks run BEFORE writing to disk; on success the canonical `.particle` source is saved, optionally cooked, and actor creation, `Particle` world subsystem activation (when `enableSubSystem` is true), `ParticleComponent` attachment, and property overrides commit as one undoable `CommandService` transaction

#### Scenario: Incremental particle edit preserves Asset UUID
- **WHEN** `particle_edit` applies `upsertEmitters`, `removeEmitterNames`, `fixedBounds`, or `replaceEffect` to a writable `.particle` asset
- **THEN** the updated definition is validated and compiled before saving, written in place preserving the existing Asset UUID, and optionally queued for cook

#### Scenario: Procedural sprite texture generation produces cookable PNG assets
- **WHEN** `particle_create_texture` is invoked with a supported preset (`soft_circle`, `glow`, `spark`, `smoke_puff`, `ring`, `streak`), bounded size `[32, 512]`, and optional SubUV grid `[1, 4]`
- **THEN** deterministic RGBA8 PNG bytes are saved to the writable mount via `AssetMutationService`, optionally queued for cook, and return the asset UUID for `.particle` `renderer.texture` references
