#include <gtest/gtest.h>

#include <particle/ParticleCompiler.h>
#include <particle/ParticleKernels.h>
#include <particle/ParticlePool.h>
#include <particle/ParticleSystemDesc.h>

#include <cmath>
#include <limits>

using namespace sky;
using namespace sky::particle;

namespace {
    ParticleSystemDesc MakeBasicSystem(ParticleSimTarget target = ParticleSimTarget::CPU)
    {
        ParticleSystemDesc sys;
        sys.settings.fixedBounds = {{-10.f, -10.f, -10.f}, {10.f, 10.f, 10.f}};
        sys.userParameters.push_back({Name("intensity"), ParticleUserParamType::FLOAT, 1.f});
        sys.userParameters.push_back({Name("wind"), ParticleUserParamType::VEC3, 0.f, {2.f, 0.f, 0.f}});
        sys.userParameters.push_back({Name("tint"), ParticleUserParamType::COLOR, 0.f, {}, {1.f, 0.5f, 0.25f, 1.f}});

        ParticleEmitterDesc em = MakeParticleEmitterPreset(ParticlePresetKind::SPARKS, Name("sparks"));
        em.simTarget           = target;
        sys.emitters.push_back(std::move(em));
        return sys;
    }
} // namespace

TEST(ParticleCoreTest, StateAndGpuLayoutsAreCrossPlatform16ByteAligned)
{
    EXPECT_EQ(sizeof(ParticleState), 96u);
    EXPECT_EQ(alignof(ParticleState), 16u);
    EXPECT_EQ(sizeof(GpuStageOp), 16u);
    EXPECT_EQ(sizeof(GpuEmitterFrameHeader), 224u);
    EXPECT_EQ(sizeof(GpuEmitterCounterBlock), 64u);

    const Color    c{0.25f, 0.5f, 0.75f, 1.f};
    const uint32_t packed   = PackRgba8(c);
    const Color    unpacked = UnpackRgba8(packed);
    EXPECT_NEAR(unpacked.r, c.r, 1.f / 255.f);
    EXPECT_NEAR(unpacked.g, c.g, 1.f / 255.f);
    EXPECT_NEAR(unpacked.b, c.b, 1.f / 255.f);
    EXPECT_NEAR(unpacked.a, c.a, 1.f / 255.f);
}

TEST(ParticleCoreTest, CompilesMultiEmitterMixedCpuGpuSystemAndPacksVariableLengthParamArena)
{
    ParticleSystemDesc sys = MakeBasicSystem(ParticleSimTarget::CPU);
    ParticleEmitterDesc gpuEm = MakeParticleEmitterPreset(ParticlePresetKind::CAMPFIRE_FLAME, Name("flame_gpu"));
    gpuEm.simTarget           = ParticleSimTarget::GPU;
    // Stack 10 forces to prove there is no fixed 8-force limit!
    for (int i = 0; i < 10; ++i) {
        gpuEm.solverUpdate.insert(
            gpuEm.solverUpdate.begin(),
            ParticleStageOpNode{Name(("extra_grav_" + std::to_string(i)).c_str()), true,
                                GravityForceOp{MakeVec3Const({0.f, -0.1f, 0.f}), MakeFloatConst(1.f), ParticleSimSpace::WORLD}});
    }
    sys.emitters.push_back(std::move(gpuEm));

    const auto res = CompileParticleSystem(sys);
    ASSERT_TRUE(res.succeeded) << (res.diagnostics.empty() ? "" : res.diagnostics.front().message);
    ASSERT_EQ(res.system.emitters.size(), 2u);
    EXPECT_EQ(res.system.emitters[0].simTarget, ParticleSimTarget::CPU);
    EXPECT_EQ(res.system.emitters[1].simTarget, ParticleSimTarget::GPU);
    EXPECT_GT(res.system.emitters[1].solverOpCount, 12u);
    EXPECT_GT(res.system.emitters[1].paramArena.size(), 12u);
    EXPECT_GT(res.system.emitters[1].lutAtlas.rowCount, 0u);
    EXPECT_NE(res.system.hash, 0u);

    std::string err;
    EXPECT_TRUE(ValidateCompiledSystem(res.system, err)) << err;
}

TEST(ParticleCoreTest, RejectsDuplicateEmitterNamesAndStageMismatches)
{
    ParticleSystemDesc sys = MakeBasicSystem();
    sys.emitters.push_back(sys.emitters.front()); // Duplicate name "sparks".
    const auto dupRes = CompileParticleSystem(sys);
    EXPECT_FALSE(dupRes.succeeded);

    sys.emitters.pop_back();
    // Place a SOLVER_UPDATE op inside PARTICLE_SPAWN stage -> rejected.
    sys.emitters[0].particleSpawn.push_back(ParticleStageOpNode{Name("bad"), true, GravityForceOp{}});
    const auto badStage = CompileParticleSystem(sys);
    EXPECT_FALSE(badStage.succeeded);
}

TEST(ParticleCoreTest, PreservesInitialSizeAndColorWithOverLifeModifiersAndSimulatesForcesAndConstraints)
{
    ParticleSystemDesc  sys;
    sys.settings.fixedBounds = {{-20.f, -20.f, -20.f}, {20.f, 20.f, 20.f}};
    sys.userParameters.push_back({Name("windVec"), ParticleUserParamType::VEC3, 0.f, {4.f, 0.f, 0.f}});
    sys.userParameters.push_back({Name("intensity"), ParticleUserParamType::FLOAT, 2.f});

    ParticleEmitterDesc em;
    em.name     = Name("test_em");
    em.capacity = 128u;
    em.emitterInit.push_back({Name("life"), true, EmitterLifecycleOp{2.f, 0.f, ParticleLoopMode::ONCE, 1u}});
    em.emitterInit.push_back({Name("seed"), true, EmitterSeedOp{ParticleSeedMode::FIXED, 42u}});
    em.emitterUpdate.push_back({Name("burst"), true, SpawnBurstOp{0.f, 10u, 10u, 1u, 0.f, 1.f}});
    em.emitterUpdate.push_back({Name("scale"), true, EmitterRateScaleOp{MakeFloatUserParam("intensity")}});

    InitAttributesOp init;
    init.lifetime = MakeFloatConst(2.f);
    init.size     = MakeFloatRange(0.2f, 0.4f);
    init.color    = MakeColorConst({0.5f, 1.f, 0.5f, 1.f});
    em.particleSpawn.push_back({Name("init"), true, init});
    em.particleSpawn.push_back({Name("pos"), true, SpawnShapePointOp{{0.f, 1.f, 0.f}}});
    em.particleSpawn.push_back({Name("vel"), true, InitVelocityLinearOp{MakeVec3Const({0.f, -5.f, 0.f})}});

    em.solverUpdate.push_back({Name("grav"), true, GravityForceOp{MakeVec3Const({0.f, -9.81f, 0.f}), MakeFloatConst(1.f), ParticleSimSpace::WORLD}});
    em.solverUpdate.push_back({Name("wind"), true, WindForceOp{MakeVec3UserParam("windVec"), MakeFloatConst(1.f), ParticleSimSpace::WORLD}});
    em.solverUpdate.push_back({Name("curl"), true, CurlNoiseForceOp{1.2f, MakeFloatConst(0.5f), {0.f, 0.f, 0.f}, 1u, ParticleSimSpace::WORLD}});
    em.solverUpdate.push_back({Name("solve"), true, SolveForcesOp{MakeFloatConst(0.2f), 0.f, 20.f}});
    em.solverUpdate.push_back({Name("size_life"), true, SizeOverLifeOp{ParticleModifierMode::MULTIPLY_INITIAL, {{{0.f, 2.f}, {1.f, 2.f}}}}});
    em.solverUpdate.push_back({Name("color_life"), true,
                               ColorOverLifeOp{ParticleModifierMode::MULTIPLY_INITIAL, {{{0.f, {0.5f, 0.5f, 1.f, 1.f}}, {1.f, {0.5f, 0.5f, 1.f, 1.f}}}}}});
    em.solverUpdate.push_back(
        {Name("ground"), true, PlanarCollisionConstraintOp{{0.f, 1.f, 0.f}, 0.f, 0.8f, 0.1f, 0.f, false, ParticleSimSpace::WORLD}});
    em.renderers.push_back({Name("sprite"), true, SpriteRendererConfig{}});
    sys.emitters.push_back(std::move(em));

    const auto compiled = CompileParticleSystem(sys);
    ASSERT_TRUE(compiled.succeeded) << (compiled.diagnostics.empty() ? "" : compiled.diagnostics.front().message);
    const auto &prog = compiled.system.emitters[0];

    CpuParticlePool     pool;
    EmitterRuntimeState state;
    ASSERT_TRUE(pool.Init(prog.capacity));
    ParticleKernels::ExecuteEmitterInit(prog, 999u, state);

    std::vector<ParticleUserParamValue> userVals = {
        {Name("windVec"), ParticleUserParamType::VEC3, 0.f, {6.f, 0.f, 0.f}},
        {Name("intensity"), ParticleUserParamType::FLOAT, 2.f},
    };
    EmitterFrameInput input;
    input.deltaSeconds       = 0.1f;
    input.resolvedUserParams = userVals;

    EmitterStepOutput step;
    ParticleKernels::ExecuteEmitterUpdate(prog, input, pool.aliveCount, state, step);
    EXPECT_EQ(step.header.spawnCount, 20u); // burst=10 * intensity=2.
    ParticleKernels::ExecuteParticleSpawn(prog, step.header, step.dynamicArena, pool);
    EXPECT_EQ(pool.aliveCount, 20u);

    for (int f = 0; f < 6; ++f) {
        if (f > 0) {
            ParticleKernels::ExecuteEmitterUpdate(prog, input, pool.aliveCount, state, step);
            ParticleKernels::ExecuteParticleSpawn(prog, step.header, step.dynamicArena, pool);
        }
        ParticleKernels::ExecuteSolverUpdate(prog, step.header, step.dynamicArena, pool);
    }

    ASSERT_EQ(pool.aliveCount, 20u);
    bool anyDistinctSize = false;
    float firstSize      = pool.sizes[pool.alive[0]];
    for (const uint32_t slot : pool.alive) {
        const ParticleState s = pool.ReadSlot(slot);
        // Planar collision keeps particles above y >= 0.
        EXPECT_GE(s.position.y, -1e-4f);
        // Dynamic wind pushes +X.
        EXPECT_GT(s.position.x, 0.f);
        // SizeOverLife MULTIPLY_INITIAL preserves initialSize * 2.0 (in [0.4, 0.8]).
        EXPECT_NEAR(s.size, s.initialSize.x * 2.f, 1e-4f);
        EXPECT_GE(s.size, 0.39f);
        EXPECT_LE(s.size, 0.81f);
        if (std::abs(s.size - firstSize) > 1e-3f)
            anyDistinctSize = true;
        // ColorOverLife MULTIPLY_INITIAL multiplies initialColor(0.5, 1, 0.5) * (0.5, 0.5, 1) = (0.25, 0.5, 0.5).
        EXPECT_NEAR(s.color.r, 0.25f, 0.01f);
        EXPECT_NEAR(s.color.g, 0.5f, 0.01f);
        EXPECT_NEAR(s.color.b, 0.5f, 0.01f);
    }
    EXPECT_TRUE(anyDistinctSize);
}

TEST(ParticleCoreTest, KillBoxInvertAndEmitterOnceLifecycleComplete)
{
    ParticleSystemDesc  sys;
    sys.settings.fixedBounds = {{-5.f, -5.f, -5.f}, {5.f, 5.f, 5.f}};
    ParticleEmitterDesc em;
    em.name     = Name("box_kill");
    em.capacity = 32u;
    em.emitterInit.push_back({Name("life"), true, EmitterLifecycleOp{0.2f, 0.f, ParticleLoopMode::ONCE, 1u}});
    em.emitterUpdate.push_back({Name("burst"), true, SpawnBurstOp{0.f, 4u, 4u, 1u, 0.f, 1.f}});
    em.particleSpawn.push_back({Name("init"), true, InitAttributesOp{MakeFloatConst(5.f)}});
    em.particleSpawn.push_back({Name("vel"), true, InitVelocityLinearOp{MakeVec3Const({10.f, 0.f, 0.f})}});
    em.solverUpdate.push_back({Name("solve"), true, SolveForcesOp{}});
    em.solverUpdate.push_back({Name("keep_inside"), true, KillBoxConstraintOp{{-2.f, -2.f, -2.f}, {2.f, 2.f, 2.f}, true, ParticleSimSpace::WORLD}});
    em.renderers.push_back({Name("sprite"), true, SpriteRendererConfig{}});
    sys.emitters.push_back(std::move(em));

    const auto compiled = CompileParticleSystem(sys);
    ASSERT_TRUE(compiled.succeeded);
    const auto &prog = compiled.system.emitters[0];

    CpuParticlePool     pool;
    EmitterRuntimeState state;
    ASSERT_TRUE(pool.Init(prog.capacity));
    ParticleKernels::ExecuteEmitterInit(prog, 1u, state);

    EmitterFrameInput input;
    input.deltaSeconds = 0.1f;
    EmitterStepOutput step;
    ParticleKernels::ExecuteEmitterUpdate(prog, input, pool.aliveCount, state, step);
    ParticleKernels::ExecuteParticleSpawn(prog, step.header, step.dynamicArena, pool);
    ParticleKernels::ExecuteSolverUpdate(prog, step.header, step.dynamicArena, pool);
    EXPECT_EQ(pool.aliveCount, 4u); // x = 1.0, inside [-2, 2].

    // Step twice more -> x = 3.0 -> outside inverted kill box -> killed!
    for (int i = 0; i < 3; ++i) {
        ParticleKernels::ExecuteEmitterUpdate(prog, input, pool.aliveCount, state, step);
        ParticleKernels::ExecuteParticleSpawn(prog, step.header, step.dynamicArena, pool);
        ParticleKernels::ExecuteSolverUpdate(prog, step.header, step.dynamicArena, pool);
    }
    EXPECT_EQ(pool.aliveCount, 0u);
    EXPECT_EQ(state.lifecycleState, ParticleEmitterLifecycleState::COMPLETE);
}

TEST(ParticleCoreTest, FixedSeedSimulationIsDeterministic)
{
    const auto runOnce = []() {
        ParticleSystemDesc sys = MakeBasicSystem();
        sys.emitters[0].emitterInit.push_back({Name("seed"), true, EmitterSeedOp{ParticleSeedMode::FIXED, 1337u}});
        const auto compiled = CompileParticleSystem(sys);
        EXPECT_TRUE(compiled.succeeded);
        const auto &prog = compiled.system.emitters[0];
        CpuParticlePool     pool;
        EmitterRuntimeState state;
        EXPECT_TRUE(pool.Init(prog.capacity));
        ParticleKernels::ExecuteEmitterInit(prog, 99u, state);
        EmitterFrameInput input;
        input.deltaSeconds = 0.05f;
        EmitterStepOutput step;
        for (int i = 0; i < 10; ++i) {
            ParticleKernels::ExecuteEmitterUpdate(prog, input, pool.aliveCount, state, step);
            ParticleKernels::ExecuteParticleSpawn(prog, step.header, step.dynamicArena, pool);
            ParticleKernels::ExecuteSolverUpdate(prog, step.header, step.dynamicArena, pool);
        }
        std::vector<ParticleState> out;
        for (uint32_t slot : pool.alive)
            out.push_back(pool.ReadSlot(slot));
        return out;
    };

    const auto a = runOnce();
    const auto b = runOnce();
    ASSERT_FALSE(a.empty());
    ASSERT_EQ(a.size(), b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        EXPECT_EQ(a[i].seed, b[i].seed);
        EXPECT_FLOAT_EQ(a[i].position.x, b[i].position.x);
        EXPECT_FLOAT_EQ(a[i].position.y, b[i].position.y);
        EXPECT_FLOAT_EQ(a[i].position.z, b[i].position.z);
        EXPECT_FLOAT_EQ(a[i].size, b[i].size);
    }
}

TEST(ParticleCoreTest, CompilesAndValidatesRibbonRendererConfig)
{
    ParticleSystemDesc sys = MakeBasicSystem(ParticleSimTarget::CPU);
    RibbonRendererConfig ribbon;
    ribbon.blend        = ParticleBlendMode::ADDITIVE;
    ribbon.width        = 0.25f;
    ribbon.tessellation = 6u;
    ribbon.faceCamera   = true;
    sys.emitters[0].renderers.push_back(ParticleRendererNode{Name("ribbon"), true, ribbon});

    const auto ok = CompileParticleSystem(sys);
    ASSERT_TRUE(ok.succeeded) << (ok.diagnostics.empty() ? "" : ok.diagnostics.front().message);
    ASSERT_EQ(ok.system.emitters[0].renderers.size(), 2u);
    const auto &compiledRibbon = ok.system.emitters[0].renderers[1];
    EXPECT_EQ(compiledRibbon.type, ParticleRendererType::RIBBON);
    EXPECT_EQ(compiledRibbon.blend, ParticleBlendMode::ADDITIVE);
    GpuRibbonRenderParams decoded;
    ASSERT_TRUE(ReadGpuParamBlock(compiledRibbon.paramBlock, 0u, decoded));
    EXPECT_FLOAT_EQ(decoded.widthTessFace.x, 0.25f);
    EXPECT_FLOAT_EQ(decoded.widthTessFace.y, 6.f);
    EXPECT_FLOAT_EQ(decoded.widthTessFace.z, 1.f);

    // Invalid width / tessellation must fail compilation.
    std::get<RibbonRendererConfig>(sys.emitters[0].renderers[1].payload).width = 0.f;
    EXPECT_FALSE(CompileParticleSystem(sys).succeeded);
    std::get<RibbonRendererConfig>(sys.emitters[0].renderers[1].payload).width        = 0.2f;
    std::get<RibbonRendererConfig>(sys.emitters[0].renderers[1].payload).tessellation = 0u;
    EXPECT_FALSE(CompileParticleSystem(sys).succeeded);
    std::get<RibbonRendererConfig>(sys.emitters[0].renderers[1].payload).tessellation = 33u;
    EXPECT_FALSE(CompileParticleSystem(sys).succeeded);
}

TEST(ParticleCoreTest, Batch1OpsRingTorusTangentialSpringQuadraticDragColorBySpeedFlickerSphereCollision)
{
    ParticleSystemDesc sys;
    ParticleEmitterDesc em;
    em.name      = Name("portal_ring");
    em.simTarget = ParticleSimTarget::CPU;
    em.simSpace  = ParticleSimSpace::LOCAL;
    em.capacity  = 64u;
    em.emitterInit = {
        ParticleStageOpNode{Name("life"), true, EmitterLifecycleOp{2.f, 0.f, ParticleLoopMode::ONCE, 1u, ParticleCompletionMode::COMPLETE_WHEN_EMPTY}},
        ParticleStageOpNode{Name("seed"), true, EmitterSeedOp{ParticleSeedMode::FIXED, 77u}},
    };
    em.emitterUpdate = {
        ParticleStageOpNode{Name("burst"), true, SpawnBurstOp{0.f, 8u, 8u, 1u, 0.f, 1.f}},
    };

    InitAttributesOp init;
    init.lifetime = MakeFloatConst(2.f);
    init.size     = MakeFloatConst(0.5f);
    init.color    = MakeColorConst({0.5f, 0.4f, 0.2f, 0.8f});

    SpawnShapeRingOp ring;
    ring.innerRadius        = 2.f;
    ring.outerRadius        = 2.f;
    ring.startAngleDeg      = 0.f;
    ring.arcAngleDeg        = 180.f;
    ring.distribution       = ParticleRingDistribution::UNIFORM;
    ring.radiusScale.mode   = ParticleParamMode::CURVE;
    ring.radiusScale.curve  = FloatCurve{{{0.f, 0.5f}, {1.f, 1.f}}}; // emitterNormAge 0 -> r=1.0

    InitVelocityTangentialOp tang;
    tang.origin          = {0.f, 0.f, 0.f};
    tang.axis            = {0.f, 1.f, 0.f};
    tang.tangentialSpeed = MakeFloatConst(6.f);
    tang.radialSpeed     = MakeFloatConst(0.f);
    tang.axialSpeed      = MakeFloatConst(0.f);

    em.particleSpawn = {
        ParticleStageOpNode{Name("init"), true, init},
        ParticleStageOpNode{Name("ring"), true, ring},
        ParticleStageOpNode{Name("tang"), true, tang},
    };

    RadialSpringForceOp spring;
    spring.origin       = {0.f, 0.f, 0.f};
    spring.axis         = {0.f, 1.f, 0.f};
    spring.targetRadius = MakeFloatConst(2.f);
    spring.stiffness    = MakeFloatConst(20.f);
    spring.damping      = 1.f;
    spring.cylindrical  = true;

    SolveForcesOp solve;
    solve.linearDrag    = MakeFloatConst(0.f);
    solve.quadraticDrag = 0.25f;

    ColorBySpeedOp cbs;
    cbs.mode     = ParticleModifierMode::ADD;
    cbs.minSpeed = 0.f;
    cbs.maxSpeed = 10.f;
    cbs.gradient = ColorGradient{{{0.f, {0.1f, 0.1f, 0.1f, 0.f}}, {1.f, {0.4f, 0.2f, 0.f, 0.1f}}}};

    FlickerOverLifeOp flick;
    flick.frequency   = 5.f;
    flick.amplitude   = 0.5f;
    flick.phaseJitter = 0.f;
    flick.affectAlpha = true;
    flick.affectSize  = true;

    SphereCollisionConstraintOp sphereCol;
    sphereCol.center   = {0.f, 0.f, 0.f};
    sphereCol.radius   = 1.5f;
    sphereCol.bounce   = 0.5f;
    sphereCol.friction = 0.1f;
    sphereCol.inside   = true;

    em.solverUpdate = {
        ParticleStageOpNode{Name("spring"), true, spring},
        ParticleStageOpNode{Name("solve"), true, solve},
        ParticleStageOpNode{Name("cbs"), true, cbs},
        ParticleStageOpNode{Name("flick"), true, flick},
        ParticleStageOpNode{Name("spcol"), true, sphereCol},
    };

    MeshRendererConfig meshCfg;
    meshCfg.primitive     = ParticleMeshPrimitive::RING_DISC;
    meshCfg.blend         = ParticleBlendMode::ADDITIVE;
    meshCfg.emissiveScale = 2.5f;
    em.renderers          = {ParticleRendererNode{Name("mesh"), true, meshCfg}};
    sys.emitters.push_back(std::move(em));

    const auto compiled = CompileParticleSystem(sys);
    ASSERT_TRUE(compiled.succeeded) << (compiled.diagnostics.empty() ? "" : compiled.diagnostics.front().message);
    const auto &prog = compiled.system.emitters[0];
    ASSERT_EQ(prog.renderers.size(), 1u);
    EXPECT_EQ(prog.renderers[0].type, ParticleRendererType::MESH);

    EmitterRuntimeState state;
    ParticleKernels::ExecuteEmitterInit(prog, 1u, state);
    CpuParticlePool pool;
    pool.Init(prog.capacity);

    EmitterFrameInput in;
    in.deltaSeconds = 0.05f;
    EmitterStepOutput out;
    ParticleKernels::ExecuteEmitterUpdate(prog, in, pool.aliveCount, state, out);
    ASSERT_EQ(out.header.spawnCount, 8u);
    ParticleKernels::ExecuteParticleSpawn(prog, out.header, out.dynamicArena, pool);
    ASSERT_EQ(pool.aliveCount, 8u);

    // Radius scale curve at t=0.025 (0.05/2.0) -> ~0.5125 -> radius ~1.025, uniform angles in [0, pi], tangential speed = 6.
    for (uint32_t slot : pool.alive) {
        const float r = std::sqrt(pool.positions[slot].x * pool.positions[slot].x + pool.positions[slot].z * pool.positions[slot].z);
        EXPECT_NEAR(r, 1.025f, 0.05f);
        const float spd = std::sqrt(pool.velocities[slot].x * pool.velocities[slot].x + pool.velocities[slot].z * pool.velocities[slot].z);
        EXPECT_NEAR(spd, 6.f, 0.05f);
    }

    ParticleKernels::ExecuteSolverUpdate(prog, out.header, out.dynamicArena, pool);
    for (uint32_t slot : pool.alive) {
        // ColorBySpeed(ADD) must add RGB without wiping alpha to 0!
        EXPECT_GT(pool.colors[slot].r, 0.5f);
        EXPECT_GT(pool.colors[slot].a, 0.2f);
        // Quadratic drag reduces speed below 6.
        const float spd = std::sqrt(pool.velocities[slot].x * pool.velocities[slot].x + pool.velocities[slot].z * pool.velocities[slot].z);
        EXPECT_LT(spd, 6.f);
    }

    // SpawnShapeTorusOp compiles and places particles on majorRadius +/- minorRadius.
    ParticleSystemDesc torusSys;
    ParticleEmitterDesc torusEm;
    torusEm.name     = Name("torus");
    torusEm.capacity = 32u;
    torusEm.emitterInit.push_back({Name("life"), true, EmitterLifecycleOp{2.f, 0.f, ParticleLoopMode::ONCE, 1u}});
    torusEm.emitterUpdate.push_back({Name("burst"), true, SpawnBurstOp{0.f, 16u, 16u, 1u, 0.f, 1.f}});
    torusEm.particleSpawn.push_back({Name("init"), true, InitAttributesOp{MakeFloatConst(2.f)}});
    SpawnShapeTorusOp torus;
    torus.majorRadius = 3.f;
    torus.minorRadius = 0.25f;
    torus.surfaceOnly = true;
    torusEm.particleSpawn.push_back(ParticleStageOpNode{Name("torus"), true, torus});
    torusEm.renderers.push_back({Name("sprite"), true, SpriteRendererConfig{}});
    torusSys.emitters.push_back(std::move(torusEm));
    const auto torusCompiled = CompileParticleSystem(torusSys);
    ASSERT_TRUE(torusCompiled.succeeded);
    EmitterRuntimeState torusState;
    CpuParticlePool     torusPool;
    torusPool.Init(32u);
    ParticleKernels::ExecuteEmitterInit(torusCompiled.system.emitters[0], 7u, torusState);
    EmitterStepOutput torusOut;
    ParticleKernels::ExecuteEmitterUpdate(torusCompiled.system.emitters[0], in, 0u, torusState, torusOut);
    ParticleKernels::ExecuteParticleSpawn(torusCompiled.system.emitters[0], torusOut.header, torusOut.dynamicArena, torusPool);
    ASSERT_EQ(torusPool.aliveCount, 16u);
    for (const uint32_t slot : torusPool.alive) {
        const Vector3 &p = torusPool.positions[slot];
        const float    r = std::sqrt(p.x * p.x + p.z * p.z);
        const float    d = std::sqrt((r - 3.f) * (r - 3.f) + p.y * p.y);
        EXPECT_NEAR(d, 0.25f, 1e-3f);
    }
}

TEST(ParticleCoreTest, SpawnBurstAdvancesEvenWhenBudgetIsZero)
{
    ParticleSystemDesc sys = MakeBasicSystem(ParticleSimTarget::CPU);
    sys.emitters[0].emitterUpdate = {
        ParticleStageOpNode{Name("burst"), true, SpawnBurstOp{0.05f, 5u, 5u, 3u, 0.1f, 1.f}},
    };
    const auto compiled = CompileParticleSystem(sys);
    ASSERT_TRUE(compiled.succeeded);
    const auto &prog = compiled.system.emitters[0];

    EmitterRuntimeState state;
    ParticleKernels::ExecuteEmitterInit(prog, 1u, state);
    EmitterFrameInput in;
    in.deltaSeconds = 0.06f;
    in.allowSpawn   = false; // Starved/suppressed across first burst window at t=0.05!
    EmitterStepOutput out;
    ParticleKernels::ExecuteEmitterUpdate(prog, in, 0u, state, out);
    EXPECT_EQ(out.header.spawnCount, 0u);

    // Next cycle at t=0.15 must still fire once allowSpawn resumes.
    in.allowSpawn   = true;
    in.deltaSeconds = 0.10f;
    ParticleKernels::ExecuteEmitterUpdate(prog, in, 0u, state, out);
    EXPECT_EQ(out.header.spawnCount, 5u);
}

TEST(ParticleCoreTest, SubEmitterDagValidationAndCollisionEventChaining)
{
    ParticleSystemDesc sys;
    auto parent      = MakeParticleEmitterPreset(ParticlePresetKind::SPARKS, Name("parent"));
    parent.simTarget = ParticleSimTarget::CPU;
    parent.emitterUpdate = {ParticleStageOpNode{Name("b"), true, SpawnBurstOp{0.f, 4u, 4u, 1u, 0.f, 1.f}}};
    PlanarCollisionConstraintOp floorCol;
    floorCol.planeNormal   = {0.f, 1.f, 0.f};
    floorCol.planeDistance = 0.f;
    floorCol.bounce        = 0.5f;
    floorCol.killOnCollide = true;
    parent.solverUpdate.push_back(ParticleStageOpNode{Name("floor"), true, floorCol});
    parent.subEmitters.push_back(ParticleSubEmitterRule{Name("child"), ParticleEventTrigger::ON_COLLIDE, 3u, 1.f, 0.25f, true, 0.f});

    auto child      = MakeParticleEmitterPreset(ParticlePresetKind::SPARKS, Name("child"));
    child.simTarget = ParticleSimTarget::CPU;
    child.emitterUpdate.clear(); // Pure event-driven child emitter!

    sys.emitters.push_back(parent);
    sys.emitters.push_back(child);

    const auto compiled = CompileParticleSystem(sys);
    ASSERT_TRUE(compiled.succeeded) << (compiled.diagnostics.empty() ? "" : compiled.diagnostics.front().message);
    EXPECT_NE(compiled.system.emitters[0].eventTriggerMask & (1u << static_cast<uint32_t>(ParticleEventTrigger::ON_COLLIDE)), 0u);
    ASSERT_EQ(compiled.system.emitters[0].subEmitters.size(), 1u);
    EXPECT_EQ(compiled.system.emitters[0].subEmitters[0].targetEmitterIndex, 1u);

    // Cycle (child -> parent) must be rejected!
    ParticleSystemDesc cyclic = sys;
    cyclic.emitters[1].subEmitters.push_back(ParticleSubEmitterRule{Name("parent"), ParticleEventTrigger::ON_DEATH, 1u});
    EXPECT_FALSE(CompileParticleSystem(cyclic).succeeded);

    // Self-loop must be rejected!
    ParticleSystemDesc selfLoop = sys;
    selfLoop.emitters[0].subEmitters.push_back(ParticleSubEmitterRule{Name("parent"), ParticleEventTrigger::ON_BIRTH, 1u});
    EXPECT_FALSE(CompileParticleSystem(selfLoop).succeeded);

    // Run parent CPU simulation and verify ON_COLLIDE events spawn 3x child particles per impact.
    const auto &pProg = compiled.system.emitters[0];
    const auto &cProg = compiled.system.emitters[1];
    EmitterRuntimeState pState, cState;
    ParticleKernels::ExecuteEmitterInit(pProg, 1u, pState);
    ParticleKernels::ExecuteEmitterInit(cProg, 2u, cState);
    CpuParticlePool pPool, cPool;
    pPool.Init(pProg.capacity);
    cPool.Init(cProg.capacity);

    EmitterFrameInput in;
    in.deltaSeconds = 0.05f;
    EmitterStepOutput pOut, cOut;
    ParticleKernels::ExecuteEmitterUpdate(pProg, in, pPool.aliveCount, pState, pOut);
    ParticleKernels::ExecuteParticleSpawn(pProg, pOut.header, pOut.dynamicArena, pPool);
    ASSERT_EQ(pPool.aliveCount, 4u);
    // Force all 4 parent particles downward through y=0 so they collide on this step.
    for (uint32_t slot : pPool.alive) {
        pPool.positions[slot]  = {0.f, 0.02f, 0.f};
        pPool.velocities[slot] = {0.f, -5.f, 0.f};
    }
    std::vector<GpuParticleEvent> events;
    ParticleKernels::ExecuteSolverUpdate(pProg, pOut.header, pOut.dynamicArena, pPool, &events);
    ASSERT_EQ(events.size(), 4u);
    EXPECT_EQ(pPool.aliveCount, 0u); // killOnCollide
    for (const auto &evt : events)
        EXPECT_NEAR(evt.positionSize.y, 0.f, 1e-4f); // Projected onto collision plane before kill.

    ParticleKernels::ExecuteEmitterUpdate(cProg, in, cPool.aliveCount, cState, cOut);
    GpuSubEmitterSpawnHeader subHdr;
    subHdr.eventCount    = static_cast<uint32_t>(events.size());
    subHdr.spawnPerEvent = pProg.subEmitters[0].spawnCount;
    subHdr.triggerFilter = static_cast<uint32_t>(pProg.subEmitters[0].trigger);
    subHdr.inheritColor  = pProg.subEmitters[0].inheritColor ? 1u : 0u;
    subHdr.probability   = pProg.subEmitters[0].probability;
    subHdr.inheritVel    = pProg.subEmitters[0].inheritVelocity;
    subHdr.inheritSize   = pProg.subEmitters[0].inheritSizeScale;
    subHdr.ruleSeed      = 1u;
    ParticleKernels::ExecuteParticleSpawnFromEvents(cProg, cOut.header, cOut.dynamicArena, subHdr, events, cPool);
    EXPECT_EQ(cPool.aliveCount, 12u); // 4 impacts * 3 child sparks
}

TEST(ParticleCoreTest, SubUvModesPresetsNanSafetyFlickerStabilityAndOnceFinalFrameBurst)
{
    // 1. SubUvAnimationOp must compile and validate cleanly in all 4 modes (not fail NaN check).
    for (const ParticleSubUvMode mode :
         {ParticleSubUvMode::LINEAR_OVER_LIFE, ParticleSubUvMode::CURVE, ParticleSubUvMode::FPS_LOOP, ParticleSubUvMode::RANDOM_STATIC}) {
        ParticleSystemDesc sys = MakeBasicSystem(ParticleSimTarget::GPU);
        SubUvAnimationOp   sub;
        sub.columns = 4u;
        sub.rows    = 4u;
        sub.mode    = mode;
        sub.fps     = 12.f;
        if (mode == ParticleSubUvMode::CURVE)
            sub.frameCurve = FloatCurve{{{0.f, 0.f}, {1.f, 15.f}}};
        sys.emitters[0].solverUpdate.push_back({Name("subuv"), true, sub});
        const auto compiled = CompileParticleSystem(sys);
        ASSERT_TRUE(compiled.succeeded) << (compiled.diagnostics.empty() ? "" : compiled.diagnostics.front().message);
        std::string err;
        EXPECT_TRUE(ValidateCompiledSystem(compiled.system, err)) << err;
    }

    // 2. Presets must preserve SolveForcesOp::maxSpeed > 0 and quadraticDrag == 0 after field ordering fix.
    const auto sparksPreset = MakeParticleEmitterPreset(ParticlePresetKind::SPARKS, Name("sparks"));
    bool       foundSolve   = false;
    for (const auto &node : sparksPreset.solverUpdate) {
        if (const auto *sf = std::get_if<SolveForcesOp>(&node.payload)) {
            foundSolve = true;
            EXPECT_FLOAT_EQ(sf->maxSpeed, 15.f);
            EXPECT_FLOAT_EQ(sf->quadraticDrag, 0.f);
            EXPECT_FLOAT_EQ(sf->angularDrag, 0.f);
        }
    }
    EXPECT_TRUE(foundSolve);

    // 3. Standalone FlickerOverLifeOp (no prior Size/ColorOverLifeOp) must not decay to 0 over many frames.
    {
        ParticleSystemDesc  sys;
        ParticleEmitterDesc em;
        em.name     = Name("flicker_only");
        em.capacity = 8u;
        em.emitterInit.push_back({Name("life"), true, EmitterLifecycleOp{5.f, 0.f, ParticleLoopMode::ONCE, 1u}});
        em.emitterUpdate.push_back({Name("burst"), true, SpawnBurstOp{0.f, 4u, 4u, 1u, 0.f, 1.f}});
        InitAttributesOp init;
        init.lifetime = MakeFloatConst(5.f);
        init.size     = MakeFloatConst(1.f);
        init.color    = MakeColorConst({1.f, 1.f, 1.f, 1.f});
        em.particleSpawn.push_back({Name("init"), true, init});
        em.solverUpdate.push_back({Name("flick"), true, FlickerOverLifeOp{4.f, 0.5f, 0.f, true, true}});
        em.renderers.push_back({Name("sprite"), true, SpriteRendererConfig{}});
        sys.emitters.push_back(std::move(em));

        const auto compiled = CompileParticleSystem(sys);
        ASSERT_TRUE(compiled.succeeded);
        const auto &prog = compiled.system.emitters[0];
        EmitterRuntimeState state;
        CpuParticlePool     pool;
        pool.Init(prog.capacity);
        ParticleKernels::ExecuteEmitterInit(prog, 1u, state);
        EmitterFrameInput in;
        in.deltaSeconds = 0.05f;
        EmitterStepOutput out;
        for (int f = 0; f < 40; ++f) {
            ParticleKernels::ExecuteEmitterUpdate(prog, in, pool.aliveCount, state, out);
            ParticleKernels::ExecuteParticleSpawn(prog, out.header, out.dynamicArena, pool);
            ParticleKernels::ExecuteSolverUpdate(prog, out.header, out.dynamicArena, pool);
        }
        ASSERT_EQ(pool.aliveCount, 4u);
        for (const uint32_t slot : pool.alive) {
            EXPECT_GE(pool.sizes[slot], 0.49f);
            EXPECT_GE(pool.colors[slot].a, 0.49f);
        }
    }

    // 4. NaN user parameters and LUT NaN samples must remain finite and in-bounds; ONCE burst on final frame stays COMPLETING.
    {
        ParticleSystemDesc  sys;
        sys.userParameters.push_back({Name("lifeParam"), ParticleUserParamType::FLOAT, 1.f});
        ParticleEmitterDesc em;
        em.name     = Name("nan_and_once");
        em.capacity = 8u;
        em.emitterInit.push_back({Name("life"), true, EmitterLifecycleOp{0.1f, 0.f, ParticleLoopMode::ONCE, 1u}});
        em.emitterUpdate.push_back({Name("burst"), true, SpawnBurstOp{0.f, 2u, 2u, 1u, 0.f, 1.f}});
        InitAttributesOp init;
        init.lifetime = MakeFloatUserParam("lifeParam");
        em.particleSpawn.push_back({Name("init"), true, init});
        em.solverUpdate.push_back({Name("size"), true, SizeOverLifeOp{ParticleModifierMode::MULTIPLY_INITIAL, {{{0.f, 1.f}, {1.f, 0.5f}}}}});
        em.renderers.push_back({Name("sprite"), true, SpriteRendererConfig{}});
        sys.emitters.push_back(std::move(em));

        const auto compiled = CompileParticleSystem(sys);
        ASSERT_TRUE(compiled.succeeded);
        const auto &prog = compiled.system.emitters[0];
        const Vector4 nanSample = prog.lutAtlas.Sample(0u, std::numeric_limits<float>::quiet_NaN());
        EXPECT_TRUE(std::isfinite(nanSample.x));

        EmitterRuntimeState state;
        CpuParticlePool     pool;
        pool.Init(prog.capacity);
        ParticleKernels::ExecuteEmitterInit(prog, 1u, state);
        std::vector<ParticleUserParamValue> nanParams = {
            {Name("lifeParam"), ParticleUserParamType::FLOAT, std::numeric_limits<float>::quiet_NaN()},
        };
        EmitterFrameInput in;
        in.deltaSeconds       = 0.2f; // Exceeds duration=0.1 on frame 0 while bursting!
        in.resolvedUserParams = nanParams;
        EmitterStepOutput out;
        ParticleKernels::ExecuteEmitterUpdate(prog, in, pool.aliveCount, state, out);
        EXPECT_EQ(out.header.spawnCount, 2u);
        EXPECT_EQ(state.lifecycleState, ParticleEmitterLifecycleState::COMPLETING);
        ParticleKernels::ExecuteParticleSpawn(prog, out.header, out.dynamicArena, pool);
        ASSERT_EQ(pool.aliveCount, 2u);
        for (const uint32_t slot : pool.alive)
            EXPECT_TRUE(std::isfinite(pool.lifetimes[slot]) && pool.lifetimes[slot] > 0.f);
    }

    // 5. Reject unsupported RANGE on scalar force ops and coneAngleDeg == 90.
    {
        ParticleSystemDesc sys = MakeBasicSystem();
        sys.emitters[0].solverUpdate.push_back(
            {Name("bad_grav"), true, GravityForceOp{MakeVec3Const({0.f, -9.8f, 0.f}), MakeFloatRange(0.5f, 2.f), ParticleSimSpace::WORLD}});
        EXPECT_FALSE(CompileParticleSystem(sys).succeeded);

        ParticleSystemDesc coneSys = MakeBasicSystem();
        coneSys.emitters[0].particleSpawn.push_back({Name("bad_cone"), true, SpawnShapeConeOp{{}, {}, 0.1f, 90.f, 1.f, false}});
        EXPECT_FALSE(CompileParticleSystem(coneSys).succeeded);
    }
}
