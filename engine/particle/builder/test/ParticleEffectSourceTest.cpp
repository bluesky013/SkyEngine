#include <gtest/gtest.h>
#include <particle/ParticleCompiler.h>
#include <particle/assets/ParticleReflectJson.h>

using namespace sky::particle;

TEST(ParticleEffectSource, ParsesAndCompilesFiveStageSystem)
{
    const char *text = R"({
        "schemaVersion": 1,
        "settings": {
            "fixedBounds": {"min": [-2, -2, -2], "max": [2, 2, 2]}
        },
        "userParameters": [
            {"name": "wind", "type": "VEC3", "vec3Default": [1, 0, 0]}
        ],
        "emitters": [{
            "name": "sparks",
            "simTarget": "GPU",
            "simSpace": "WORLD",
            "capacity": 128,
            "emitterInit": [
                {"type": "EmitterLifecycleOp", "params": {"duration": 3.0, "loopMode": "INFINITE"}},
                {"type": "EmitterWarmupOp", "params": {"warmupSeconds": 0.5}}
            ],
            "emitterUpdate": [
                {"type": "SpawnRateOp", "params": {"rate": 20.0}},
                {"type": "SpawnBurstOp", "params": {"time": 0.0, "countMin": 12, "countMax": 16}}
            ],
            "particleSpawn": [
                {"type": "InitAttributesOp", "params": {"lifetime": {"min": 1.0, "max": 2.0}, "size": 0.25}},
                {"type": "InitVelocityRadialOp", "params": {"speed": {"min": 4.0, "max": 8.0}}},
                {"type": "SpawnShapeSphereOp", "params": {"radius": 0.5, "surfaceOnly": true}}
            ],
            "solverUpdate": [
                {"type": "GravityForceOp", "params": {"acceleration": [0, -9.81, 0]}},
                {"type": "WindForceOp", "params": {"velocity": {"mode": "USER_PARAM", "userParam": "wind"}}},
                {"type": "SolveForcesOp", "params": {"linearDrag": 0.4}},
                {"type": "SizeOverLifeOp", "params": {"curve": [[0, 1], [1, 0.1]]}}
            ],
            "renderers": [
                {"type": "SpriteRendererConfig", "params": {"blend": "ADDITIVE", "velocityStretch": 0.15, "texture": "00000000-0000-0000-0000-000000000002"}}
            ]
        }]
    })";

    ParticleSystemDesc desc;
    std::string        error;
    ASSERT_TRUE(ParseParticleSystemJson(text, desc, error)) << error;
    ASSERT_EQ(desc.emitters.size(), 1u);
    EXPECT_EQ(desc.emitters[0].capacity, 128u);
    EXPECT_EQ(desc.emitters[0].particleSpawn.size(), 3u);
    EXPECT_EQ(desc.emitters[0].solverUpdate.size(), 4u);

    const auto compiled = CompileParticleSystem(desc);
    ASSERT_TRUE(compiled.succeeded);
    ASSERT_EQ(compiled.system.emitters.size(), 1u);
    const auto &prog = compiled.system.emitters[0];
    EXPECT_EQ(prog.spawnOpCount, 3u);
    EXPECT_EQ(prog.solverOpCount, 4u);
    EXPECT_EQ(prog.dynamicBindings.size(), 1u);
    EXPECT_GT(prog.lutAtlas.rowCount, 0u);
    EXPECT_EQ(prog.renderers[0].texture.ToString(), "00000000-0000-0000-0000-000000000002");

    std::string written;
    ASSERT_TRUE(WriteParticleSystemJson(desc, written, error)) << error;
    ParticleSystemDesc roundtrip;
    ASSERT_TRUE(ParseParticleSystemJson(written, roundtrip, error)) << error;
    const auto compiledAfter = CompileParticleSystem(roundtrip);
    ASSERT_TRUE(compiledAfter.succeeded);
    EXPECT_EQ(compiled.system.hash, compiledAfter.system.hash);
}

TEST(ParticleEffectSource, RejectsMalformedAndWrongTypesWithoutOverwritingOutput)
{
    ParticleSystemDesc desc;
    std::string        error;
    const char        *valid = R"({
        "schemaVersion": 2,
        "emitters": [{
            "name": "retained",
            "simTarget": "CPU",
            "capacity": 16
        }]
    })";
    ASSERT_TRUE(ParseParticleSystemJson(valid, desc, error)) << error;

    for (const auto *invalid : {
             R"({})",
             R"({"emitters":[{"name":"a","simTarget":"TYPO","capacity":8}]})",
             R"({"emitters":[{"name":"a","simTarget":"CPU","capacity":8,"emitterUpdate":[{"type":"UnknownOp"}]}]})",
             R"({"emitters":[{"name":"a","simTarget":"CPU","capacity":8,"emitterUpdate":[{"type":"GravityForceOp"}]}]})",
             R"({"emitters":[{"name":"a","simTarget":"CPU","capacity":8,"renderers":[{"type":"SpriteRendererConfig","params":{"blend":"TYPO"}}]}]})",
             R"({"emitters":[{"name":"a","simTarget":"CPU","capacity":8,"renderers":[{"type":"SpriteRendererConfig","params":{"velocityStretch":"bad"}}]}]})",
         }) {
        EXPECT_FALSE(ParseParticleSystemJson(invalid, desc, error)) << invalid;
        ASSERT_EQ(desc.emitters.size(), 1u);
        EXPECT_EQ(desc.emitters.front().name.GetStr(), "retained");
        EXPECT_FALSE(error.empty());
    }
}
