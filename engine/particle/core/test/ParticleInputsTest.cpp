//
// Created on 2026/11/11.
//
#include <particle/ParticleInputs.h>

#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <particle/ParticleSolver.h>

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

TEST(ParticleInputs, AdvectionDoesNotAccumulateIntoAuthoredVelocityAndRejectsInvalidUpdate)
{
    ParticleEffectDesc  effect;
    ParticleEmitterDesc emitter;
    emitter.name       = Name("wind");
    emitter.capacity   = 16;
    emitter.spawn.rate = 4;
    emitter.renderers.push_back({});
    effect.emitters.push_back(emitter);
    const auto compiled = CompileParticleEffect(effect);
    ASSERT_TRUE(compiled.succeeded);
    ParticleSolver     solver;
    ParticleSolverDesc desc;
    desc.gravity = 0;
    ASSERT_TRUE(solver.Init(compiled.programs.front(), desc));
    ASSERT_TRUE(solver.SetAdvectionVelocity({4, 0, 0}));
    solver.Step(0.25f);
    ASSERT_EQ(solver.GetStorage().aliveCount, 1u);
    const auto slot = solver.GetStorage().alive.front();
    EXPECT_FLOAT_EQ(solver.GetStorage().positions[slot].x, 1.f);
    EXPECT_FLOAT_EQ(solver.GetStorage().velocities[slot].x, 0.f);
    EXPECT_FALSE(solver.SetAdvectionVelocity({std::numeric_limits<float>::quiet_NaN(), 0, 0}));
    solver.SetRateScale(0);
    solver.Step(0.25f);
    EXPECT_FLOAT_EQ(solver.GetStorage().positions[slot].x, 2.f);
    ASSERT_TRUE(solver.SetAdvectionVelocity({-4, 0, 0}));
    solver.Step(0.25f);
    EXPECT_FLOAT_EQ(solver.GetStorage().positions[slot].x, 1.f);
    EXPECT_FLOAT_EQ(solver.GetStorage().velocities[slot].x, 0.f);
}
