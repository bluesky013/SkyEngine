//
// Created on 2026/11/11.
//
#include <particle/ParticleCompiler.h>
#include <particle/ParticleInputs.h>
#include <particle/ParticleKernels.h>

#include <cmath>
#include <gtest/gtest.h>
#include <limits>

#if __has_include(<weather/IWeatherSession.h>) || __has_include(<framework/world/World.h>)
    #error Particle inputs must not depend on Weather or World implementations.
#endif

using namespace sky;
using namespace sky::particle;

TEST(ParticleInputs, ValidatesIndependentInputBoundary)
{
    std::string           error;
    ParticleInstanceInput input;
    EXPECT_TRUE(ValidateParticleInput(input, error));
    input.exposure = -1;
    EXPECT_FALSE(ValidateParticleInput(input, error));
    input.exposure  = 0;
    input.rateScale = 10001;
    EXPECT_FALSE(ValidateParticleInput(input, error));
    input.rateScale           = 0;
    input.advectionVelocity.x = std::numeric_limits<float>::infinity();
    EXPECT_FALSE(ValidateParticleInput(input, error));
    input.advectionVelocity = {};
    input.source            = ParticleInputStamp{};
    EXPECT_FALSE(ValidateParticleInput(input, error));
}

TEST(ParticleInputs, PublishedRateAndAdvectionLimitsRejectWithoutChangingInput)
{
    ParticleInstanceInput input;
    input.rateScale         = ParticleInputLimits::MAX_RATE_SCALE;
    input.advectionVelocity = {ParticleInputLimits::MAX_ADVECTION_COMPONENT, -ParticleInputLimits::MAX_ADVECTION_COMPONENT, 0.f};
    std::string error;
    ASSERT_TRUE(ValidateParticleInput(input, error)) << error;
    input.rateScale = std::nextafter(ParticleInputLimits::MAX_RATE_SCALE, std::numeric_limits<float>::infinity());
    EXPECT_FALSE(ValidateParticleInput(input, error));
    EXPECT_GT(input.rateScale, ParticleInputLimits::MAX_RATE_SCALE);
    input.rateScale = 1.f;
    for (const float velocity : {12000.f, -12000.f}) {
        input.advectionVelocity.x = velocity;
        EXPECT_FALSE(ValidateParticleInput(input, error));
        EXPECT_FALSE(error.empty());
        EXPECT_FLOAT_EQ(input.advectionVelocity.x, velocity);
        EXPECT_FLOAT_EQ(input.rateScale, 1.f);
    }
    input.advectionVelocity.x = ParticleInputLimits::MAX_ADVECTION_COMPONENT;
    EXPECT_TRUE(ValidateParticleInput(input, error)) << error;
    EXPECT_TRUE(error.empty());
}

TEST(ParticleInputs, AdvectionDoesNotAccumulateIntoAuthoredVelocity)
{
    ParticleSystemDesc  sys;
    ParticleEmitterDesc emitter;
    emitter.name     = Name("wind");
    emitter.capacity = 16u;
    emitter.emitterUpdate.push_back({Name("rate"), true, SpawnRateOp{MakeFloatConst(4.f)}});
    emitter.emitterUpdate.push_back({Name("ext"), true, ExternalInputOp{ParticleExternalInputMode::WORLD_PROVIDER}});
    emitter.particleSpawn.push_back({Name("init"), true, InitAttributesOp{MakeFloatConst(5.f)}});
    emitter.solverUpdate.push_back({Name("solve"), true, SolveForcesOp{MakeFloatConst(0.f), 0.f, 0.f, true}});
    emitter.renderers.push_back({Name("sprite"), true, SpriteRendererConfig{}});
    sys.emitters.push_back(std::move(emitter));

    const auto compiled = CompileParticleSystem(sys);
    ASSERT_TRUE(compiled.succeeded) << (compiled.diagnostics.empty() ? "" : compiled.diagnostics.front().message);
    const auto &prog = compiled.system.emitters.front();

    CpuParticlePool     pool;
    EmitterRuntimeState state;
    ASSERT_TRUE(pool.Init(prog.capacity));
    ParticleKernels::ExecuteEmitterInit(prog, 1u, state);

    EmitterFrameInput input;
    input.deltaSeconds      = 0.25f;
    input.externalAdvection = {4.f, 0.f, 0.f};
    EmitterStepOutput step;
    ParticleKernels::ExecuteEmitterUpdate(prog, input, pool.aliveCount, state, step);
    ParticleKernels::ExecuteParticleSpawn(prog, step.header, step.dynamicArena, pool);
    ParticleKernels::ExecuteSolverUpdate(prog, step.header, step.dynamicArena, pool);

    ASSERT_EQ(pool.aliveCount, 1u);
    const auto slot = pool.alive.front();
    EXPECT_FLOAT_EQ(pool.positions[slot].x, 1.f);
    EXPECT_FLOAT_EQ(pool.velocities[slot].x, 0.f);

    input.componentRateScale = 0.f;
    ParticleKernels::ExecuteEmitterUpdate(prog, input, pool.aliveCount, state, step);
    ParticleKernels::ExecuteParticleSpawn(prog, step.header, step.dynamicArena, pool);
    ParticleKernels::ExecuteSolverUpdate(prog, step.header, step.dynamicArena, pool);
    EXPECT_FLOAT_EQ(pool.positions[slot].x, 2.f);

    input.externalAdvection = {-4.f, 0.f, 0.f};
    ParticleKernels::ExecuteEmitterUpdate(prog, input, pool.aliveCount, state, step);
    ParticleKernels::ExecuteParticleSpawn(prog, step.header, step.dynamicArena, pool);
    ParticleKernels::ExecuteSolverUpdate(prog, step.header, step.dynamicArena, pool);
    EXPECT_FLOAT_EQ(pool.positions[slot].x, 1.f);
    EXPECT_FLOAT_EQ(pool.velocities[slot].x, 0.f);
}
