//
// Created on 2026/12/03.
//

#include <particle/world/ParticleWorldConfig.h>

#include <content/assets/WorldAsset.h>
#include <core/archive/MemoryStreamArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>
#include <particle/ParticleTypes.h>

#include <limits>

namespace {
    class ParticleConfigMetadata final : public testing::Environment {
        void SetUp() override
        {
            ASSERT_TRUE(sky::particle::RegisterParticleWorldConfig(sky::SerializationContext::Get()));
        }
    };
    const auto *configMetadata = testing::AddGlobalTestEnvironment(new ParticleConfigMetadata());
} // namespace

TEST(ParticleConfigTest, MetadataOnlyDefaultsTypedFieldsAndClear)
{
    using namespace sky;
    using namespace sky::particle;
    const auto *schema = WorldSubSystemRegistry::Get().GetPersistentSchema(Name("Particle"), false);
    ASSERT_NE(schema, nullptr);
    ASSERT_EQ(schema->configType, TypeInfoObj<ParticleWorldConfig>::Get()->RtInfo());
    EXPECT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name("Particle")));
    WorldCookSubSystem value;
    std::string        error;
    ASSERT_TRUE(DecodeWorldConfigFields("Particle", schema->configType->registeredId, false, {}, value, error)) << error;
    const auto *defaults = value.config.GetAsConst<ParticleWorldConfig>();
    ASSERT_NE(defaults, nullptr);
    EXPECT_EQ(defaults->maxParticles, 65536U);
    EXPECT_EQ(defaults->maxGpuParticles, 1048576U);
    EXPECT_TRUE(defaults->simulate);
    EXPECT_FLOAT_EQ(defaults->lodStart, 30.F);
    EXPECT_FLOAT_EQ(defaults->lodEnd, 120.F);
    EXPECT_FLOAT_EQ(defaults->lodMinRate, .1F);
    EXPECT_FLOAT_EQ(defaults->cullDistance, 250.F);
    value.config.GetAs<ParticleWorldConfig>()->maxParticles = 128;
    value.config.GetAs<ParticleWorldConfig>()->simulate     = false;
    value.config.GetAs<ParticleWorldConfig>()->lodMinRate   = .5F;
    std::vector<WorldComponentField> fields{{"maxParticles", {}}, {"simulate", {}}, {"lodMinRate", {}}};
    for (auto &field : fields)
        ASSERT_TRUE(EncodeWorldConfigField(value, field.name, field.value, error)) << error;
    WorldCookSubSystem restored;
    ASSERT_TRUE(DecodeWorldConfigFields("Particle", schema->configType->registeredId, true, fields, restored, error)) << error;
    EXPECT_EQ(restored.config.GetAsConst<ParticleWorldConfig>()->maxParticles, 128U);
    EXPECT_FALSE(restored.config.GetAsConst<ParticleWorldConfig>()->simulate);
    EXPECT_FLOAT_EQ(restored.config.GetAsConst<ParticleWorldConfig>()->lodMinRate, .5F);
    ASSERT_TRUE(DecodeWorldConfigFields("Particle", schema->configType->registeredId, false, {}, restored, error));
    EXPECT_EQ(restored.config.GetAsConst<ParticleWorldConfig>()->maxParticles, 65536U);
    EXPECT_EQ(value.config.GetAsConst<ParticleWorldConfig>()->maxParticles, 128U);
}

TEST(ParticleConfigTest, ValidatorRejectsNonFiniteCapacityAndCrossFieldWithoutChangingOutputs)
{
    using namespace sky;
    using namespace sky::particle;
    std::string         error;
    ParticleWorldConfig data;
    data.maxParticles = MAX_PARTICLE_CAPACITY;
    ASSERT_TRUE(ValidateParticleWorldConfig(data, error));
    for (uint32_t i = 0; i < 9; ++i) {
        SCOPED_TRACE(i);
        data = {};
        switch (i) {
        case 0: data.maxParticles = 0; break;
        case 1: data.maxParticles = MAX_PARTICLE_CAPACITY + 1; break;
        case 2: data.lodStart = std::numeric_limits<float>::quiet_NaN(); break;
        case 3: data.lodEnd = std::numeric_limits<float>::infinity(); break;
        case 4: data.lodMinRate = -1.F; break;
        case 5: data.lodEnd = 10.F; break;
        case 6: data.cullDistance = 100.F; break;
        case 7: data.maxGpuParticles = 0; break;
        case 8: data.maxGpuParticles = MAX_PARTICLE_CAPACITY + 1; break;
        }
        EXPECT_FALSE(ValidateParticleWorldConfig(data, error));
        EXPECT_FALSE(ValidateWorldConfig({"Particle", false, Any(data)}));
    }
    // Legacy world JSON missing maxGpuParticles must cook using PERSISTENCE_DEFAULT.
    {
        const std::string legacyWorldJson =
            R"({"assetRoots":[],"subSystems":[{"name":"Particle","enabled":true,"config":{"classId":")" +
            TypeInfo<ParticleWorldConfig>::RegisteredId().ToString() +
            R"(","elements":{"maxParticles":2048,"simulate":true,"lodStart":25.0,"lodEnd":90.0,"lodMinRate":0.2,"cullDistance":180.0}}}],"actors":[]})";
        WorldAssetData cooked;
        IMemoryArchive stream(legacyWorldJson.data(), legacyWorldJson.size());
        ASSERT_TRUE(CookWorldJson(stream, cooked, error)) << error;
        WorldCookInput decoded;
        ASSERT_TRUE(DecodeWorldData(cooked, decoded, error)) << error;
        ASSERT_EQ(decoded.subSystems.size(), 1u);
        const auto *cfg = decoded.subSystems[0].config.GetAsConst<ParticleWorldConfig>();
        ASSERT_NE(cfg, nullptr);
        EXPECT_EQ(cfg->maxParticles, 2048u);
        EXPECT_EQ(cfg->maxGpuParticles, ParticleWorldConfig{}.maxGpuParticles);
    }
    WorldCookSubSystem output{"Particle", false, Any(ParticleWorldConfig{})};
    WorldCookSubSystem valid{"Particle", false, Any(ParticleWorldConfig{})};
    valid.config.GetAs<ParticleWorldConfig>()->lodEnd = 200.F;
    std::vector<WorldComponentField> fields{{"lodEnd", {}}, {"cullDistance", {}}};
    ASSERT_TRUE(EncodeWorldConfigField(valid, "lodEnd", fields[0].value, error));
    valid.config.GetAs<ParticleWorldConfig>()->lodEnd       = 120.F;
    valid.config.GetAs<ParticleWorldConfig>()->cullDistance = 150.F;
    ASSERT_TRUE(EncodeWorldConfigField(valid, "cullDistance", fields[1].value, error));
    EXPECT_FALSE(DecodeWorldConfigFields("Particle", TypeInfo<ParticleWorldConfig>::RegisteredId(), false, fields, output, error));
    EXPECT_FLOAT_EQ(output.config.GetAsConst<ParticleWorldConfig>()->lodEnd, 120.F);
    std::vector<AssetProductReference> references{{Uuid::Create(), "sentinel"}};
    const auto                        *schema = WorldSubSystemRegistry::Get().GetPersistentSchema(Name("Particle"), false);
    EXPECT_FALSE(schema->collectAssetReferences(Any(uint32_t(3)), references, error));
    ASSERT_EQ(references.size(), 1U);
    EXPECT_EQ(references.front().type, "sentinel");
    EXPECT_TRUE(schema->collectAssetReferences(output.config, references, error));
    EXPECT_TRUE(references.empty());
}
