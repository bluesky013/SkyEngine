//
// Created on 2026/12/03.
//

#include <framework/serialization/SerializationContext.h>
#include <content/assets/WorldAsset.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>

#include <cmath>
#include <limits>

namespace {
    struct ConfigFieldsData {
        uint32_t count    = 3;
        bool     active   = true;
        float    distance = 10.F;
    };
    sky::WorldSubSystemRegistration ConfigSchema()
    {
        using namespace sky;
        WorldSubSystemRegistration schema;
        schema.configType        = TypeInfoObj<ConfigFieldsData>::Get()->RtInfo();
        schema.makeDefaultConfig = [] { return Any(ConfigFieldsData{7, false, 20.F}); };
        schema.validate          = [](const Any &value, std::string &error) {
            const auto *data = value.GetAsConst<ConfigFieldsData>();
            if (!data || !data->count || !std::isfinite(data->distance) || data->distance < float(data->count)) {
                error = "Invalid test config or cross-field values";
                return false;
            }
            return true;
        };
        schema.collectAssetReferences = [](const Any &, std::vector<AssetProductReference> &out, std::string &) {
            out.clear();
            return true;
        };
        return schema;
    }
    class ConfigMetadata final : public testing::Environment {
        void SetUp() override
        {
            sky::SerializationContext::Get()
                ->Register<ConfigFieldsData>("WorldConfigFieldsData")
                .Member<&ConfigFieldsData::count>("count")
                .Member<&ConfigFieldsData::active>("active")
                .Member<&ConfigFieldsData::distance>("distance");
            ASSERT_TRUE(sky::WorldSubSystemRegistry::Get().RegisterPersistentSchema(sky::Name("ConfigFields"), ConfigSchema()));
            auto legacy                   = ConfigSchema();
            legacy.collectAssetReferences = {};
            ASSERT_TRUE(sky::WorldSubSystemRegistry::Get().RegisterPersistentSchema(sky::Name("ConfigFieldsLegacy"), std::move(legacy)));
            auto referenced                   = ConfigSchema();
            referenced.collectAssetReferences = [](const sky::Any &, std::vector<sky::AssetProductReference> &out, std::string &) {
                out = {{sky::Uuid::CreateWithSeed(9), "Texture"}};
                return true;
            };
            ASSERT_TRUE(sky::WorldSubSystemRegistry::Get().RegisterPersistentSchema(sky::Name("ConfigFieldsReferenced"), std::move(referenced)));
        }
    };
    const auto *configMetadata = testing::AddGlobalTestEnvironment(new ConfigMetadata());
} // namespace

TEST(WorldConfigFieldsTest, UsesExactMetadataDefaultsAndIndependentTypedFields)
{
    using namespace sky;
    const auto         type = TypeInfo<ConfigFieldsData>::RegisteredId();
    WorldCookSubSystem value;
    std::string        error;
    ASSERT_TRUE(DecodeWorldConfigFields("ConfigFields", type, false, {}, value, error)) << error;
    ASSERT_NE(value.config.GetAsConst<ConfigFieldsData>(), nullptr);
    EXPECT_EQ(value.config.GetAsConst<ConfigFieldsData>()->count, 7U);
    EXPECT_FALSE(value.config.GetAsConst<ConfigFieldsData>()->active);
    EXPECT_FALSE(value.enabled);
    value.config.GetAs<ConfigFieldsData>()->count = 9;
    std::vector<uint8_t> count;
    ASSERT_TRUE(EncodeWorldConfigField(value, "count", count, error)) << error;
    const WorldComponentField fields[]{{"count", count}};
    WorldCookSubSystem        restored;
    ASSERT_TRUE(DecodeWorldConfigFields("ConfigFields", type, true, fields, restored, error)) << error;
    EXPECT_EQ(restored.config.GetAsConst<ConfigFieldsData>()->count, 9U);
    EXPECT_FLOAT_EQ(restored.config.GetAsConst<ConfigFieldsData>()->distance, 20.F);
    restored.config.GetAs<ConfigFieldsData>()->count = 8;
    EXPECT_EQ(value.config.GetAsConst<ConfigFieldsData>()->count, 9U);
    ASSERT_TRUE(DecodeWorldConfigFields("ConfigFields", type, false, {}, restored, error));
    EXPECT_EQ(restored.config.GetAsConst<ConfigFieldsData>()->count, 7U);
}

TEST(WorldConfigFieldsTest, RejectsInvalidAndDisabledFieldsWithoutReplacingOutput)
{
    using namespace sky;
    const auto           type = TypeInfo<ConfigFieldsData>::RegisteredId();
    WorldCookSubSystem   value{"ConfigFields", false, Any(ConfigFieldsData{7, false, 20.F})}, out = value;
    std::string          error;
    std::vector<uint8_t> wire, wrong;
    ASSERT_TRUE(EncodeWorldConfigField(value, "count", wire, error));
    ASSERT_TRUE(EncodeWorldConfigField(value, "active", wrong, error));
    const auto reject = [&](const std::string &name, const Uuid &schema, std::vector<WorldComponentField> fields) {
        EXPECT_FALSE(DecodeWorldConfigFields(name, schema, false, fields, out, error));
        EXPECT_EQ(out.name, value.name);
        EXPECT_EQ(out.config.GetAsConst<ConfigFieldsData>()->count, 7U);
    };
    reject("ConfigFields", Uuid::Create(), {});
    reject("ConfigFields", type, {{"unknown", wire}});
    reject("ConfigFields", type, {{"count", wire}, {"count", wire}});
    reject("ConfigFields", type, {{"count", wrong}});
    wire.push_back(0);
    reject("ConfigFields", type, {{"count", wire}});
    reject("ConfigFieldsLegacy", type, {});
    reject("ConfigFieldsReferenced", type, {});
    value.config.GetAs<ConfigFieldsData>()->count    = 19;
    value.config.GetAs<ConfigFieldsData>()->distance = 30.F;
    ASSERT_TRUE(EncodeWorldConfigField(value, "count", wire, error));
    value.config.GetAs<ConfigFieldsData>()->count    = 7;
    value.config.GetAs<ConfigFieldsData>()->distance = 10.F;
    ASSERT_TRUE(EncodeWorldConfigField(value, "distance", wrong, error));
    reject("ConfigFields", type, {{"count", wire}, {"distance", wrong}});
    ASSERT_GE(wrong.size(), 4U);
    wrong[wrong.size() - 4] = 0;
    wrong[wrong.size() - 3] = 0;
    wrong[wrong.size() - 2] = 0x80;
    wrong[wrong.size() - 1] = 0x7f;
    reject("ConfigFields", type, {{"distance", wrong}});
    const auto previous                              = wire;
    value.config.GetAs<ConfigFieldsData>()->distance = std::numeric_limits<float>::infinity();
    EXPECT_FALSE(EncodeWorldConfigField(value, "distance", wire, error));
    EXPECT_EQ(wire, previous);
}

TEST(WorldConfigFieldsTest, PersistentRegistrationRejectsBadDefaultsAndStrictQueryRejectsRuntimeFallback)
{
    using namespace sky;
    auto &registry            = WorldSubSystemRegistry::Get();
    auto  invalid             = ConfigSchema();
    invalid.makeDefaultConfig = [] { return Any(uint32_t(1)); };
    EXPECT_FALSE(registry.RegisterPersistentSchema(Name("ConfigWrongDefault"), invalid));
    EXPECT_EQ(registry.GetPersistentSchema(Name("ConfigWrongDefault"), false), nullptr);
    invalid                   = ConfigSchema();
    invalid.makeDefaultConfig = [] { return Any(ConfigFieldsData{0, true, 1.F}); };
    EXPECT_FALSE(registry.RegisterPersistentSchema(Name("ConfigBadDefault"), invalid));
    invalid                        = ConfigSchema();
    invalid.collectAssetReferences = [](const Any &, std::vector<AssetProductReference> &, std::string &) { return false; };
    EXPECT_FALSE(registry.RegisterPersistentSchema(Name("ConfigBadCollector"), invalid));
    const auto *original = registry.GetPersistentSchema(Name("ConfigFields"), false);
    EXPECT_FALSE(registry.RegisterPersistentSchema(Name("ConfigFields"), ConfigSchema()));
    EXPECT_EQ(registry.GetPersistentSchema(Name("ConfigFields"), false), original);
    auto runtime    = ConfigSchema();
    runtime.factory = [](World &, const Any &) { return std::make_unique<IWorldSubSystem>(); };
    ASSERT_TRUE(registry.Register(Name("ConfigRuntimeOnly"), std::move(runtime)));
    EXPECT_NE(registry.GetPersistentSchema(Name("ConfigRuntimeOnly")), nullptr);
    EXPECT_EQ(registry.GetPersistentSchema(Name("ConfigRuntimeOnly"), false), nullptr);
    WorldCookSubSystem out;
    std::string        error;
    EXPECT_FALSE(DecodeWorldConfigFields("ConfigRuntimeOnly", TypeInfo<ConfigFieldsData>::RegisteredId(), true, {}, out, error));
    registry.Unregister(Name("ConfigRuntimeOnly"));
}

TEST(WorldConfigFieldsTest, TransientWorldRequiresPersistentZeroReferenceContractEvenWhenDisabled)
{
    using namespace sky;
    WorldCookInput input;
    input.subSystems.push_back({"ConfigFields", false, Any(ConfigFieldsData{7, false, 20.F})});
    WorldAssetData data;
    std::string    error;
    ASSERT_TRUE(CookWorldData(input, data, error)) << error;
    std::vector<AssetProductReference> references;
    EXPECT_TRUE(AssetTraits<World>::ValidateTransient(data, {}, references));
    input.subSystems.front().name = "ConfigFieldsLegacy";
    ASSERT_TRUE(CookWorldData(input, data, error)) << error;
    EXPECT_EQ(AssetTraits<World>::ValidateTransient(data, {}, references).error, ProductError::Unsupported);
    input.subSystems.front().name = "ConfigFieldsReferenced";
    ASSERT_TRUE(CookWorldData(input, data, error)) << error;
    EXPECT_EQ(AssetTraits<World>::ValidateTransient(data, {}, references).error, ProductError::Unsupported);
}
