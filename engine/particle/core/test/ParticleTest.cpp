#include <gtest/gtest.h>

#include <particle/ParticleCompiler.h>
#include <particle/ParticleKernels.h>

#include <cmath>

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
    auto dupRes = CompileParticleSystem(sys);
    EXPECT_FALSE(dupRes.succeeded);

    sys.emitters.pop_back();
    // Place a SOLVER_UPDATE op inside PARTICLE_SPAWN stage -> rejected.
    sys.emitters[0].particleSpawn.push_back(ParticleStageOpNode{Name("bad"), true, GravityForceOp{}});
    auto badStage = CompileParticleSystem(sys);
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
    em.solverUpdate.push_back({Name("solve"), true, SolveForcesOp{MakeFloatConst(0.2f), 0.f, 20.f, true}});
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
    auto runOnce = []() {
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
